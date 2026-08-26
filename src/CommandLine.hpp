#pragma once

#include "CompileSettings.hpp"
#include "VmCapture.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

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
    // --roblox local|server. A LocalScript cannot call loadstring on Roblox;
    // a server Script can. Defaults to server, which is what a plain
    // --roblox <parent> has always emulated.
    bool robloxClientContext = false;
    // --slow-wait: give wait() and task.wait() their real Roblox durations
    // instead of resuming on the next scheduler pass.
    bool slowWait = false;
    std::vector<DatamodelMount> datamodelMounts;

    CompileSettings compile;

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
