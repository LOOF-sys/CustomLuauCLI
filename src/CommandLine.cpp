#include "CommandLine.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{
std::string_view trim(std::string_view text)
{
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
        text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
        text.remove_suffix(1);
    return text;
}

bool parseBoolean(std::string_view text, bool& value)
{
    text = trim(text);
    std::string lowered(text);
    std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });

    if (lowered == "true" || lowered == "1" || lowered == "yes" || lowered == "on")
    {
        value = true;
        return true;
    }
    if (lowered == "false" || lowered == "0" || lowered == "no" || lowered == "off")
    {
        value = false;
        return true;
    }
    return false;
}

bool parseLevel(std::string_view argument, char prefix, int& output)
{
    if (argument.size() != 3 || argument[0] != '-' || argument[1] != prefix)
        return false;

    if (argument[2] < '0' || argument[2] > '2')
        return false;

    output = argument[2] - '0';
    return true;
}

bool consumeValue(int argc, char** argv, int& index, std::string_view option, std::string& value, std::string& error)
{
    if (++index >= argc)
    {
        error = "missing value after " + std::string(option);
        return false;
    }

    value = argv[index];
    return true;
}

// The compiler knobs accept both "--name value" and "--name=value", matching
// how the neighbouring -O/-g levels are spelled.
bool compilerOptionValue(int argc, char** argv, int& index, std::string_view argument,
                         std::string_view name, std::string& value, std::string& error)
{
    if (argument == name)
        return consumeValue(argc, argv, index, name, value, error);

    value = std::string(argument.substr(name.size() + 1));
    return true;
}

bool parseBoundedLevel(const std::string& value, int low, int high, int& output)
{
    if (value.size() != 1 || value[0] < '0' + low || value[0] > '0' + high)
        return false;

    output = value[0] - '0';
    return true;
}

// Names arrive comma separated so a list fits in one argument, and the flag
// repeats so a long list can be split across several.
void appendNames(std::string_view value, std::vector<std::string>& output)
{
    std::size_t start = 0;
    while (start <= value.size())
    {
        const std::size_t end = value.find(',', start);
        const std::string_view name = value.substr(start, end == std::string_view::npos ? end : end - start);
        if (!name.empty())
            output.emplace_back(name);
        if (end == std::string_view::npos)
            break;
        start = end + 1;
    }
}

bool parseUnsigned(std::string_view option, const std::string& value,
                   std::uint64_t& out, std::string& error)
{
    if (value.empty() ||
        value.find_first_not_of("0123456789") != std::string::npos)
    {
        error = std::string(option) + " expects a non-negative integer";
        return false;
    }
    try
    {
        out = std::stoull(value);
    }
    catch (const std::exception&)
    {
        error = std::string(option) + " value is out of range";
        return false;
    }
    return true;
}

bool collectBracketList(
    int argc,
    char** argv,
    int& index,
    std::string_view option,
    std::string_view initial,
    std::string& list,
    std::string& error
)
{
    std::string assembled(initial);
    if (assembled.empty())
    {
        if (++index >= argc)
        {
            error = std::string(option) + " requires a bracketed tuple";
            return false;
        }
        assembled = argv[index];
    }

    while (assembled.find(']') == std::string::npos)
    {
        if (++index >= argc)
        {
            error = "unterminated " + std::string(option) + " tuple; expected ']'";
            return false;
        }
        assembled.push_back(' ');
        assembled += argv[index];
    }

    const std::string_view text = trim(assembled);
    if (text.size() < 2 || text.front() != '[' || text.back() != ']')
    {
        error = std::string(option) + " requires [value,value,...]";
        return false;
    }

    const std::size_t firstClose = text.find(']');
    if (firstClose != text.size() - 1)
    {
        error = "unexpected text after the " + std::string(option) + " tuple";
        return false;
    }

    list.assign(text.substr(1, text.size() - 2));
    return true;
}

std::vector<std::string_view> splitTuple(std::string_view text)
{
    std::vector<std::string_view> fields;
    if (trim(text).empty())
        return fields;

    std::size_t start = 0;
    for (std::size_t i = 0; i <= text.size(); ++i)
    {
        if (i == text.size() || text[i] == ',')
        {
            fields.push_back(trim(text.substr(start, i - start)));
            start = i + 1;
        }
    }
    return fields;
}

bool parseSymbolizeTuple(
    std::string_view tuple,
    SymbolizeTupleOptions& options,
    std::string_view option,
    std::string& error
)
{
    const std::vector<std::string_view> fields = splitTuple(tuple);
    if (fields.empty())
    {
        error = std::string(option) + " tuple must contain at least one value";
        return false;
    }
    if (fields.size() > 4)
    {
        error = std::string(option) + " accepts at most 4 positional values";
        return false;
    }

    auto parseBoolAt = [&](std::size_t index, bool& destination, std::string_view name) {
        if (index >= fields.size())
            return true;
        if (fields[index].empty() || !parseBoolean(fields[index], destination))
        {
            error = std::string(option) + " field " + std::to_string(index + 1) + " (" +
                std::string(name) + ") requires true or false";
            return false;
        }
        return true;
    };

    if (!parseBoolAt(0, options.disassemble, "disassemble")) return false;
    if (!parseBoolAt(1, options.finalFullAssemblyDecompile,
            "final full assembly decompile")) return false;
    if (!parseBoolAt(2, options.llvmEndOptimization,
            "LLVM end optimization")) return false;
    if (fields.size() > 3)
    {
        const std::string_view value = fields[3];
        int depth = 0;
        const auto [end, parseError] = std::from_chars(
            value.data(), value.data() + value.size(), depth);
        if (value.empty() || parseError != std::errc{} || end != value.data() + value.size() || depth < 0)
        {
            error = std::string(option) +
                " field 4 (autonomous reconstruction depth) requires a non-negative integer";
            return false;
        }
        options.autonomousReconstructionDepth = depth;
    }

    if (options.llvmEndOptimization && !options.finalFullAssemblyDecompile)
    {
        error = std::string(option) + " field 3 (LLVM end optimization) requires field 2 "
            "(final full assembly decompile) to be true";
        return false;
    }
    if (options.autonomousReconstructionDepth > 0 && !options.finalFullAssemblyDecompile)
    {
        error = std::string(option) + " field 4 (autonomous reconstruction depth) requires field 2 "
            "(final full assembly decompile) to be true";
        return false;
    }

    options.enabled = true;
    return true;
}

bool parseDevirtualizationTuple(
    std::string_view tuple,
    DevirtualizationOptions& options,
    std::string_view option,
    std::string& error
)
{
    const std::vector<std::string_view> fields = splitTuple(tuple);
    if (fields.size() > 1)
    {
        error = std::string(option) + " accepts at most one profile value";
        return false;
    }

    std::string profile = fields.empty() ? "auto" : std::string(trim(fields.front()));
    std::transform(profile.begin(), profile.end(), profile.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    if (profile == "auto")
        options.profile = LuaVmProfile::Auto;
    else if (profile == "ironbrew" || profile == "ironbrew2" || profile == "ib2")
        options.profile = LuaVmProfile::IronBrew2;
    else if (profile == "luraph" || profile == "lph")
        options.profile = LuaVmProfile::Luraph;
    else if (profile == "prometheus")
        options.profile = LuaVmProfile::Prometheus;
    else
    {
        error = std::string(option) +
            " profile must be auto, ironbrew2, luraph, or prometheus";
        return false;
    }
    options.enabled = true;
    return true;
}

bool hasScriptExtension(const std::string& path)
{
    std::string extension = std::filesystem::path(path).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return extension == ".lua" || extension == ".luau";
}
} // namespace

CommandLineParseResult parseCommandLine(int argc, char** argv)
{
    CommandLineParseResult result;
    result.ok = true;

    bool parsingScriptArguments = false;

    for (int i = 1; i < argc; ++i)
    {
        const std::string_view argument = argv[i];

        if (parsingScriptArguments)
        {
            result.options.scriptArguments.emplace_back(argument);
            continue;
        }

        if (argument == "--")
        {
            parsingScriptArguments = true;
        }
        else if (argument == "-h" || argument == "--help")
        {
            result.options.showHelp = true;
        }
        else if (argument == "--version")
        {
            result.options.showVersion = true;
        }
        else if (argument == "-i" || argument == "--interactive")
        {
            result.options.interactive = true;
        }
        else if (argument == "--disassemble")
        {
            result.options.disassemble = true;
        }
        else if (argument == "--symbolize" || argument.starts_with("--symbolize=") ||
                 argument == "--symbolize-pure" || argument.starts_with("--symbolize-pure="))
        {
            if (result.options.symbolization.enabled)
            {
                result.ok = false;
                result.error = "--symbolize may only be supplied once";
                return result;
            }

            const bool pureAlias = argument == "--symbolize-pure" ||
                argument.starts_with("--symbolize-pure=");
            const std::string_view option = pureAlias ? "--symbolize-pure" : "--symbolize";
            const std::string_view initial = argument == option
                ? std::string_view{}
                : argument.substr(option.size() + 1);
            std::string tuple;
            if (!collectBracketList(argc, argv, i, option, initial, tuple, result.error) ||
                !parseSymbolizeTuple(tuple, result.options.symbolization, option, result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--devirtualize" || argument.starts_with("--devirtualize="))
        {
            if (result.options.devirtualization.enabled)
            {
                result.ok = false;
                result.error = "--devirtualize may only be supplied once";
                return result;
            }

            constexpr std::string_view option = "--devirtualize";
            const std::string_view initial = argument == option
                ? std::string_view{}
                : argument.substr(option.size() + 1);
            std::string tuple;
            bool hasTuple = !initial.empty();
            if (!hasTuple && i + 1 < argc)
                hasTuple = std::string_view(argv[i + 1]).starts_with('[');
            if (hasTuple && !collectBracketList(
                    argc, argv, i, option, initial, tuple, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseDevirtualizationTuple(
                    hasTuple ? std::string_view(tuple) : std::string_view{},
                    result.options.devirtualization,
                    option,
                    result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--reassemble-pure")
        {
            result.options.reassemblePure = true;
        }
        else if (argument == "--backtrace")
        {
            result.options.symbolizeBacktrace = true;
        }
        else if (argument == "--roblox")
        {
            std::string path;
            if (!consumeValue(argc, argv, i, argument, path, result.error))
            {
                result.ok = false;
                return result;
            }
            if (path.empty())
            {
                result.ok = false;
                result.error = "--roblox requires the parent instance path for the emulated script";
                return result;
            }
            result.options.roblox = true;
            result.options.robloxScriptParent = std::move(path);
        }
        else if (argument.starts_with("--roblox="))
        {
            const std::string path(argument.substr(9));
            if (path.empty())
            {
                result.ok = false;
                result.error = "--roblox requires the parent instance path for the emulated script";
                return result;
            }
            result.options.roblox = true;
            result.options.robloxScriptParent = path;
        }
        else if (argument == "--executor")
        {
            result.options.executor = true;
            result.options.roblox = true;
        }
        else if (argument == "--online")
        {
            result.options.online = true;
        }
        else if (argument == "--unsafe")
        {
            result.options.unsafe = true;
        }
        else if (argument == "--debugger")
        {
            result.options.debugger = true;
            // The callback script is optional: --debugger on its own just turns
            // stepping on from the first instruction.
            if (i + 1 < argc)
            {
                const std::string_view next = argv[i + 1];
                if (!next.empty() && next.front() != '-')
                    result.options.debuggerScript = std::string(argv[++i]);
            }
        }
        else if (argument.starts_with("--debugger="))
        {
            result.options.debugger = true;
            result.options.debuggerScript = std::string(argument.substr(std::strlen("--debugger=")));
        }
        else if (argument.starts_with("--executor="))
        {
            result.ok = false;
            result.error = "--executor does not take a script parent; executor script.Parent is always nil";
            return result;
        }
        else if (argument == "--datamodel")
        {
            DatamodelMount mount;
            if (!consumeValue(argc, argv, i, argument, mount.filePath, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!consumeValue(argc, argv, i, argument, mount.parentPath, result.error))
            {
                result.ok = false;
                return result;
            }
            if (mount.filePath.empty() || mount.parentPath.empty())
            {
                result.ok = false;
                result.error = "--datamodel requires both a file path and a parent instance path";
                return result;
            }
            result.options.datamodelMounts.push_back(std::move(mount));
        }
        else if (argument == "--sandbox")
        {
            result.options.sandbox = true;
        }
        else if (argument == "--no-sandbox")
        {
            result.options.sandbox = false;
        }
        else if (argument == "--capture-dir")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.directory = value;
        }
        else if (argument == "--capture-chunks")
        {
            result.options.capture.chunks = true;
        }
        else if (argument == "--capture-strings")
        {
            result.options.capture.strings = true;
        }
        else if (argument == "--capture-heap")
        {
            result.options.capture.heap = true;
        }
        else if (argument == "--capture-values")
        {
            result.options.capture.dumpValues = true;
        }
        else if (argument == "--env-log")
        {
            result.options.capture.envLog = true;
            // The limit is optional: --env-log on its own logs everything.
            if (i + 1 < argc)
            {
                const std::string_view next = argv[i + 1];
                if (!next.empty() && next.find_first_not_of("0123456789") == std::string_view::npos)
                {
                    std::uint64_t limit = 0;
                    if (!parseUnsigned(argument, std::string(argv[++i]), limit, result.error))
                    {
                        result.ok = false;
                        return result;
                    }
                    result.options.capture.envLogMax = limit;
                }
            }
            // Optional trailing "globals <true|false>": also record every
            // global read that resolved to nil.
            if (i + 2 < argc && std::string_view(argv[i + 1]) == "globals")
            {
                const std::string_view flag = argv[i + 2];
                if (flag != "true" && flag != "false")
                {
                    result.ok = false;
                    result.error = "--env-log globals expects true or false";
                    return result;
                }
                result.options.capture.envLogGlobals = flag == "true";
                i += 2;
            }
            else if (i + 1 < argc)
            {
                const std::string_view flag = argv[i + 1];
                // "all" turns on every kind of environment logging at once.
                if (flag == "all")
                {
                    result.options.capture.envLogGlobals = true;
                    result.options.capture.envLogTables = true;
                    ++i;
                }
                else if (flag == "true" || flag == "false")
                {
                    result.options.capture.envLogGlobals = flag == "true";
                    ++i;
                }
            }
            // Third positional: log every read of a member of an environment
            // table. Accepts a bare boolean or "tables <bool>".
            if (i + 2 < argc && std::string_view(argv[i + 1]) == "tables")
            {
                const std::string_view flag = argv[i + 2];
                if (flag != "true" && flag != "false")
                {
                    result.ok = false;
                    result.error = "--env-log tables expects true or false";
                    return result;
                }
                result.options.capture.envLogTables = flag == "true";
                i += 2;
            }
            else if (i + 1 < argc)
            {
                const std::string_view flag = argv[i + 1];
                if (flag == "true" || flag == "false")
                {
                    result.options.capture.envLogTables = flag == "true";
                    ++i;
                }
            }
        }
        else if (argument.starts_with("--env-log="))
        {
            result.options.capture.envLog = true;
            std::uint64_t limit = 0;
            if (!parseUnsigned(argument, std::string(argument.substr(std::strlen("--env-log="))),
                               limit, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.envLogMax = limit;
        }
        else if (argument == "--capture-sample")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            std::uint64_t interval = 0;
            if (!parseUnsigned(argument, value, interval, result.error) || interval == 0)
            {
                result.ok = false;
                if (result.error.empty())
                    result.error = "--capture-sample requires a positive interrupt count";
                return result;
            }
            result.options.capture.sampleInterval = interval;
        }
        else if (argument == "--capture-sample-frames")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            std::uint64_t frames = 0;
            if (!parseUnsigned(argument, value, frames, result.error) || frames == 0)
            {
                result.ok = false;
                if (result.error.empty())
                    result.error = "--capture-sample-frames requires a positive frame count";
                return result;
            }
            result.options.capture.sampleFrames = static_cast<int>(frames);
        }
        else if (argument == "--capture-trace")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            std::uint64_t index = 0;
            if (!parseUnsigned(argument, value, index, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.traceUpvalue = static_cast<int>(index);
        }
        else if (argument == "--spoof-lines" || argument.starts_with("--spoof-lines="))
        {
            std::string value;
            if (argument.starts_with("--spoof-lines="))
            {
                value = std::string(argument.substr(14));
            }
            else
            {
                value = "1";
            }
            std::uint64_t line = 1;
            if (!parseUnsigned(argument, value, line, result.error) || line == 0)
            {
                result.ok = false;
                if (result.error.empty())
                    result.error = "--spoof-lines expects a positive line number";
                return result;
            }
            result.options.capture.spoofLine = static_cast<int>(line);
            // Spoofing lines while leaving newlines in the source is itself a
            // tell, so line spoofing implies source flattening.
            result.options.capture.spoofSource = true;
        }
        else if (argument == "--spoof-source")
        {
            result.options.capture.spoofSource = true;
        }
        else if (argument == "--log-globals")
        {
            result.options.capture.logGlobals = true;
        }
        else if (argument == "--capture-watch")
        {
            result.options.capture.watch = true;
        }
        else if (argument == "--capture-errors")
        {
            result.options.capture.errors = true;
        }
        else if (argument == "--capture-frames")
        {
            result.options.capture.frames = true;
        }
        else if (argument == "--capture-substitute")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.substitutionMap = value;
        }
        else if (argument == "--capture-prelude")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.preludePath = value;
        }
        else if (argument == "--capture-input")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.inputs.emplace_back(value);
        }
        else if (argument == "--capture-epilogue")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.epiloguePath = value;
        }
        else if (argument == "--capture-status")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.statusPath = value;
        }
        else if (argument == "--capture-profile")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseUnsigned(argument, value, result.options.capture.stackProfileMs,
                               result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--capture-string-limit")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseUnsigned(argument, value, result.options.capture.stringLimit,
                               result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--run-seconds")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            try
            {
                result.options.capture.runSeconds = std::stod(value);
            }
            catch (const std::exception&)
            {
                result.ok = false;
                result.error = "--run-seconds expects a number";
                return result;
            }
        }
        else if (argument == "--run-instructions")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseUnsigned(argument, value, result.options.capture.runInstructions,
                               result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--stop-on-chunk")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseUnsigned(argument, value, result.options.capture.stopOnChunk,
                               result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "-e" || argument == "--execute")
        {
            if (++i >= argc)
            {
                result.ok = false;
                result.error = "missing Luau source after " + std::string(argument);
                return result;
            }

            if (result.options.executeCode || result.options.scriptPath)
            {
                result.ok = false;
                result.error = "only one script file or -e expression may be supplied";
                return result;
            }

            result.options.executeCode = argv[i];
        }
        else if (argument == "--coverage" || argument.starts_with("--coverage="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--coverage", value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseBoundedLevel(value, 0, 2, result.options.compile.coverageLevel))
            {
                result.ok = false;
                result.error = "coverage level must be 0, 1, or 2";
                return result;
            }
        }
        else if (argument == "--type-info" || argument.starts_with("--type-info="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--type-info", value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseBoundedLevel(value, 0, 1, result.options.compile.typeInfoLevel))
            {
                result.ok = false;
                result.error = "type info level must be 0 or 1";
                return result;
            }
        }
        else if (argument == "--vector-precision" || argument.starts_with("--vector-precision="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--vector-precision", value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseBoundedLevel(value, 0, 1, result.options.compile.vectorPrecision))
            {
                result.ok = false;
                result.error = "vector precision must be 0 (float) or 1 (double)";
                return result;
            }
        }
        else if (argument == "--vector-lib" || argument.starts_with("--vector-lib="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--vector-lib", value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.compile.vectorLib = value;
        }
        else if (argument == "--vector-ctor" || argument.starts_with("--vector-ctor="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--vector-ctor", value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.compile.vectorCtor = value;
        }
        else if (argument == "--vector-type" || argument.starts_with("--vector-type="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--vector-type", value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.compile.vectorType = value;
        }
        else if (argument == "--mutable-globals" || argument.starts_with("--mutable-globals="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--mutable-globals", value, result.error))
            {
                result.ok = false;
                return result;
            }
            appendNames(value, result.options.compile.mutableGlobals);
        }
        else if (argument == "--userdata-types" || argument.starts_with("--userdata-types="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--userdata-types", value, result.error))
            {
                result.ok = false;
                return result;
            }
            appendNames(value, result.options.compile.userdataTypes);
        }
        else if (argument == "--disable-builtins" || argument.starts_with("--disable-builtins="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--disable-builtins", value, result.error))
            {
                result.ok = false;
                return result;
            }
            appendNames(value, result.options.compile.disabledBuiltins);
        }
        else if (argument.starts_with("-O"))
        {
            if (!parseLevel(argument, 'O', result.options.compile.optimizationLevel))
            {
                result.ok = false;
                result.error = "optimization level must be -O0, -O1, or -O2";
                return result;
            }
            result.options.compile.optimizationLevelExplicit = true;
        }
        else if (argument.starts_with("-g"))
        {
            if (!parseLevel(argument, 'g', result.options.compile.debugLevel))
            {
                result.ok = false;
                result.error = "debug level must be -g0, -g1, or -g2";
                return result;
            }
            result.options.compile.debugLevelExplicit = true;
        }
        else if (!argument.empty() && argument.front() == '-')
        {
            result.ok = false;
            result.error = "unknown option: " + std::string(argument);
            return result;
        }
        else
        {
            if (result.options.executeCode || result.options.scriptPath)
            {
                result.ok = false;
                result.error = "only one script file or -e expression may be supplied; use -- before script arguments";
                return result;
            }

            result.options.scriptPath = std::string(argument);
        }
    }

    if (result.options.showHelp || result.options.showVersion)
        return result;

    const int symbolizerModeCount =
        (result.options.symbolization.enabled ? 1 : 0) +
        (result.options.devirtualization.enabled ? 1 : 0) +
        (result.options.reassemblePure ? 1 : 0);
    const bool symbolizerMode = symbolizerModeCount != 0;
    if (symbolizerModeCount > 1)
    {
        result.ok = false;
        result.error = "--symbolize, --devirtualize, and --reassemble-pure are alternate modes and cannot be combined";
        return result;
    }

    if (result.options.disassemble && symbolizerMode)
    {
        result.ok = false;
        result.error = "disassembly and symbolization modes cannot be combined";
        return result;
    }

    if (result.options.symbolizeBacktrace &&
        !result.options.reassemblePure)
    {
        result.ok = false;
        result.error = "--backtrace requires --reassemble-pure";
        return result;
    }

    if (!result.options.roblox && !result.options.datamodelMounts.empty())
    {
        result.ok = false;
        result.error = "--datamodel requires --roblox <script-parent> or --executor";
        return result;
    }

    if (result.options.roblox && !result.options.executor && result.options.robloxScriptParent.empty())
    {
        result.ok = false;
        result.error = "the Roblox environment requires a script parent path";
        return result;
    }

    if (result.options.disassemble || symbolizerMode)
    {
        const char* mode = result.options.disassemble
            ? "--disassemble"
            : (result.options.reassemblePure
                ? "--reassemble-pure"
                : (result.options.devirtualization.enabled ? "--devirtualize" : "--symbolize"));

        if (result.options.executeCode)
        {
            result.ok = false;
            result.error = std::string(mode) + " requires a script file and cannot be used with -e";
            return result;
        }

        if (!result.options.scriptPath)
        {
            result.ok = false;
            result.error = std::string(mode) + " requires a .lua or .luau script file";
            return result;
        }

        if (!hasScriptExtension(*result.options.scriptPath))
        {
            result.ok = false;
            result.error = std::string(mode) + " requires a .lua or .luau script file";
            return result;
        }

        if (result.options.interactive)
        {
            result.ok = false;
            result.error = std::string(mode) + " cannot be combined with --interactive";
            return result;
        }
    }

    if (result.options.disassemble && !result.options.scriptArguments.empty())
    {
        result.ok = false;
        result.error = "--disassemble does not execute the script and does not accept script arguments";
        return result;
    }

    // O0/-g2 keeps branches, constants and local lifetimes that O1 and O2 may
    // legally erase, and keeps the names needed to recover locals. The executor
    // environment is joined to that list because the introspection it exposes
    // reads exactly what optimisation removes: at the default level
    // `debug.getstack(1, 1)` could not see a local the compiler had folded away,
    // so a script asking what is on its own stack got the wrong answer.
    if (result.options.symbolization.enabled || result.options.devirtualization.enabled
        || result.options.executor)
    {
        if (!result.options.compile.optimizationLevelExplicit)
            result.options.compile.optimizationLevel = 0;
        if (!result.options.compile.debugLevelExplicit)
            result.options.compile.debugLevel = 2;
    }

    return result;
}

void printUsage(const char* executableName)
{
    std::cout
        << "Usage:\n"
        << "  " << executableName << " [options] [script.lua|script.luau] [-- args...]\n"
        << "  " << executableName << " --disassemble <script.lua|script.luau>\n"
        << "  " << executableName << " --symbolize [d,f,o,depth] <script.lua|script.luau> [-- args...]\n"
        << "  " << executableName << " --devirtualize [auto|ironbrew2|luraph|prometheus] <script.lua|script.luau> [-- args...]\n"
        << "  " << executableName << " --reassemble-pure [--backtrace] <script.lua|script.luau> [-- args...]\n"
        << "  " << executableName << " --roblox <script-parent> [--datamodel file.rbxm parent]... <script.luau>\n"
        << "  " << executableName << " --executor [--datamodel file.rbxm parent]... <script.luau>\n"
        << "  " << executableName << " [options] -e \"source\"\n\n"
        << "Options:\n"
        << "  -e, --execute <source>       Execute Luau source text.\n"
        << "  -i, --interactive            Enter the REPL after executing source.\n"
        << "  --disassemble                Write bytecode-only Luau disassembly to disassembly.txt.\n"
        << "  --symbolize [..]             Stream every instruction and reconstruct structured output at the end.\n"
        << "  --devirtualize [profile]     Recover virtual instructions and vregs from a VM execution trace.\n"
        << "  --reassemble-pure            Write annotation-free dynamic Luau assembly to reassembly.luauasm.\n"
        << "  --backtrace                  Also export instruction snapshots to control-flow.txt.\n"
        << "  --roblox <parent-path>       Enable the offline Roblox-style DataModel and create script under parent.\n"
        << "  --datamodel <file> <parent>  Mount an .rbxm/.rbxmx model under parent; repeatable.\n"
        << "  --capture-dir <dir>          Directory for capture artefacts (default: the working directory).\n"
        << "  --capture-chunks             Write every compiled chunk to chunk-NNN.lua and index them in chunks.json.\n"
        << "  --capture-strings            Write every string the interpreter interns to strings.txt.\n"
        << "  --capture-heap               Write every live table to heap.jsonl when the run ends.\n"
        << "  --capture-frames             On a stop, serialise every live frame (registers, upvalues) to frames-N.json.\n"
        << "  --capture-errors             Record errors raised inside protected calls to errors.txt, before they are swallowed.\n"
        << "  --capture-watch              With --capture-profile, histogram the numeric upvalues and registers of the innermost frame.\n"
        << "  --spoof-lines[=N]            Report line N (default 1) for every instruction: debug.info, linedefined, traceback and error prefixes.\n"
        << "  --spoof-source               Flatten newlines/tabs in each chunk's source so short_src and getinfo.source hide formatting (implied by --spoof-lines).\n"
        << "  --log-globals                Log every global the guest reads that resolves to nil, to globals.txt (via a transparent C __index).\n"
        << "  --env-log [max] [g] [t]      Trace every C-function call and protected-call error to log.txt (omitted/0 = unlimited).\n"
        << "                               Arg 2: true|false logs globals that resolved to nil, or \"all\" for every kind.\n"
        << "                               Arg 3: true|false logs every read of an environment table member (xdebug excluded).\n"
        << "                               The debugger environment is excluded from all env logging.\n"
        << "  --capture-sample <n>         Every n interrupts, append pc/depth/registers/locals to samples.jsonl.\n"
        << "  --capture-sample-frames <n>  Frames recorded per sample, innermost first (default 1).\n"
        << "  --capture-trace <n>          Ring-buffer the innermost Lua closure's nth upvalue at every interrupt, to trace.txt.\n"
        << "  --capture-values             Expose __cap_dump/__cap_note/__cap_strings to the script; records go to dump.jsonl.\n"
        << "  --capture-substitute <map>   JSON of sha256 -> replacement file; a matching chunk compiles from the replacement.\n"
        << "  --capture-prelude <file>     Run this Luau file in the script environment before the script.\n"
        << "  --capture-epilogue <file>    Run this Luau file on the same thread after the script stops, however it stopped.\n"
        << "  --capture-input <file>       Read a file from disk into the global __cap_input list; repeatable.\n"
        << "  --capture-status <file>      Write a machine-readable outcome (ran_ok, error, counts) as JSON.\n"
        << "  --capture-profile <ms>       Sample the Lua call stack this often and write profile.txt.\n"
        << "  --capture-string-limit <n>   Stop the string sweep after n distinct strings (default 4000000).\n"
        << "  --run-seconds <n>            Stop the run after n seconds with __deadline__.\n"
        << "  --run-instructions <n>       Stop the run after n interrupts with __budget__.\n"
        << "  --stop-on-chunk <bytes>      Stop as soon as a chunk this large is compiled, with __chunk_captured__.\n"
        << "  --executor                   Enable the offline executor sandbox; script is named 'script' with Parent=nil.\n"
        << "  -O0, -O1, -O2               Compiler optimization level (default: 1; symbolize: 0).\n"
        << "  -g0, -g1, -g2               Compiler debug-info level (default: 1; symbolize: 2).\n"
        << "  --coverage <0|1|2>          Code coverage instrumentation (default: 0; 1 statement, 2 statement+expression).\n"
        << "  --type-info <0|1>           Emit bytecode type information (default: 1).\n"
        << "  --vector-lib <name>         Extra vector library the compiler may constant-fold, e.g. Vector3.\n"
        << "  --vector-ctor <name>        Constructor within --vector-lib, e.g. new. Folds calls into native vectors.\n"
        << "  --vector-type <name>        Type name treated as a vector in type tables, e.g. Vector3.\n"
        << "  --vector-precision <0|1>    Vector component width: 0 float (default), 1 double.\n"
        << "  --mutable-globals <a,b,..>  Globals that may be reassigned; disables the import optimization for them. Repeatable.\n"
        << "  --userdata-types <a,b,..>   Userdata type names recorded in the type information. Repeatable.\n"
        << "  --disable-builtins <a,b,..> Library functions kept as real calls instead of fastcalls (\"name\" or \"lib.name\"). Repeatable.\n"
        << "  --online                     Allow real network requests (HttpService, game:HttpGet, request).\n"
        << "  --unsafe                     Enable executor debug routines that can corrupt the VM (debug.setproto).\n"
        << "  --debugger [file]            Single-step from the first instruction; [file] is the stop callback script.\n"
        << "  --sandbox                    Enable the Luau sandbox.\n"
        << "  --no-sandbox                 Disable sandbox setup for trusted scripts only.\n"
        << "  --version                    Print application and Luau source versions.\n"
        << "  -h, --help                   Show this help.\n\n"
        << "--symbolize positional tuple (trailing values may be omitted; defaults are false,false,false,0):\n"
        << "  1 d  disassemble the final execution stream             true|false\n"
        << "  2 f  decompile the final structured program             true|false\n"
        << "  3 o  run LLVM O2 at the end before publication          true|false (requires field 2)\n"
        << "  4 depth  autonomous reconstruction branching depth      0|positive integer (requires field 2)\n\n"
        << "--devirtualize profile (optional; default auto):\n"
        << "  auto        detect a supported interpreter from runtime table/register behavior\n"
        << "  ironbrew2   require an IronBrew-style instruction stream and table-backed vregs\n"
        << "  luraph      recover cross-frame table-vreg effects from call-threaded handlers\n"
        << "  prometheus  recover a scalar-register flattened dispatcher\n\n"
        << "Example:\n"
        << "  " << executableName
        << " --symbolize [true,true,true,1] sample.luau\n"
        << "  " << executableName
        << " --devirtualize [auto] obfuscated.luau\n\n"
        << "The Roblox and executor modes are local emulations. They do not attach to or modify a Roblox client.\n"
        << "In --symbolize and --devirtualize modes, Escape cancels execution and immediately finalizes requested artifacts.\n";
}

void printVersion()
{
    std::cout << "Custom Luau CLI " << CUSTOM_LUAU_APP_VERSION
              << " (Luau source " << CUSTOM_LUAU_SOURCE_VERSION << ")\n";
}
