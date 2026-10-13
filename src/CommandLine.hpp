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
    // --placeid: what game.PlaceId and game.GameId report. Zero means the flag
    // was not given, and the Roblox environment substitutes its own default
    // rather than letting a zero reach the DataModel -- a sample treats an id
    // of zero as "not a real place" and kills the run with an empty message.
    std::int64_t placeId = 0;
    // --placename: what game.Name, tostring(game) and game:GetFullName() report,
    // and the name quoted when a member miss on `game` is refused. Empty means
    // the flag was not given and the DataModel keeps its default. A client
    // answers the PLACE's name here -- never the word "Game" -- so this is the
    // one string that cannot be derived and has to be told to the host.
    std::string placeName;
    std::vector<DatamodelMount> datamodelMounts;

    CompileSettings compile;

    // Analysis capture: chunk recording, string/heap dumps, run
    // guards. Off unless one of its switches is given.
    CaptureConfig capture;

    // --decompile <file>: print the file decompiled back to Luau with the
    // embedded decompiler, then exit. Source text is compiled first with the
    // compile flags given; a file whose first byte is a bytecode version (or 0,
    // a compile error) is read as bytecode.
    std::optional<std::string> decompilePath;
    // --decompile-key <n>: opcodes are stored as op * key mod 256 (Roblox
    // client bytecode uses 203; plain Luau bytecode uses 1).
    std::uint8_t decompileKey = 1;
    // --buffer-memory, --buffer-write, --buffer-readin <MB>: buffers in memory
    // up to the first, the rest in a file, the newest `write` MB of it and
    // `readin` MB more held in memory (src/BufferStore.hpp). --heap-* <MB>: the
    // same for every other allocation of the Luau state.
    std::uint64_t bufferMemoryMb = 1400;
    std::uint64_t bufferWriteMb = 100;
    std::uint64_t bufferReadInMb = 100;
    std::uint64_t heapMemoryMb = 1400;
    std::uint64_t heapWriteMb = 100;
    std::uint64_t heapReadInMb = 100;
    // --decompile-bytecode-out <file>: also write the bytecode that was
    // decompiled, for inspection or a round trip.
    std::optional<std::string> decompileBytecodeOut;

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
