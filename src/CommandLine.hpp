#pragma once

#include "LuaVmDevirtualizer.hpp"
#include "VmCapture.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct SymbolizeTupleOptions
{
    bool enabled = false;

    // Positional values accepted by --symbolize [..].
    bool disassemble = false;
    bool finalFullAssemblyDecompile = false;
    bool llvmEndOptimization = false;
    int autonomousReconstructionDepth = 0;
};

struct DevirtualizationOptions
{
    bool enabled = false;
    LuaVmProfile profile = LuaVmProfile::Auto;
};

struct DatamodelMount
{
    std::string filePath;
    std::string parentPath;
};

struct CommandLineOptions
{
    bool showHelp = false;
    bool showVersion = false;
    bool interactive = false;
    bool disassemble = false;
    bool reassemblePure = false;
    bool symbolizeBacktrace = false;
    bool sandbox = CUSTOM_LUAU_DEFAULT_SANDBOX != 0;

    bool roblox = false;
    bool executor = false;
    // Real network access for HttpService, game:HttpGet, and the executor's
    // request(). Off by default: the emulator is meant to run untrusted and
    // obfuscated scripts, and those routinely fetch a remote payload the moment
    // they are given the chance.
    bool online = false;
    // Unlocks debug routines that can corrupt the VM if misused -- currently
    // debug.setproto, which rewrites a function's child prototype table.
    bool unsafe = false;
    // Turns the VM's single-step dispatch on before the script starts, so
    // debugger watches cover the very first frame instead of engaging at the
    // next interpreter entry. Costs speed on every instruction.
    bool debugger = false;
    // The Luau file run at every debugger stop, named by --debugger <file>.
    std::string debuggerScript;
    std::string robloxScriptParent;
    std::vector<DatamodelMount> datamodelMounts;

    int optimizationLevel = 1;
    int debugLevel = 1;
    bool optimizationLevelExplicit = false;
    bool debugLevelExplicit = false;

    SymbolizeTupleOptions symbolization;
    DevirtualizationOptions devirtualization;
    // Analysis capture: chunk recording, string/heap dumps, run
    // guards. Off unless one of its switches is given.
    CaptureConfig capture;

    std::optional<std::string> executeCode;
    std::optional<std::string> scriptPath;
    std::vector<std::string> scriptArguments;
};

struct CommandLineParseResult
{
    bool ok = false;
    CommandLineOptions options;
    std::string error;
};

CommandLineParseResult parseCommandLine(int argc, char** argv);
void printUsage(const char* executableName);
void printVersion();
