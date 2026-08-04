#include "ReassemblyDecompiler.hpp"
#include "LlvmLuauBytecodeOptimizer.hpp"
#include "LlvmLuauOptimizer.hpp"

#include <Luau/Parser.h>
#include <medal/decompiler.hpp>

#include <algorithm>
#include <atomic>
#include <array>
#include <cstring>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <sstream>
#include <string_view>
#include <type_traits>

namespace
{
class Reader
{
public:
    explicit Reader(std::span<const std::uint8_t> bytes)
        : bytes_(bytes)
    {
    }

    template<typename T>
    bool read(T& value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        if (bytes_.size() - offset_ < sizeof(T))
            return false;
        std::memcpy(&value, bytes_.data() + offset_, sizeof(T));
        offset_ += sizeof(T);
        return true;
    }

    bool skipString()
    {
        std::uint32_t size = 0;
        if (!read(size) || bytes_.size() - offset_ < size)
            return false;
        offset_ += size;
        return true;
    }

    bool readString(std::string& value)
    {
        std::uint32_t size = 0;
        if (!read(size) || bytes_.size() - offset_ < size)
            return false;
        value.assign(reinterpret_cast<const char*>(bytes_.data() + offset_), size);
        offset_ += size;
        return true;
    }

    [[nodiscard]] std::span<const std::uint8_t> readBytes(std::size_t size)
    {
        if (size > bytes_.size() - offset_)
            return {};
        const std::span<const std::uint8_t> result = bytes_.subspan(offset_, size);
        offset_ += size;
        return result;
    }

private:
    std::span<const std::uint8_t> bytes_;
    std::size_t offset_ = 0;
};

std::string formatDiagnostic(const medal::Diagnostic& diagnostic)
{
    std::ostringstream text;
    text << medal::severity_name(diagnostic.severity) << " [" << diagnostic.code << "] "
         << diagnostic.message;
    if (diagnostic.offset != 0)
        text << " (byte " << diagnostic.offset << ')';
    if (diagnostic.function_index != std::numeric_limits<std::size_t>::max())
        text << " (function " << diagnostic.function_index << ')';
    if (diagnostic.program_counter >= 0)
        text << " (pc " << diagnostic.program_counter << ')';
    return text.str();
}

medal::DecompileOptions runtimeDecompileOptions(
    const RuntimeDecompileSnapshot& snapshot,
    const std::function<bool()>& cancellationRequested
)
{
    medal::DecompileOptions options;
    options.format = medal::BytecodeFormat::Luau;
    options.output_mode = medal::OutputMode::Decompiled;
    options.luau_opcode_key = 1;
    options.include_banner = false;
    options.include_diagnostics_as_comments = false;
    options.include_instruction_comments = false;
    options.preserve_debug_names = true;
    options.prefer_structured_control_flow = false;
    options.allow_state_machine_fallback = false;
    options.strict = false;
    options.cancellation_requested = cancellationRequested;
    options.runtime_call_hints.reserve(snapshot.callHints.size());
    for (const RuntimeCallHintRecord& hint : snapshot.callHints)
    {
        if (hint.functionIndex < 0 || hint.pc < 0 ||
            (hint.argumentCount < 0 && hint.returnCount < 0 &&
             hint.resolvedCallee.empty()))
            continue;
        options.runtime_call_hints.push_back(medal::RuntimeCallHint{
            static_cast<std::size_t>(hint.functionIndex),
            static_cast<std::uint32_t>(hint.pc),
            hint.argumentCount,
            hint.returnCount,
            hint.observations,
            hint.resolvedCallee,
            false,
        });
    }
    if (snapshot.includeComments)
    {
        options.runtime_symbolization_annotations.reserve(snapshot.symbolizationAnnotations.size());
        for (const RuntimeSymbolizationAnnotationRecord& annotation : snapshot.symbolizationAnnotations)
        {
            if (annotation.text.empty())
                continue;
            options.runtime_symbolization_annotations.push_back(medal::RuntimeSymbolizationAnnotation{
                annotation.streamIndex,
                annotation.text,
            });
        }
    }
    options.runtime_register_values = snapshot.registerValues;
    options.runtime_value_strings = snapshot.runtimeValueStrings;
    return options;
}

medal::DecompileOptions structuredDecompileOptions(
    const RuntimeDecompileSnapshot& snapshot,
    const std::function<bool()>& cancellationRequested
)
{
    medal::DecompileOptions options = runtimeDecompileOptions(snapshot, cancellationRequested);
    options.prefer_structured_control_flow = true;
    options.allow_state_machine_fallback = true;
    return options;
}


bool isIdentifier(std::string_view value)
{
    if (value.empty() || !(std::isalpha(static_cast<unsigned char>(value.front())) || value.front() == '_'))
        return false;
    return std::all_of(value.begin() + 1, value.end(), [](unsigned char ch) {
        return std::isalnum(ch) || ch == '_';
    });
}

bool isSafeCallableExpression(std::string_view expression)
{
    std::size_t start = 0;
    bool sawColon = false;
    while (start < expression.size())
    {
        const std::size_t separator = expression.find_first_of(".:", start);
        const std::size_t end = separator == std::string_view::npos ? expression.size() : separator;
        if (!isIdentifier(expression.substr(start, end - start)))
            return false;
        if (separator == std::string_view::npos)
            return true;
        if (expression[separator] == ':')
        {
            if (sawColon)
                return false;
            sawColon = true;
            if (expression.find_first_of(".:", separator + 1) != std::string_view::npos)
                return false;
        }
        start = separator + 1;
    }
    return false;
}

std::string singleLine(std::string_view value)
{
    std::string result;
    result.reserve(value.size());
    for (char ch : value)
    {
        if (ch == '\n') result += "\\n";
        else if (ch == '\r') result += "\\r";
        else result += ch;
    }
    return result;
}

bool isHighSignalCall(const SegmentedCallRecord& call)
{
    if (call.instanceCall)
        return true;

    static constexpr std::array<std::string_view, 5> outputFunctions{
        "print",
        "warn",
        "error",
        "host.log",
        "io.write",
    };
    return std::find(outputFunctions.begin(), outputFunctions.end(), call.functionExpression) !=
        outputFunctions.end();
}

void emitSegmentedCall(
    std::ostringstream& output,
    const SegmentedCallRecord& call,
    std::string_view prefix = "    "
)
{
    std::vector<std::string_view> arguments;
    arguments.reserve(call.argumentExpressions.size());
    std::size_t first = 0;
    if (call.instanceCall &&
        call.functionExpression.find(':') != std::string::npos &&
        !call.argumentExpressions.empty())
    {
        first = 1;
    }
    for (std::size_t index = first; index < call.argumentExpressions.size(); ++index)
        arguments.push_back(call.argumentExpressions[index]);

    std::ostringstream callText;
    callText << call.functionExpression << '(';
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
        if (index != 0)
            callText << ", ";
        callText << arguments[index];
    }
    callText << ')';

    output << prefix << "-- instruction " << call.executionInstruction
           << ", T" << call.threadId << "/F" << call.frameSerial
           << ", pc " << call.pc << '\n';
    if (isSafeCallableExpression(call.functionExpression))
        output << prefix << callText.str() << '\n';
    else
        output << prefix << "-- observed call: " << singleLine(callText.str()) << '\n';
}

bool publishSegmentSource(
    std::string_view source,
    const std::filesystem::path& outputPath,
    std::string& error,
    const std::function<bool()>& cancellationRequested,
    bool* cancelled
)
{
    if (cancelled)
        *cancelled = false;
    if (cancellationRequested && cancellationRequested())
    {
        if (cancelled) *cancelled = true;
        error = "decompilation cancelled";
        return false;
    }

    if (!outputPath.parent_path().empty())
    {
        std::error_code directoryError;
        std::filesystem::create_directories(outputPath.parent_path(), directoryError);
        if (directoryError)
        {
            error = "unable to create decompiler output directory: " + directoryError.message();
            return false;
        }
    }

    static std::atomic<std::uint64_t> temporaryCounter{0};
    std::filesystem::path temporaryPath = outputPath;
    temporaryPath += ".tmp.segment." + std::to_string(temporaryCounter.fetch_add(1, std::memory_order_relaxed));
    {
        std::ofstream stream(temporaryPath, std::ios::binary | std::ios::trunc);
        if (!stream)
        {
            error = "unable to create temporary decompiler output: " + temporaryPath.string();
            return false;
        }
        stream.write(source.data(), static_cast<std::streamsize>(source.size()));
        stream.flush();
        if (!stream)
        {
            error = "failed while writing decompiler output: " + temporaryPath.string();
            std::error_code ignored;
            std::filesystem::remove(temporaryPath, ignored);
            return false;
        }
    }

    if (cancellationRequested && cancellationRequested())
    {
        if (cancelled) *cancelled = true;
        error = "decompilation cancelled";
        std::error_code ignored;
        std::filesystem::remove(temporaryPath, ignored);
        return false;
    }

    static std::mutex publicationMutex;
    std::lock_guard publicationLock(publicationMutex);
    if (cancellationRequested && cancellationRequested())
    {
        if (cancelled) *cancelled = true;
        error = "decompilation cancelled";
        std::error_code ignored;
        std::filesystem::remove(temporaryPath, ignored);
        return false;
    }

    std::error_code filesystemError;
    std::filesystem::remove(outputPath, filesystemError);
    filesystemError.clear();
    std::filesystem::rename(temporaryPath, outputPath, filesystemError);
    if (filesystemError)
    {
        error = "unable to publish decompiler output: " + filesystemError.message();
        std::error_code ignored;
        std::filesystem::remove(temporaryPath, ignored);
        return false;
    }
    return true;
}

bool isStandaloneLuauStatement(std::string_view text)
{
    Luau::Allocator allocator;
    Luau::AstNameTable names{allocator};
    const Luau::ParseResult parsed = Luau::Parser::parse(
        text.data(),
        text.size(),
        names,
        allocator
    );
    return parsed.errors.empty();
}

bool neutralizeNonterminalReturns(
    std::string& source,
    std::size_t& neutralized,
    std::string& error
)
{
    neutralized = 0;
    constexpr std::size_t maximumRepairs = 4096;
    while (neutralized < maximumRepairs)
    {
        Luau::Allocator allocator;
        Luau::AstNameTable names{allocator};
        const Luau::ParseResult parsed = Luau::Parser::parse(
            source.data(),
            source.size(),
            names,
            allocator
        );
        if (parsed.errors.empty())
            return true;

        const Luau::ParseError* returnError = nullptr;
        for (const Luau::ParseError& candidate : parsed.errors)
        {
            if (candidate.getMessage().find("got 'return'") != std::string::npos)
            {
                returnError = &candidate;
                break;
            }
        }
        if (!returnError)
        {
            const Luau::ParseError& first = parsed.errors.front();
            error = "Medal produced invalid Luau at line " +
                std::to_string(first.getLocation().begin.line + 1) + ": " +
                first.getMessage();
            return false;
        }

        const std::size_t reportedLine = returnError->getLocation().begin.line;
        std::vector<std::size_t> lineStarts{0};
        for (std::size_t line = 0; line < reportedLine; ++line)
        {
            const std::size_t newline = source.find('\n', lineStarts.back());
            if (newline == std::string::npos)
            {
                error = "Medal return repair points outside the generated source";
                return false;
            }
            lineStarts.push_back(newline + 1);
        }
        auto sourceLine = [&](std::size_t line) -> std::string_view {
            const std::size_t start = lineStarts[line];
            const std::size_t end = source.find('\n', start);
            return std::string_view{
                source.data() + start,
                (end == std::string::npos ? source.size() : end) - start,
            };
        };

        std::size_t targetLine = reportedLine;
        const std::string_view reportedText = sourceLine(reportedLine);
        const std::size_t reportedFirst = reportedText.find_first_not_of(" \t");
        if (reportedFirst != std::string_view::npos)
        {
            // Luau reports the statement *after* a return as invalid. For two
            // sequential returns this points at the final, valid terminator;
            // neutralize the preceding same-block return instead.
            for (std::size_t previous = reportedLine; previous > 0;)
            {
                --previous;
                const std::string_view candidate = sourceLine(previous);
                const std::size_t candidateFirst = candidate.find_first_not_of(" \t");
                if (candidateFirst == std::string_view::npos)
                    continue;
                if (candidateFirst == reportedFirst &&
                    candidate.substr(candidateFirst).starts_with("return") &&
                    (candidate.size() == candidateFirst + 6 ||
                        std::isspace(static_cast<unsigned char>(candidate[candidateFirst + 6]))))
                {
                    targetLine = previous;
                }
                break;
            }
        }

        const std::size_t lineStart = lineStarts[targetLine];
        const std::size_t newline = source.find('\n', lineStart);
        const std::size_t lineEnd = newline == std::string::npos ? source.size() : newline;
        const std::string_view line{source.data() + lineStart, lineEnd - lineStart};
        const std::size_t first = line.find_first_not_of(" \t");
        if (first == std::string_view::npos || !line.substr(first).starts_with("return") ||
            (line.size() > first + 6 &&
                !std::isspace(static_cast<unsigned char>(line[first + 6]))))
        {
            error = "Medal return repair did not find a return statement at line " +
                std::to_string(targetLine + 1);
            return false;
        }

        std::string payload(line.substr(first + 6));
        const std::size_t payloadStart = payload.find_first_not_of(" \t\r");
        if (payloadStart == std::string::npos)
            payload.clear();
        else
        {
            payload.erase(0, payloadStart);
            const std::size_t payloadEnd = payload.find_last_not_of(" \t\r");
            payload.resize(payloadEnd + 1);
        }

        std::string replacement(first, ' ');
        replacement += "--[[return]]";
        if (!payload.empty())
        {
            if (isStandaloneLuauStatement(payload))
                replacement += " " + payload;
            else
            {
                replacement += " do local __ignored_return_" +
                    std::to_string(neutralized + 1) + " = " + payload + " end";
            }
        }
        source.replace(lineStart, lineEnd - lineStart, replacement);
        ++neutralized;
    }

    error = "Medal output required more than " + std::to_string(maximumRepairs) +
        " nonterminal return repairs";
    return false;
}
} // namespace

ReassemblyDecompileResult decompileReassemblyContainer(
    std::span<const std::uint8_t> container,
    const std::function<bool()>& cancellationRequested
)
{
    ReassemblyDecompileResult result;
    if (cancellationRequested && cancellationRequested())
    {
        result.cancelled = true;
        result.error = "decompilation cancelled";
        return result;
    }

    constexpr std::array<std::uint8_t, 8> magic{'C', 'L', 'R', 'B', 'I', 'N', '1', 0};
    if (container.size() < magic.size() ||
        !std::equal(magic.begin(), magic.end(), container.begin()))
    {
        result.error = "symbolization output is not a CLRBIN1 reassembly container";
        return result;
    }

    Reader reader(container.subspan(magic.size()));
    std::uint32_t version = 0;
    std::uint32_t flags = 0;
    std::int32_t status = 0;
    std::uint32_t reserved = 0;
    std::uint64_t bytecodeSize = 0;
    std::uint64_t recordCount = 0;
    std::uint64_t stringCount = 0;
    if (!reader.read(version) || !reader.read(flags) || !reader.read(status) ||
        !reader.read(reserved) || !reader.read(bytecodeSize) ||
        !reader.read(recordCount) || !reader.read(stringCount))
    {
        result.error = "truncated CLRBIN1 header";
        return result;
    }
    (void)reserved;
    (void)stringCount;

    if (version != 1)
    {
        result.error = "unsupported CLRBIN format version " + std::to_string(version);
        return result;
    }
    std::string luauVersion;
    std::string chunkName;
    std::string executionError;
    if (!reader.readString(luauVersion) || !reader.readString(chunkName) || !reader.readString(executionError))
    {
        result.error = "truncated CLRBIN metadata";
        return result;
    }
    if (bytecodeSize == 0 || bytecodeSize > std::numeric_limits<std::size_t>::max())
    {
        result.error = bytecodeSize == 0
            ? "CLRBIN container does not contain Luau bytecode"
            : "CLRBIN bytecode size is unsupported on this platform";
        return result;
    }

    const std::span<const std::uint8_t> bytecode = reader.readBytes(static_cast<std::size_t>(bytecodeSize));
    if (bytecode.size() != bytecodeSize)
    {
        result.error = "truncated Luau bytecode payload in CLRBIN container";
        return result;
    }

    medal::DecompileOptions options;
    options.format = medal::BytecodeFormat::Luau;
    options.output_mode = medal::OutputMode::Decompiled;
    options.luau_opcode_key = 1;
    options.include_banner = false;
    options.include_diagnostics_as_comments = false;
    options.include_instruction_comments = false;
    options.preserve_debug_names = true;
    options.prefer_structured_control_flow = true;
    options.allow_state_machine_fallback = true;
    options.strict = false;
    options.cancellation_requested = cancellationRequested;

    const medal::DecompileResult decompiled = medal::decompile(bytecode, options);
    for (const medal::Diagnostic& diagnostic : decompiled.diagnostics)
    {
        if (diagnostic.code == "cancelled")
            result.cancelled = true;
        result.diagnostics.push_back(formatDiagnostic(diagnostic));
    }

    if (result.cancelled || (cancellationRequested && cancellationRequested()))
    {
        result.cancelled = true;
        result.error = "decompilation cancelled";
        return result;
    }

    if (!decompiled.success && decompiled.source.empty())
    {
        result.error = "Medal could not decompile the captured Luau bytecode";
        if (!result.diagnostics.empty())
            result.error += ": " + result.diagnostics.front();
        return result;
    }

    auto sanitizeComment = [](std::string text) {
        std::size_t position = 0;
        while ((position = text.find("]]", position)) != std::string::npos)
        {
            text.replace(position, 2, "] ]");
            position += 3;
        }
        return text;
    };

    std::ostringstream output;
    output << "--[[\n"
           << "CustomLuau live symbolization decompile\n"
           << "chunk: " << sanitizeComment(chunkName) << '\n'
           << "luau source version: " << sanitizeComment(luauVersion) << '\n'
           << "dynamic instruction records captured: " << recordCount << '\n'
           << "container flags: 0x" << std::hex << std::uppercase << flags << std::dec << '\n'
           << "vm status snapshot: " << status << '\n';
    if (!executionError.empty())
        output << "execution error: " << sanitizeComment(executionError) << '\n';
    output << "]]\n\n";

    if (decompiled.source.empty())
        output << "-- Medal produced no source for this chunk.\n";
    else
        output << decompiled.source;

    result.source = output.str();
    if (result.source.back() != '\n')
        result.source.push_back('\n');
    result.ok = true;
    return result;
}

ReassemblyDecompileResult decompileRuntimeSnapshot(
    const RuntimeDecompileSnapshot& snapshot,
    const std::function<bool()>& cancellationRequested
)
{
    ReassemblyDecompileResult result;
    if (cancellationRequested && cancellationRequested())
    {
        result.cancelled = true;
        result.error = "decompilation cancelled";
        return result;
    }
    if (snapshot.compiledBytecode.empty())
    {
        result.error = "the symbolizer snapshot does not contain Luau bytecode";
        return result;
    }

    medal::DecompileOptions options = runtimeDecompileOptions(snapshot, cancellationRequested);

    const medal::DecompileResult decompiled = medal::decompile_luau_execution_stream(
        snapshot.compiledBytecode,
        snapshot.instructions,
        options
    );
    for (const medal::Diagnostic& diagnostic : decompiled.diagnostics)
    {
        if (diagnostic.code == "cancelled")
            result.cancelled = true;
        result.diagnostics.push_back(formatDiagnostic(diagnostic));
    }
    if (result.cancelled || (cancellationRequested && cancellationRequested()))
    {
        result.cancelled = true;
        result.error = "decompilation cancelled";
        return result;
    }
    if (!decompiled.success && decompiled.source.empty())
    {
        result.error = "Medal could not decompile the cumulative execution stream";
        if (!result.diagnostics.empty())
            result.error += ": " + result.diagnostics.front();
        return result;
    }

    result.source = decompiled.source;
    if (result.source.empty() || result.source.back() != '\n')
        result.source.push_back('\n');
    result.ok = true;
    return result;
}

bool writeDecompiledArtifact(
    std::span<const std::uint8_t> container,
    const std::filesystem::path& outputPath,
    std::string& error,
    std::vector<std::string>* diagnostics,
    const std::function<bool()>& cancellationRequested,
    bool* cancelled
)
{
    if (cancelled)
        *cancelled = false;

    ReassemblyDecompileResult result = decompileReassemblyContainer(container, cancellationRequested);
    if (diagnostics)
        *diagnostics = result.diagnostics;
    if (!result.ok)
    {
        if (cancelled)
            *cancelled = result.cancelled;
        error = std::move(result.error);
        return false;
    }

    if (cancellationRequested && cancellationRequested())
    {
        if (cancelled)
            *cancelled = true;
        error = "decompilation cancelled";
        return false;
    }

    if (!outputPath.parent_path().empty())
    {
        std::error_code directoryError;
        std::filesystem::create_directories(outputPath.parent_path(), directoryError);
        if (directoryError)
        {
            error = "unable to create decompiler output directory: " + directoryError.message();
            return false;
        }
    }

    static std::atomic<std::uint64_t> temporaryCounter{0};
    std::filesystem::path temporaryPath = outputPath;
    temporaryPath += ".tmp." + std::to_string(temporaryCounter.fetch_add(1, std::memory_order_relaxed));
    {
        std::ofstream stream(temporaryPath, std::ios::binary | std::ios::trunc);
        if (!stream)
        {
            error = "unable to create temporary decompiler output: " + temporaryPath.string();
            return false;
        }
        stream.write(result.source.data(), static_cast<std::streamsize>(result.source.size()));
        stream.flush();
        if (!stream)
        {
            error = "failed while writing decompiler output: " + temporaryPath.string();
            std::error_code ignored;
            std::filesystem::remove(temporaryPath, ignored);
            return false;
        }
    }

    if (cancellationRequested && cancellationRequested())
    {
        if (cancelled)
            *cancelled = true;
        error = "decompilation cancelled";
        std::error_code ignored;
        std::filesystem::remove(temporaryPath, ignored);
        return false;
    }

    // Serialize publication across periodic and final workers.  The final
    // cancellation check must be protected by the same lock as remove/rename;
    // otherwise a stale pass could wait behind a newer pass and then replace
    // its output on Windows, where rename-over-existing is unavailable.
    static std::mutex publicationMutex;
    std::lock_guard publicationLock(publicationMutex);
    if (cancellationRequested && cancellationRequested())
    {
        if (cancelled)
            *cancelled = true;
        error = "decompilation cancelled";
        std::error_code ignored;
        std::filesystem::remove(temporaryPath, ignored);
        return false;
    }

    std::error_code filesystemError;
    std::filesystem::remove(outputPath, filesystemError);
    filesystemError.clear();
    std::filesystem::rename(temporaryPath, outputPath, filesystemError);
    if (filesystemError)
    {
        error = "unable to publish decompiler output: " + filesystemError.message();
        std::error_code ignored;
        std::filesystem::remove(temporaryPath, ignored);
        return false;
    }
    return true;
}

bool writeDecompiledArtifact(
    const RuntimeDecompileSnapshot& snapshot,
    const std::filesystem::path& outputPath,
    std::string& error,
    std::vector<std::string>* diagnostics,
    const std::function<bool()>& cancellationRequested,
    bool* cancelled,
    bool autoOptimize
)
{
    if (cancelled)
        *cancelled = false;
    if (cancellationRequested && cancellationRequested())
    {
        if (cancelled) *cancelled = true;
        error = "decompilation cancelled";
        return false;
    }
    if (snapshot.compiledBytecode.empty())
    {
        error = "the symbolizer snapshot does not contain Luau bytecode";
        return false;
    }

    std::vector<std::uint8_t> decompilerBytecode = snapshot.compiledBytecode;
    std::vector<std::string> formattedDiagnostics;
    if (!snapshot.executedBytecodeLocations.empty())
    {
        LuauBytecodeSliceResult instrumented = sliceLuauBytecodeByFunctions(
            decompilerBytecode,
            snapshot.executedBytecodeLocations
        );
        if (!instrumented.ok)
        {
            error = instrumented.error.empty()
                ? "unable to reconstruct the instrumented Luau bytecode path"
                : std::move(instrumented.error);
            return false;
        }
        decompilerBytecode = std::move(instrumented.bytecode);
        std::ostringstream summary;
        summary << "instrumented bytecode path retained "
                << instrumented.retainedInstructions << " instruction(s) and removed "
                << instrumented.removedInstructions << " unexecuted instruction(s)";
        formattedDiagnostics.push_back(summary.str());
    }
    if (autoOptimize)
    {
        LlvmLuauBytecodeOptimizationResult optimized = optimizeLuauBytecodeWithLlvm(
            decompilerBytecode,
            cancellationRequested,
            [](std::string_view stage, std::uint64_t current, std::uint64_t total) {
                std::cerr << "full decompile LLVM: " << stage;
                if (total != 0)
                    std::cerr << ' ' << current << '/' << total;
                else if (current != 0)
                    std::cerr << ' ' << current;
                std::cerr << '\n' << std::flush;
            }
        );
        if (!optimized.ok)
        {
            if (optimized.cancelled && cancelled)
                *cancelled = true;
            error = optimized.error.empty()
                ? "LLVM could not optimize the traced Luau bytecode"
                : std::move(optimized.error);
            return false;
        }
        decompilerBytecode = std::move(optimized.bytecode);
        std::ostringstream summary;
        summary << "Luau bytecode/LLVM round trip (O2): "
                << optimized.bytecodeStats.functionCount << " function(s), "
                << optimized.bytecodeStats.graphInstructionCount
                << " graph instruction(s), "
                << optimized.bytecodeStats.rewrittenInstructions
                << " instruction(s) rewritten, "
                << optimized.bytecodeStats.fallbackFunctions
                << " function(s) retained without local graph rewrites; "
                << optimized.bytecodeStats.inputBytes << " -> "
                << optimized.bytecodeStats.outputBytes << " byte(s); library "
                << optimized.llvmLibrary;
        formattedDiagnostics.push_back(summary.str());
    }

    if (!outputPath.parent_path().empty())
    {
        std::error_code directoryError;
        std::filesystem::create_directories(outputPath.parent_path(), directoryError);
        if (directoryError)
        {
            error = "unable to create decompiler output directory: " + directoryError.message();
            return false;
        }
    }

    static std::atomic<std::uint64_t> temporaryCounter{0};
    std::filesystem::path temporaryPath = outputPath;
    temporaryPath += ".tmp.full." +
        std::to_string(temporaryCounter.fetch_add(1, std::memory_order_relaxed));
    auto removeTemporary = [&] {
        std::error_code ignored;
        std::filesystem::remove(temporaryPath, ignored);
    };

    medal::DecompileResult decompiled;
    {
        std::ofstream stream(temporaryPath, std::ios::binary | std::ios::trunc);
        if (!stream)
        {
            error = "unable to create temporary decompiler output: " + temporaryPath.string();
            return false;
        }

        if (snapshot.reconstructPrototypeScopes)
        {
            medal::DecompileOptions options = structuredDecompileOptions(
                snapshot,
                cancellationRequested
            );
            decompiled = medal::decompile(decompilerBytecode, options);
            stream.write(
                decompiled.source.data(),
                static_cast<std::streamsize>(decompiled.source.size())
            );
        }
        else
        {
            medal::DecompileOptions options = runtimeDecompileOptions(
                snapshot,
                cancellationRequested
            );
            decompiled = medal::decompile_luau_execution_stream_to(
                decompilerBytecode,
                snapshot.instructions,
                stream,
                options
            );
        }
        stream.flush();
        if (!stream)
        {
            error = "failed while writing decompiler output: " + temporaryPath.string();
            stream.close();
            removeTemporary();
            return false;
        }
    }

    formattedDiagnostics.reserve(formattedDiagnostics.size() + decompiled.diagnostics.size());
    bool wasCancelled = false;
    for (const medal::Diagnostic& diagnostic : decompiled.diagnostics)
    {
        if (diagnostic.code == "cancelled")
            wasCancelled = true;
        formattedDiagnostics.push_back(formatDiagnostic(diagnostic));
    }
    if (wasCancelled || (cancellationRequested && cancellationRequested()))
    {
        if (cancelled) *cancelled = true;
        error = "decompilation cancelled";
        removeTemporary();
        return false;
    }
    if (!decompiled.success)
    {
        error = "Medal could not decompile the cumulative execution stream";
        if (!formattedDiagnostics.empty())
            error += ": " + formattedDiagnostics.front();
        if (diagnostics)
            *diagnostics = formattedDiagnostics;
        removeTemporary();
        return false;
    }

    if (diagnostics)
        *diagnostics = formattedDiagnostics;

    // Periodic and final full-stream workers share this publication lock. The
    // cancellation check is inside the lock so a stale periodic pass cannot
    // replace a newer final artifact after waiting on Windows rename rules.
    static std::mutex publicationMutex;
    std::lock_guard publicationLock(publicationMutex);
    if (cancellationRequested && cancellationRequested())
    {
        if (cancelled) *cancelled = true;
        error = "decompilation cancelled";
        removeTemporary();
        return false;
    }

    std::error_code filesystemError;
    std::filesystem::remove(outputPath, filesystemError);
    filesystemError.clear();
    std::filesystem::rename(temporaryPath, outputPath, filesystemError);
    if (filesystemError)
    {
        error = "unable to publish decompiler output: " + filesystemError.message();
        removeTemporary();
        return false;
    }
    return true;
}


ReassemblyDecompileResult decompileSegmentedSnapshot(
    const SegmentedDecompileSnapshot& snapshot,
    std::uint64_t segmentIndex,
    const std::function<bool()>& cancellationRequested
)
{
    ReassemblyDecompileResult result;
    if (cancellationRequested && cancellationRequested())
    {
        result.cancelled = true;
        result.error = "decompilation cancelled";
        return result;
    }
    if (snapshot.compiledBytecode.empty())
    {
        result.error = "the segmented symbolizer snapshot does not contain Luau bytecode";
        return result;
    }

    std::vector<medal::ExecutionSliceInstruction> records;
    records.reserve(snapshot.instructions.size());
    for (const SegmentedInstructionRecord& instruction : snapshot.instructions)
    {
        if (instruction.functionIndex < 0 || instruction.pc < 0)
            continue;
        medal::ExecutionSliceInstruction record;
        record.sequence = instruction.discoverySequence;
        record.function_index = static_cast<std::size_t>(instruction.functionIndex);
        record.program_counter = static_cast<std::uint32_t>(instruction.pc);
        record.thread_id = instruction.threadId;
        record.frame_serial = instruction.frameSerial;
        records.push_back(record);
    }

    medal::DecompileOptions options;
    options.format = medal::BytecodeFormat::Luau;
    options.output_mode = medal::OutputMode::Decompiled;
    options.luau_opcode_key = 1;
    options.include_banner = false;
    options.include_diagnostics_as_comments = false;
    options.include_instruction_comments = snapshot.includeComments;
    options.preserve_debug_names = true;
    options.prefer_structured_control_flow = false;
    options.allow_state_machine_fallback = false;
    options.strict = false;
    options.cancellation_requested = cancellationRequested;

    medal::DecompileResult decompiled;
    if (records.empty())
    {
        // Numbered segmented output advances once per completed decompiler pass,
        // even when no new instruction body was discovered during the interval.
        decompiled.success = true;
        decompiled.detected_format = medal::BytecodeFormat::Luau;
    }
    else
    {
        decompiled = medal::decompile_luau_execution_slice(
            snapshot.compiledBytecode,
            records,
            options
        );
    }
    for (const medal::Diagnostic& diagnostic : decompiled.diagnostics)
    {
        if (diagnostic.code == "cancelled")
            result.cancelled = true;
        result.diagnostics.push_back(formatDiagnostic(diagnostic));
    }
    if (result.cancelled || (cancellationRequested && cancellationRequested()))
    {
        result.cancelled = true;
        result.error = "decompilation cancelled";
        return result;
    }
    if (!decompiled.success && decompiled.source.empty())
    {
        result.error = "Medal could not decompile the newly discovered execution slice";
        if (!result.diagnostics.empty())
            result.error += ": " + result.diagnostics.front();
        return result;
    }

    auto sanitizeComment = [](std::string text) {
        std::size_t position = 0;
        while ((position = text.find("]]", position)) != std::string::npos)
        {
            text.replace(position, 2, "] ]");
            position += 3;
        }
        return text;
    };

    const std::size_t highSignalCallCount = static_cast<std::size_t>(std::count_if(
        snapshot.calls.begin(),
        snapshot.calls.end(),
        isHighSignalCall
    ));

    std::ostringstream output;
    if (snapshot.includeComments)
    {
        output << "--[[\n"
               << "CustomLuau segmented live decompilation\n"
               << "segment: " << segmentIndex << '\n'
               << "snapshot: " << (snapshot.finalSnapshot ? "final" : "interval") << '\n'
               << "scope: " << (snapshot.cumulative ? "cumulative" : "delta") << '\n'
               << "chunk: " << sanitizeComment(snapshot.chunkName) << '\n'
               << "luau source version: " << sanitizeComment(snapshot.luauVersion) << '\n'
               << (snapshot.cumulative ? "all discovered executed instructions: " : "newly discovered instructions: ")
               << snapshot.instructions.size() << '\n'
               << (snapshot.cumulative ? "all runtime calls observed: " : "new runtime calls observed: ")
               << snapshot.calls.size() << '\n'
               << "high-signal behavior calls: " << highSignalCallCount << '\n'
               << "total executed instructions at snapshot: " << snapshot.totalExecutedInstructions << '\n'
               << "container flags: 0x" << std::hex << std::uppercase << snapshot.flags << std::dec << '\n'
               << "vm status snapshot: " << snapshot.status << '\n';
        if (!snapshot.executionError.empty())
            output << "execution error: " << sanitizeComment(snapshot.executionError) << '\n';
        output << "]]\n\n";
    }

    if (highSignalCallCount != 0)
    {
        if (snapshot.includeComments)
            output << "-- High-signal observed behavior (output and Instance calls), shown before decoder noise.\n"
                   << "-- Duplicated from the complete runtime-call transcript below; disabled to avoid replaying side effects.\n";
        output << "if false then\n";
        for (const SegmentedCallRecord& call : snapshot.calls)
        {
            if (isHighSignalCall(call))
                emitSegmentedCall(output, call);
        }
        output << "end\n\n";
    }

    if (!snapshot.calls.empty())
    {
        if (snapshot.includeComments)
            output << "-- Runtime-resolved native and Instance calls observed in this "
                   << (snapshot.cumulative ? "complete execution" : "segment") << ".\n"
                   << "-- The block is disabled so opening or running this artifact does not replay side effects.\n";
        output << "if false then\n";
        for (const SegmentedCallRecord& call : snapshot.calls)
            emitSegmentedCall(output, call);
        output << "end\n\n";
    }

    if (decompiled.source.empty() && snapshot.includeComments)
        output << "-- No newly discovered instruction bodies were available.\n";
    else
        output << decompiled.source;

    result.source = output.str();
    if (result.source.empty() || result.source.back() != '\n')
        result.source.push_back('\n');
    result.ok = true;
    return result;
}

bool writeSegmentedDecompiledArtifact(
    const SegmentedDecompileSnapshot& snapshot,
    std::uint64_t segmentIndex,
    const std::filesystem::path& outputPath,
    std::string& error,
    std::vector<std::string>* diagnostics,
    const std::function<bool()>& cancellationRequested,
    bool* cancelled,
    bool autoOptimize
)
{
    if (cancelled)
        *cancelled = false;
    ReassemblyDecompileResult result = decompileSegmentedSnapshot(snapshot, segmentIndex, cancellationRequested);
    if (!result.ok)
    {
        if (cancelled)
            *cancelled = result.cancelled;
        error = std::move(result.error);
        return false;
    }
    if (autoOptimize)
    {
        LlvmLuauOptimizationResult optimized = optimizeLuauAssemblyWithLlvm(
            result.source,
            cancellationRequested
        );
        if (!optimized.ok)
        {
            if (optimized.cancelled && cancelled)
                *cancelled = true;
            error = optimized.error.empty()
                ? "LLVM could not optimize the segmented Luau assembly"
                : std::move(optimized.error);
            return false;
        }
        result.source = std::move(optimized.source);
        std::ostringstream summary;
        summary << "LLVM auto-optimize (O2): "
                << optimized.stats.liftedAssignments << " register assignments and "
                << optimized.stats.liftedTableStores << " table stores lifted across "
                << optimized.stats.optimizedBlocks << " block(s); "
                << optimized.stats.opaqueInstructions << " dynamic instructions preserved as barriers; library "
                << optimized.llvmLibrary;
        result.diagnostics.push_back(summary.str());
    }
    if (diagnostics)
        *diagnostics = result.diagnostics;
    return publishSegmentSource(result.source, outputPath, error, cancellationRequested, cancelled);
}

bool writeAutonomousReconstructionArtifact(
    const AutonomousReconstructionResult& reconstruction,
    const std::filesystem::path& assemblyOutputPath,
    const std::filesystem::path& decompileOutputPath,
    std::string& error,
    std::vector<std::string>* diagnostics,
    const std::function<bool()>& cancellationRequested,
    bool* cancelled,
    bool autoOptimize
)
{
    if (cancelled)
        *cancelled = false;
    if (!reconstruction.ok)
    {
        error = reconstruction.error.empty()
            ? "autonomous reconstruction failed"
            : reconstruction.error;
        return false;
    }

    std::vector<std::string> resultDiagnostics;
    {
        std::ostringstream summary;
        summary << "autonomous reconstruction: "
                << reconstruction.retainedTriggerCount << '/'
                << reconstruction.triggerCount << " trigger(s) retained, "
                << reconstruction.allowedWriteNodes << '/' << reconstruction.totalWriteNodes
                << " write node(s), " << reconstruction.allowedInstructions.size()
                << " executed write event(s), and "
                << reconstruction.allowedBytecodeLocations.size()
                << " exact dynamic dependency location(s) selected across "
                << reconstruction.survivingFunctionCount
                << " executed function(s) from Lua C-closure roots at branch depth "
                << reconstruction.branchDepth
                << "; the selected versioned write graph was lowered as the survivor";
        resultDiagnostics.push_back(summary.str());
    }
    if (reconstruction.usedFileSpill)
    {
        constexpr double mib = 1024.0 * 1024.0;
        std::ostringstream summary;
        summary << std::fixed << std::setprecision(1)
                << "autonomous spill: switched new provenance records from the RAM fast path to temporary mapped files at "
                << static_cast<double>(reconstruction.availableMemoryAtSpill) / mib
                << " MiB available; "
                << static_cast<double>(reconstruction.spillUsedBytes) / mib
                << " MiB used in "
                << static_cast<double>(reconstruction.spillMappedBytes) / mib
                << " MiB in active bounded mapping windows";
        resultDiagnostics.push_back(summary.str());
    }
    if (reconstruction.survivingBytecode.empty())
    {
        error = "autonomous reconstruction did not provide its concrete surviving Luau bytecode";
        return false;
    }

    std::vector<std::uint8_t> survivingBytecode = reconstruction.survivingBytecode;
    std::filesystem::path survivorBytecodePath = assemblyOutputPath;
    survivorBytecodePath.replace_extension(".luauc");
    const std::string_view survivorBytes{
        reinterpret_cast<const char*>(survivingBytecode.data()),
        survivingBytecode.size(),
    };
    bool survivorPublicationCancelled = false;
    if (!publishSegmentSource(
            survivorBytes,
            survivorBytecodePath,
            error,
            cancellationRequested,
            &survivorPublicationCancelled))
    {
        if (cancelled)
            *cancelled = survivorPublicationCancelled;
        return false;
    }
    resultDiagnostics.push_back(
        "published pre-second-pass survivor bytecode to " +
        survivorBytecodePath.string()
    );
    if (autoOptimize)
    {
        LlvmLuauBytecodeOptimizationResult optimized = optimizeLuauBytecodeWithLlvm(
            survivingBytecode,
            cancellationRequested,
            [](std::string_view stage, std::uint64_t current, std::uint64_t total) {
                std::cerr << "autonomous final LLVM: " << stage;
                if (total != 0)
                    std::cerr << ' ' << current << '/' << total;
                else if (current != 0)
                    std::cerr << ' ' << current;
                std::cerr << '\n' << std::flush;
            },
            LlvmLuauBytecodeOptimizationOptions{.preserveAutonomousSites = true}
        );
        if (!optimized.ok)
        {
            if (optimized.cancelled && cancelled)
                *cancelled = true;
            error = optimized.error.empty()
                ? "LLVM could not optimize the surviving autonomous Luau bytecode"
                : std::move(optimized.error);
            return false;
        }
        survivingBytecode = std::move(optimized.bytecode);
        std::ostringstream summary;
        summary << "function-scoped survivor/LLVM round trip (O2): "
                << optimized.bytecodeStats.functionCount << " function(s), "
                << optimized.bytecodeStats.graphInstructionCount
                << " graph instruction(s), "
                << optimized.bytecodeStats.rewrittenInstructions
                << " instruction(s) rewritten, "
                << optimized.bytecodeStats.fallbackFunctions
                << " function(s) retained without local graph rewrites; "
                << optimized.bytecodeStats.inputBytes << " -> "
                << optimized.bytecodeStats.outputBytes << " byte(s); library "
                << optimized.llvmLibrary;
        resultDiagnostics.push_back(summary.str());

        std::filesystem::path optimizedBytecodePath = assemblyOutputPath;
        optimizedBytecodePath.replace_extension(".optimized.luauc");
        const std::string_view optimizedBytes{
            reinterpret_cast<const char*>(survivingBytecode.data()),
            survivingBytecode.size(),
        };
        bool optimizedPublicationCancelled = false;
        if (!publishSegmentSource(
                optimizedBytes,
                optimizedBytecodePath,
                error,
                cancellationRequested,
                &optimizedPublicationCancelled))
        {
            if (cancelled)
                *cancelled = optimizedPublicationCancelled;
            return false;
        }
        resultDiagnostics.push_back(
            "published post-second-pass survivor bytecode to " +
            optimizedBytecodePath.string()
        );
    }

    medal::DecompileOptions options;
    options.format = medal::BytecodeFormat::Luau;
    options.output_mode = medal::OutputMode::Decompiled;
    options.luau_opcode_key = 1;
    options.include_banner = false;
    options.include_diagnostics_as_comments = false;
    options.include_instruction_comments = false;
    options.preserve_debug_names = true;
    options.prefer_structured_control_flow = true;
    options.allow_state_machine_fallback = true;
    options.strict = false;
    options.cancellation_requested = cancellationRequested;
    options.progress_callback = [](std::string_view stage, std::size_t current, std::size_t total) {
        std::cerr << "autonomous final decompile: " << stage;
        if (total != 0)
            std::cerr << " " << current << '/' << total;
        std::cerr << '\n' << std::flush;
    };
    // Autonomous graphs are generated locally and can legitimately exceed
    // Medal's conservative untrusted-input defaults. Bound the scalable
    // limits by physical properties of this already-validated local chunk:
    // no function can contain more words than the entire file has uint32s,
    // and decoded item counts cannot exceed the serialized byte count.
    options.limits.max_input_bytes = std::max(
        options.limits.max_input_bytes,
        survivingBytecode.size()
    );
    const std::size_t physicalInstructionWordLimit =
        survivingBytecode.size() / sizeof(std::uint32_t) +
        (survivingBytecode.size() % sizeof(std::uint32_t) != 0 ? 1u : 0u);
    options.limits.max_instructions_per_function = std::max(
        options.limits.max_instructions_per_function,
        physicalInstructionWordLimit
    );
    options.limits.max_constants_per_function = std::max(
        options.limits.max_constants_per_function,
        physicalInstructionWordLimit
    );
    options.limits.max_strings = std::max(
        options.limits.max_strings,
        survivingBytecode.size()
    );
    options.limits.max_string_bytes = std::max(
        options.limits.max_string_bytes,
        survivingBytecode.size()
    );
    options.limits.max_total_items = std::max(
        options.limits.max_total_items,
        survivingBytecode.size()
    );
    medal::DecompileResult decompiled = medal::decompile(survivingBytecode, options);
    for (const medal::Diagnostic& diagnostic : decompiled.diagnostics)
    {
        if (diagnostic.code == "cancelled")
        {
            if (cancelled)
                *cancelled = true;
        }
        resultDiagnostics.push_back(formatDiagnostic(diagnostic));
    }
    if ((cancellationRequested && cancellationRequested()) ||
        (cancelled && *cancelled))
    {
        error = "decompilation cancelled";
        return false;
    }
    if (!decompiled.success || decompiled.source.empty())
    {
        error = "Medal could not decompile the function-scoped autonomous Luau bytecode";
        if (!resultDiagnostics.empty())
            error += ": " + resultDiagnostics.back();
        return false;
    }
    std::size_t neutralizedReturns = 0;
    if (!neutralizeNonterminalReturns(
            decompiled.source,
            neutralizedReturns,
            error))
    {
        return false;
    }
    if (neutralizedReturns != 0)
    {
        resultDiagnostics.push_back(
            "neutralized " + std::to_string(neutralizedReturns) +
            " nonterminal decompiler return statement(s)"
        );
    }
    if (decompiled.source.back() != '\n')
        decompiled.source.push_back('\n');
    bool assemblyCancelled = false;
    if (!publishSegmentSource(
            decompiled.source,
            assemblyOutputPath,
            error,
            cancellationRequested,
            &assemblyCancelled))
    {
        if (cancelled)
            *cancelled = assemblyCancelled;
        return false;
    }
    resultDiagnostics.push_back(
        "published the canonical function-scoped autonomous source to " +
        assemblyOutputPath.string()
    );
    if (diagnostics)
        *diagnostics = std::move(resultDiagnostics);
    return publishSegmentSource(
        decompiled.source,
        decompileOutputPath,
        error,
        cancellationRequested,
        cancelled
    );
}
bool decompiledSourceUsesDispatcherScaffolding(std::string_view source)
{
    return source.find("__frames") != std::string_view::npos ||
        (source.find("local __pc =") != std::string_view::npos &&
            source.find("while true do") != std::string_view::npos);
}
