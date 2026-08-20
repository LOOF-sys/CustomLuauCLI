#include "CommandLine.hpp"
#include "HttpClient.hpp"
#include "LuauDisassembler.hpp"
#include "LuauRuntime.hpp"
#include "lua.h"

#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace
{
std::optional<std::uint64_t> unsignedEnvironmentVariable(const char* name)
{
#ifdef _WIN32
    char* environmentValue = nullptr;
    std::size_t environmentLength = 0;
    if (_dupenv_s(&environmentValue, &environmentLength, name) != 0 || !environmentValue)
        return std::nullopt;
    const std::string text(environmentValue);
    std::free(environmentValue);
#else
    const char* environmentValue = std::getenv(name);
    if (!environmentValue)
        return std::nullopt;
    const std::string text(environmentValue);
#endif
    if (text.empty())
        return std::nullopt;

    std::uint64_t parsed = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::invalid_argument(std::string{name} + " must be an unsigned byte count");
    return parsed;
}

std::optional<std::string> readTextFile(const std::filesystem::path& path, std::string& error)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        error = "unable to open script: " + path.string();
        return std::nullopt;
    }

    std::ostringstream contents;
    contents << stream.rdbuf();

    if (!stream.good() && !stream.eof())
    {
        error = "failed while reading script: " + path.string();
        return std::nullopt;
    }

    return contents.str();
}

bool writeTextFile(const std::filesystem::path& path, std::string_view text, std::string& error)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream)
    {
        error = "unable to create output file: " + path.string();
        return false;
    }

    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!stream)
    {
        error = "failed while writing output file: " + path.string();
        return false;
    }

    return true;
}

bool isIncompleteSyntax(const std::string& error)
{
    constexpr std::string_view suffix = "<eof>";
    return error.size() >= suffix.size() && error.compare(error.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool fileExists(const std::filesystem::path& path)
{
    std::error_code error;
    return std::filesystem::is_regular_file(path, error);
}

void runRepl(LuauRuntime& runtime)
{
    runtime.prepareRepl();

    std::cout << "Custom Luau CLI " << CUSTOM_LUAU_APP_VERSION
              << " (Luau " << CUSTOM_LUAU_SOURCE_VERSION << ")\n"
              << "Type .help for commands.\n";

    std::string buffer;
    std::string line;

    for (;;)
    {
        std::cout << (buffer.empty() ? "luau> " : " ...> ") << std::flush;
        if (!std::getline(std::cin, line))
        {
            std::cout << '\n';
            break;
        }

        if (buffer.empty() && (line == ".exit" || line == ".quit"))
            break;

        if (buffer.empty() && line == ".help")
        {
            std::cout
                << ".help            Show REPL commands.\n"
                << ".exit, .quit     Leave the REPL.\n"
                << "Expressions are printed automatically; statements execute normally.\n";
            continue;
        }

        if (buffer.empty() && !line.empty())
        {
            ExecutionResult expression = runtime.runReplChunk("return " + line);
            if (expression.ok)
                continue;

            // Fall back to statement parsing only for syntax errors. A runtime
            // failure has already executed the expression and must not run twice.
            if (expression.status != LUA_ERRSYNTAX)
            {
                std::cerr << expression.error << '\n';
                continue;
            }
        }

        if (!buffer.empty())
            buffer += '\n';
        buffer += line;

        ExecutionResult statement = runtime.runReplChunk(buffer);
        if (!statement.ok && isIncompleteSyntax(statement.error))
            continue;

        if (!statement.ok)
            std::cerr << statement.error << '\n';

        buffer.clear();
    }
}

void printPrimarySymbolizerArtifact(const CommandLineOptions& options, bool partial, std::ostream& stream)
{
    if (!options.reassemblePure)
        return;

    std::filesystem::path path;
    std::string_view completeMessage;
    std::string_view partialMessage;

    path = "reassembly.luauasm";
    completeMessage = "Wrote annotation-free Luau reassembly to ";
    partialMessage = "Partial annotation-free Luau reassembly: ";

    if (fileExists(path))
        stream << (partial ? partialMessage : completeMessage)
               << std::filesystem::absolute(path).string() << '\n';
}

void printDecompilerArtifact(const CommandLineOptions& options, const LuauRuntime& runtime, bool partial)
{
    const bool requested = options.symbolization.enabled &&
        options.symbolization.finalFullAssemblyDecompile;
    if (!requested)
        return;

    const std::filesystem::path assemblyPath = "autonomous-reconstruction.luauasm";
    const std::filesystem::path decompiledPath = "decompiled.lua";
    const int dependencyDepth = options.symbolization.autonomousReconstructionDepth;

    if (dependencyDepth > 0 && fileExists(assemblyPath))
    {
        const char* message = partial ? "Partial autonomous dependency slice: "
                                      : "Wrote autonomous dependency slice to ";
        std::cout << message
                  << std::filesystem::absolute(assemblyPath).string()
                  << '\n';
    }

    if (runtime.decompiledArtifactAvailable() && fileExists(decompiledPath))
    {
        const char* message = dependencyDepth > 0
            ? (partial ? "Partial autonomous reconstruction: "
                       : "Wrote autonomous reconstruction to ")
            : (partial ? "Partial structured decompilation: "
                       : "Wrote structured decompilation to ");
        std::cout << message
                  << std::filesystem::absolute(decompiledPath).string() << '\n';
    }

    if (!runtime.decompileError().empty())
        std::cerr << "error: live decompiler: " << runtime.decompileError() << '\n';

    for (const std::string& diagnostic : runtime.decompilerDiagnostics())
        std::cerr << "decompiler: " << diagnostic << '\n';
}

void printPureSymbolizerArtifacts(
    const CommandLineOptions& options,
    const LuauRuntime& runtime,
    bool partial,
    std::ostream& stream
)
{
    if (!options.symbolization.enabled)
        return;

    const std::filesystem::path tracePath = "symbolization-pure.bin";
    if (runtime.pureTraceArtifactAvailable() && fileExists(tracePath))
    {
        stream << (partial ? "Partial packed pure execution trace: " : "Wrote packed pure execution trace to ")
               << std::filesystem::absolute(tracePath).string()
               << " (" << runtime.pureInstructionCount() << " instruction"
               << (runtime.pureInstructionCount() == 1 ? "" : "s") << ")\n";
    }

    if (options.symbolization.enabled && options.symbolization.disassemble &&
        runtime.pureDisassemblyArtifactAvailable() &&
        fileExists("symbolization-pure.luauasm"))
    {
        stream << (partial ? "Partial pure execution disassembly: " : "Wrote pure execution disassembly to ")
               << std::filesystem::absolute("symbolization-pure.luauasm").string() << '\n';
    }

    if (!runtime.pureArtifactError().empty())
        std::cerr << "warning: pure symbolizer: " << runtime.pureArtifactError() << '\n';
}

void printDevirtualizationArtifacts(const CommandLineOptions& options,
    const LuauRuntime& runtime, bool partial, std::ostream& stream)
{
    if (!options.devirtualization.enabled)
        return;
    if (runtime.devirtualizationArtifactAvailable())
    {
        stream << (partial ? "Partial VM devirtualization: " : "Wrote VM devirtualization to ")
               << std::filesystem::absolute("devirtualized.lua").string() << '\n'
               << "Wrote VM semantic IR to "
               << std::filesystem::absolute("devirtualization.ir").string() << '\n'
               << "Wrote VM detection report to "
               << std::filesystem::absolute("devirtualization-report.txt").string() << '\n';
    }
    if (!runtime.devirtualizationError().empty())
        std::cerr << "error: VM devirtualizer: " << runtime.devirtualizationError() << '\n';
    for (const std::string& diagnostic : runtime.devirtualizationDiagnostics())
        std::cerr << "devirtualizer: " << diagnostic << '\n';
}

void printBacktraceArtifact(const CommandLineOptions& options, bool partial, std::ostream& stream)
{
    if (!options.symbolizeBacktrace || !fileExists("control-flow.txt"))
        return;

    stream << (partial ? "Partial control-flow backtrace: " : "Wrote Luau control-flow backtrace to ")
           << std::filesystem::absolute("control-flow.txt").string() << '\n';
}

void runRendererIfAvailable(LuauRuntime& runtime)
{
    if (!runtime.hasRobloxEnvironment())
        return;

    std::string rendererError;
    if (!runtime.initializeRobloxRenderer(rendererError))
    {
        std::cerr << "warning: Roblox renderer unavailable: " << rendererError << '\n';
        return;
    }

    runtime.runRobloxRenderer();
}
} // namespace

int main(int argc, char** argv)
{
    const CommandLineParseResult parsed = parseCommandLine(argc, argv);
    if (!parsed.ok)
    {
        std::cerr << "error: " << parsed.error << "\n\n";
        printUsage(argv[0]);
        return 2;
    }

    const CommandLineOptions& options = parsed.options;
    const bool reconstructionMode =
        options.symbolization.enabled || options.devirtualization.enabled;
    const bool symbolizerMode = reconstructionMode || options.reassemblePure;

    if (options.showHelp)
    {
        printUsage(argv[0]);
        return 0;
    }

    if (options.showVersion)
    {
        printVersion();
        return 0;
    }

    try
    {
        if (options.disassemble)
        {
            std::string readError;
            const std::filesystem::path scriptPath = *options.scriptPath;
            const std::optional<std::string> source = readTextFile(scriptPath, readError);
            if (!source)
            {
                std::cerr << "error: " << readError << '\n';
                return 1;
            }

            DisassemblyConfig disassemblyConfig;
            disassemblyConfig.optimizationLevel = options.optimizationLevel;
            disassemblyConfig.debugLevel = options.debugLevel;
            disassemblyConfig.includeSourceAnnotations = false;

            const DisassemblyResult disassembly = disassembleLuau(*source, disassemblyConfig);
            if (!disassembly.ok)
            {
                std::cerr << "error: " << disassembly.error << '\n';
                return 1;
            }

            const std::filesystem::path outputPath = "disassembly.txt";
            std::string writeError;
            if (!writeTextFile(outputPath, disassembly.text, writeError))
            {
                std::cerr << "error: " << writeError << '\n';
                return 1;
            }

            std::cout << "Wrote Luau disassembly to "
                      << std::filesystem::absolute(outputPath).string() << '\n';
            return 0;
        }

        RuntimeConfig runtimeConfig;
        runtimeConfig.sandbox = options.sandbox;
        runtimeConfig.optimizationLevel = options.optimizationLevel;
        runtimeConfig.debugLevel = options.debugLevel;
        runtimeConfig.maxInterrupts = 0;
        runtimeConfig.cancelOnEscape = reconstructionMode;
        runtimeConfig.symbolize = options.reassemblePure || options.devirtualization.enabled;
        runtimeConfig.symbolizePure = options.symbolization.enabled;
        runtimeConfig.autonomousBranchDepth =
            options.symbolization.autonomousReconstructionDepth;
        runtimeConfig.decompileAsScriptRuns = options.symbolization.enabled &&
            options.symbolization.finalFullAssemblyDecompile;
        runtimeConfig.segmentedDecompilation = false;
        runtimeConfig.autoOptimize = options.symbolization.enabled &&
            options.symbolization.llvmEndOptimization;
        runtimeConfig.devirtualize = options.devirtualization.enabled;
        runtimeConfig.devirtualizationProfile = options.devirtualization.profile;
        runtimeConfig.decompileOutputPath = "decompiled.lua";
        runtimeConfig.autonomousAssemblyOutputPath = "autonomous-reconstruction.luauasm";

        runtimeConfig.pureSymbolizer.writeDisassembly = options.symbolization.enabled &&
            options.symbolization.disassemble;
        runtimeConfig.pureSymbolizer.decompileFinalAssembly =
            runtimeConfig.decompileAsScriptRuns;
        runtimeConfig.pureSymbolizer.llvmEndOptimization = runtimeConfig.autoOptimize;
        runtimeConfig.pureSymbolizer.traceOutputPath = "symbolization-pure.bin";
        runtimeConfig.pureSymbolizer.disassemblyOutputPath =
            "symbolization-pure.luauasm";

        runtimeConfig.symbolizer.outputPath = "symbolization.txt";
        runtimeConfig.symbolizer.logAllInstructions = false;
        runtimeConfig.symbolizer.requirePureTransfers = true;
        runtimeConfig.symbolizer.writeBacktrace = options.symbolizeBacktrace;
        runtimeConfig.symbolizer.pairSymbolize = false;
        runtimeConfig.symbolizer.includeFullContext = false;
        runtimeConfig.symbolizer.trackRegisterHistory =
            runtimeConfig.autonomousBranchDepth > 0 || options.devirtualization.enabled;
        runtimeConfig.symbolizer.autonomousBranchDepth = options.devirtualization.enabled
            ? 1
            : runtimeConfig.autonomousBranchDepth;
        runtimeConfig.symbolizer.autonomousAnalysisOnly = options.devirtualization.enabled;
        runtimeConfig.symbolizer.virtualMachineAnalysisOnly = options.devirtualization.enabled;
        runtimeConfig.symbolizer.writeTextTrace = false;
        runtimeConfig.symbolizer.writeReassembly = false;
        runtimeConfig.symbolizer.captureReassembly = false;
        runtimeConfig.symbolizer.captureFullDecompilation = false;
        runtimeConfig.symbolizer.captureFullDecompileValues = false;
        runtimeConfig.symbolizer.captureSegmentedDecompilation = false;
        runtimeConfig.symbolizer.includeDecompilerComments = false;
        runtimeConfig.symbolizer.writePureReassembly = options.reassemblePure;
        runtimeConfig.symbolizer.maxEvents = 0;
        runtimeConfig.symbolizer.invalidateLocalsAfter = 0;
        runtimeConfig.symbolizer.tableVregTime = 0;
        runtimeConfig.symbolizer.vregLearning = false;
        runtimeConfig.symbolizer.vregOutputReinforcement = 0;
        runtimeConfig.symbolizer.transferLimit = 0;
        runtimeConfig.symbolizer.vregTime = 0;
        runtimeConfig.symbolizer.symbolizeVariableCreation = 0;
        runtimeConfig.symbolizer.mathSymbolization = false;
        if (const auto floor = unsignedEnvironmentVariable(
                "CUSTOM_LUAU_AUTONOMOUS_SPILL_FLOOR_BYTES"))
        {
            runtimeConfig.symbolizer.autonomousSpillFreeMemoryFloor = *floor;
        }

        if (reconstructionMode)
        {
            std::error_code ignored;
            if (options.devirtualization.enabled)
            {
                for (const char* artifact : {
                         "devirtualized.lua",
                         "devirtualized.luauc",
                         "devirtualization.ir",
                         "devirtualization-report.txt",
                     })
                {
                    std::filesystem::remove(artifact, ignored);
                    ignored.clear();
                }
            }
            else
            {
                std::filesystem::remove("symbolization-pure.luauasm", ignored);
                if (!runtimeConfig.decompileAsScriptRuns)
                {
                    ignored.clear();
                    std::filesystem::remove("decompiled.lua", ignored);
                }
                ignored.clear();
                std::filesystem::remove("autonomous-reconstruction.luauasm", ignored);
            }
        }

        runtimeConfig.capture = options.capture;
        runtimeConfig.roblox.enabled = options.roblox;
        runtimeConfig.roblox.executor = options.executor;
        runtimeConfig.roblox.unsafe = options.unsafe;
        runtimeConfig.roblox.debugger = options.debugger;
        runtimeConfig.roblox.debuggerScript = options.debuggerScript;
        // Executor mode is a headless compatibility sandbox for analysis; it
        // must not open the interactive Roblox renderer after a script ends.
        runtimeConfig.roblox.renderer = options.roblox && !options.executor;
        runtimeConfig.roblox.scriptParent = options.robloxScriptParent;
        for (const DatamodelMount& mount : options.datamodelMounts)
        {
            runtimeConfig.roblox.mounts.push_back({
                std::filesystem::path(mount.filePath),
                mount.parentPath,
            });
        }

        if (symbolizerMode && !options.sandbox)
            std::cerr << "warning: symbolization/reassembly is executing with sandboxing disabled; only use trusted input\n";
        if (options.executor)
            std::cerr << "note: --executor is an offline compatibility environment; it does not attach to or inject into Roblox\n";

        // Network access stays off unless --online is given, so an untrusted or
        // obfuscated script cannot fetch a remote payload just by being run.
        http::setOnlineEnabled(options.online);
        if (options.online)
            std::cerr << "warning: --online allows real network requests, sent as \"" << http::kDefaultUserAgent << "\"\n";

        LuauRuntime runtime(std::move(runtimeConfig));
        for (const std::string& warning : runtime.robloxWarnings())
            std::cerr << "warning: DataModel loader: " << warning << '\n';

        bool executedSource = false;
        bool executionFailed = false;
        bool executionCancelled = false;

        if (options.executeCode)
        {
            const ExecutionResult result = runtime.runScript(
                *options.executeCode,
                "=command-line",
                options.scriptArguments,
                true
            );
            executedSource = true;
            executionFailed = !result.ok;
            executionCancelled = result.cancelled;
            if (!result.ok)
                std::cerr << result.error << '\n';
        }
        else if (options.scriptPath)
        {
            std::string readError;
            const std::filesystem::path scriptPath = *options.scriptPath;
            const std::optional<std::string> source = readTextFile(scriptPath, readError);
            if (!source)
            {
                std::cerr << "error: " << readError << '\n';
                return 1;
            }

            const std::string chunkName = "@" + std::filesystem::absolute(scriptPath).generic_string();
            const ExecutionResult result = runtime.runScript(
                *source,
                chunkName,
                options.scriptArguments,
                false
            );
            executedSource = true;
            executionFailed = !result.ok;
            executionCancelled = result.cancelled;
            if (!result.ok)
                std::cerr << result.error << '\n';
        }

        if (symbolizerMode && executedSource)
        {
            printPrimarySymbolizerArtifact(options, executionFailed, executionFailed ? std::cerr : std::cout);
            printPureSymbolizerArtifacts(options, runtime, executionFailed, executionFailed ? std::cerr : std::cout);
            printBacktraceArtifact(options, executionFailed, executionFailed ? std::cerr : std::cout);
            printDecompilerArtifact(options, runtime, executionFailed);
            printDevirtualizationArtifacts(
                options, runtime, executionFailed,
                executionFailed ? std::cerr : std::cout);
        }

        const bool decompilationRequested = executedSource &&
            options.symbolization.enabled &&
            options.symbolization.finalFullAssemblyDecompile;
        const bool decompilationFailed = decompilationRequested &&
            (!runtime.decompiledArtifactAvailable() ||
                !runtime.decompileError().empty());
        if (decompilationFailed && runtime.decompileError().empty())
            std::cerr << "error: requested decompilation artifact was not published\n";

        const bool devirtualizationFailed = executedSource &&
            options.devirtualization.enabled &&
            (!runtime.devirtualizationArtifactAvailable() ||
                !runtime.devirtualizationError().empty());
        if (devirtualizationFailed && runtime.devirtualizationError().empty())
            std::cerr << "error: requested VM devirtualization artifact was not published\n";

        if (executionFailed || decompilationFailed || devirtualizationFailed)
            return executionCancelled ? 130 : 1;

        if (executedSource && runtime.hasRobloxEnvironment() &&
            !reconstructionMode)
            runRendererIfAvailable(runtime);

        if (options.interactive || !executedSource)
            runRepl(runtime);

        // In a Roblox-only REPL, render what the user created after leaving the REPL.
        if (!executedSource && runtime.hasRobloxEnvironment())
            runRendererIfAvailable(runtime);

        return 0;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "fatal: " << exception.what() << '\n';
        return 1;
    }
}
