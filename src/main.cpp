#include "CommandLine.hpp"
#include "CompileOptionsView.hpp"
#include "Decompiler.hpp"
#include "HttpClient.hpp"
#include "LuauRuntime.hpp"
#include "BufferStore.hpp"
#include "RobloxDebugger.hpp"
#include "lua.h"

#include <pmmintrin.h>
#include <xmmintrin.h>

#include <algorithm>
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

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <DbgHelp.h>
#endif

namespace
{
#ifdef _WIN32
// *** CUSTOM_LUAU_CRASHDUMP=<file>: A MINIDUMP OF A CRASH. *** A crash that
// happens only at full speed (a debugger attached slows the run past the point
// where it comes) is read afterwards from the dump, with the PDB.
wchar_t gCrashDumpPath[MAX_PATH] = {};

LONG WINAPI writeCrashDump(EXCEPTION_POINTERS* exception)
{
    const HANDLE file = CreateFileW(gCrashDumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE)
    {
        MINIDUMP_EXCEPTION_INFORMATION info{};
        info.ThreadId = GetCurrentThreadId();
        info.ExceptionPointers = exception;
        info.ClientPointers = FALSE;
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
            static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithDataSegs | MiniDumpWithThreadInfo),
            &info, nullptr, nullptr);
        CloseHandle(file);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void installCrashDump()
{
    const DWORD length = GetEnvironmentVariableW(L"CUSTOM_LUAU_CRASHDUMP", gCrashDumpPath, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return;
    SetUnhandledExceptionFilter(&writeCrashDump);
}
#else
void installCrashDump() {}
#endif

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

} // namespace

// Roblox runs its float maths with FLUSH-TO-ZERO and DENORMALS-ARE-ZERO set,
// as game engines built with fast-math do. The visible consequence, measured
// against a client: writing 1e-45 into a buffer float32 stores ZERO there,
// while a host that keeps denormals stores 1.4012984643e-45 -- the smallest
// float32 subnormal. That is a one-line tell for anything that round-trips a
// tiny float, and the buffer library is upstream Luau, so the fix belongs in
// the FP environment rather than in a patched dependency.
//
// Set once, before any script runs. FTZ ONLY: a result that would be subnormal
// becomes zero, but a subnormal OPERAND is still read as itself. Measured in a
// Studio server Script (probe LPHM_2153_1, 2026-10-17): 2.2250738585072014e-308/4
// and 1e-300*1e-10 give zero, yet buffer.readf32 of the bit pattern 1 is
// 1.401298464324817e-45 and > 0, `5e-324 > 0` is true and math.sqrt of the
// smallest double subnormal is 2.2227587494850775e-162. DAZ was set here too
// on the assumption that both bits go together; it made every subnormal operand
// read as zero (buffer.readf32, string.unpack "f", comparisons, math.sqrt).
void matchRobloxFloatingPointMode()
{
#if defined(_MM_SET_FLUSH_ZERO_MODE)
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
#endif
#if defined(_MM_SET_DENORMALS_ZERO_MODE)
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_OFF);
#endif
}

// --decompile: source is compiled with the given flags first; anything whose
// first byte is not printable text is taken to be bytecode already.
int runDecompile(const CommandLineOptions& options)
{
    std::string readError;
    const std::optional<std::string> input = readTextFile(*options.decompilePath, readError);
    if (!input)
    {
        std::cerr << "error: " << readError << '\n';
        return 1;
    }
    std::string bytecode;
    const unsigned char first = input->empty() ? 0 : static_cast<unsigned char>((*input)[0]);
    if (!input->empty() && first <= 12 && first != '\t' && first != '\n' && first != '\r')
        bytecode = *input;
    else
    {
        CompileOptionsView compileOptions(options.compile);
        bytecode = Luau::compile(*input, compileOptions.options());
        if (!bytecode.empty() && bytecode[0] == 0)
        {
            std::cerr << "error: " << std::string_view(bytecode).substr(1) << '\n';
            return 1;
        }
    }
    if (options.decompileBytecodeOut)
    {
        std::string writeError;
        if (!writeTextFile(*options.decompileBytecodeOut, bytecode, writeError))
        {
            std::cerr << "error: " << writeError << '\n';
            return 1;
        }
    }
    try
    {
        medal::DecompileOptions decompileOptions;
        decompileOptions.encodeKey = options.decompileKey;
        std::cout << medal::decompileBytecode(bytecode, decompileOptions) << '\n';
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "error: decompile failed: " << error.what() << '\n';
        return 1;
    }
}

// Tell a connect("monitor", cb, "error") registration that the run is over.
// Called after the result is fully built, so nothing a handler does can change
// what the run reported.
void notifyDebuggerRunFinished(const ExecutionResult& result)
{
    // xdebug["end"] for threads that never finished, then xdebug.fend -- for
    // every debugged run, not only those with an error monitor.
    if (roblox::Debugger* debugger = roblox::Debugger::active())
        debugger->onRunComplete(result.ok ? "" : result.error.c_str());
    if (roblox::Debugger* debugger = roblox::Debugger::active();
        debugger && debugger->catching())
    {
        debugger->onRunFinished(result.ok ? "" : result.error.c_str());
    }
}

int main(int argc, char** argv)
{
    installCrashDump();
    matchRobloxFloatingPointMode();

    const CommandLineParseResult parsed = parseCommandLine(argc, argv);
    if (!parsed.ok)
    {
        std::cerr << "error: " << parsed.error << "\n\n";
        printUsage(argv[0]);
        return 2;
    }

    const CommandLineOptions& options = parsed.options;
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

    custom_luau::setBufferBudget(options.bufferMemoryMb << 20, options.bufferWriteMb << 20, options.bufferReadInMb << 20);
    custom_luau::setHeapBudget(options.heapMemoryMb << 20, options.heapWriteMb << 20, options.heapReadInMb << 20);

    if (options.decompilePath)
        return runDecompile(options);

    try
    {
        RuntimeConfig runtimeConfig;
        runtimeConfig.sandbox = options.sandbox;
        runtimeConfig.compile = options.compile;

        // Instance-valued globals must not be folded into import constants.
        //
        // The compiler resolves `game.Changed` -- any `game.X` -- once at load
        // and caches it, so every later read answers the same object. Roblox
        // does not: each read goes through __index, which is why a real client
        // hands back a fresh RBXScriptSignal every time and this host handed
        // back the same one at -O1 and above. The same folding would serve a
        // stale answer for any property that changes during the run, so this
        // applies to every mode, not only to a debugged one.
        for (const char* name : {"game", "workspace", "Workspace", "script", "plugin",
                                 "shared", "_G"})
            if (std::find(runtimeConfig.compile.mutableGlobals.begin(),
                    runtimeConfig.compile.mutableGlobals.end(), name)
                == runtimeConfig.compile.mutableGlobals.end())
                runtimeConfig.compile.mutableGlobals.emplace_back(name);

        runtimeConfig.maxInterrupts = 0;
        runtimeConfig.capture = options.capture;
        runtimeConfig.roblox.enabled = options.roblox;
        runtimeConfig.roblox.executor = options.executor;
        runtimeConfig.roblox.unsafe = options.unsafe;
        runtimeConfig.roblox.clientContext = options.robloxClientContext;
        // Stopping on every error, pcall-swallowed included, is now asked for
        // by the setup script: connect("monitor", cb, "error"). The debugger
        // turns error catching on when such a registration exists.
        runtimeConfig.roblox.catchErrors = false;
        runtimeConfig.roblox.slowWait = options.slowWait;
        runtimeConfig.roblox.placeId = options.placeId;
        runtimeConfig.roblox.placeName = options.placeName;
        runtimeConfig.roblox.sandbox = runtimeConfig.sandbox;
        runtimeConfig.roblox.debugger = options.debugger;
        runtimeConfig.roblox.debuggerScript = options.debuggerScript;
        runtimeConfig.roblox.scriptParent = options.robloxScriptParent;
        for (const DatamodelMount& mount : options.datamodelMounts)
        {
            runtimeConfig.roblox.mounts.push_back({
                std::filesystem::path(mount.filePath),
                mount.parentPath,
            });
        }

        if (options.executor)
            std::cerr << "note: --executor is an offline compatibility environment; it does not attach to or inject into Roblox\n";

        // Network access stays off unless --online is given, so an untrusted or
        // obfuscated script cannot fetch a remote payload just by being run.
        http::setOnlineEnabled(options.online);
        // An executor run defaults to the executor request shape -- different
        // headers, a different order, Connection: close -- because that is what a
        // server sees from one. It is only the DEFAULT: a debugger script can still
        // call xdebug.setrequestform("roblox"), and that runs after this point.
        if (options.executor)
            http::setRequestForm(http::RequestForm::Executor);
        if (options.online)
        {
            const bool executorForm = http::requestForm() == http::RequestForm::Executor;
            std::cerr << "warning: --online allows real network requests, sent as \""
                      << http::outgoingUserAgent()
                      << "\" (" << (executorForm ? "executor" : "roblox")
                      << " request form)\n";
        }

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
            notifyDebuggerRunFinished(result);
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
            notifyDebuggerRunFinished(result);
        }

        if (executionFailed)
            return executionCancelled ? 130 : 1;

        if (options.interactive || !executedSource)
            runRepl(runtime);

        return 0;
    }
    catch (const std::exception& exception)
    {
        std::cerr << "fatal: " << exception.what() << '\n';
        return 1;
    }
}
