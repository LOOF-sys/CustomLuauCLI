#pragma once

// Capture surface for analysing VM-obfuscated scripts.
//
// The deobfuscation pipeline used to host these samples in a Lua 5.1 runtime
// driven from Python. Every difference between that host and Luau was
// something a protected build could see, and reading captured values back
// through the Python/Lua bridge cost orders of magnitude more time than the
// interpreter itself. This module moves the whole capture surface into the
// real interpreter: chunks are recorded where they are compiled, values are
// serialised by C++ walking the actual Lua objects, and the artefacts land on
// disk in the form the pipeline already reads.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct lua_State;

// Applies the active capture's line spoof to the function at `index`.
// Free-standing so any load site can call it: `loadstring` lives in the
// Roblox environment, which holds no reference to the capture.
void vmCaptureSpoofLines(lua_State* state, int index);
// If the active capture asked for it, wrap the current thread's global
// __index with a C logger. Call after the environment is installed.
void vmCaptureInstallGlobalLog(lua_State* state);

// --spoof-lines rewrites a prototype's line table in place, so the real lines
// are gone from the VM once it has run. These recover what was there before,
// for the one caller that must not be lied to: the debugger. `proto` is a
// Proto*, kept opaque here so this header stays free of VM internals.
//
// vmCaptureOriginalLine returns -1 when the prototype was never spoofed, which
// means the VM's own line is already the true one.
[[nodiscard]] int vmCaptureOriginalLine(const void* proto, int pc);
[[nodiscard]] const char* vmCaptureOriginalSource(const void* proto);
[[nodiscard]] bool vmCaptureLinesAreSpoofed();

struct CaptureConfig
{
    // Any of the switches below turns the module on.
    [[nodiscard]] bool enabled() const noexcept
    {
        return chunks || strings || heap || dumpValues || frames || errors ||
            stackProfileMs > 0 ||
            !substitutionMap.empty() || !preludePath.empty() ||
            !epiloguePath.empty() || !inputs.empty() || watch || spoofLine > 0 || spoofSource || logGlobals ||
            traceUpvalue >= 0 ||
            !statusPath.empty() || runSeconds > 0.0 || runInstructions > 0;
    }

    std::filesystem::path directory{"."};

    // Record every chunk this run compiles -- the top-level script and
    // everything handed to loadstring/load underneath it.
    bool chunks = false;
    // Walk the interpreter's string table and write every live string.
    bool strings = false;
    // Walk the GC heap and write every live table.
    bool heap = false;
    // Record every error raised inside a protected call.
    bool errors = false;
    // Expose __cap_dump / __cap_note / __cap_strings to the script.
    bool dumpValues = false;

    // sha256 -> replacement file. A chunk whose source hashes to a key is
    // compiled from the replacement instead, which is how an offline
    // instrumentation pass gets its rewritten VM back into the run.
    std::filesystem::path substitutionMap;
    // Lua source executed in the script's environment before the script.
    std::filesystem::path preludePath;
    // Lua source executed on the same thread once the script has
    // stopped, however it stopped. The recorders a prelude installs are
    // read back from here.
    std::filesystem::path epiloguePath;
    // Read into the global `__cap_input`. The executor filesystem is
    // in-RAM, so a driver that loads its own sample cannot otherwise
    // reach one.
    std::vector<std::filesystem::path> inputs;
    // Machine-readable outcome for the driving pipeline.
    std::filesystem::path statusPath;

    double runSeconds = 0.0;
    std::uint64_t runInstructions = 0;
    // Abort the run as soon as a chunk at least this large is compiled --
    // enough to lift a wrapped build's inner VM without running the guest.
    std::uint64_t stopOnChunk = 0;

    // Serialise every live frame -- registers, upvalues and everything
    // reachable from them -- when the run stops. A VM interpreter keeps
    // the program it is running in exactly those slots.
    bool frames = false;
    std::uint64_t frameNodeLimit = 4000000;

    // Sample the Lua call stack this often, in milliseconds. A build that
    // answers a failed environment check with a silent spin looks exactly like
    // a slow one from outside; the profile says which it is.
    std::uint64_t stackProfileMs = 0;
    // With the profile on, also histogram the numeric upvalues and
    // registers of the innermost Lua frame.
    bool watch = false;
    // Report this line for every instruction of every chunk loaded:
    // debug.info/getinfo "l", linedefined, traceback, and the
    // `chunk:LINE:` prefix on every runtime error. 0 disables.
    int spoofLine = 0;
    // Flatten newlines/tabs in each spoofed prototype's source string,
    // so short_src and debug.getinfo(f).source do not reveal formatting.
    bool spoofSource = false;
    // Log every global the guest reads that resolves to nil, to
    // globals.txt -- names what the environment is still missing.
    bool logGlobals = false;
    // Ring-buffer the innermost Lua closure's Nth upvalue at every
    // interrupt. Negative disables it.
    int traceUpvalue = -1;
    std::uint64_t traceSize = 1 << 20;

    // Guards on the string sweep: strings shorter than this are noise, and a
    // decryption loop can mint more of them than any file wants to hold.
    std::uint32_t stringMinLength = 2;
    std::uint64_t stringLimit = 4000000;
    // Sweep this often during the run as well as at the end, so a constant
    // that is decoded, used and dropped is still seen.
    std::uint64_t stringSweepInterrupts = 2000000;
};

class VmCapture
{
public:
    explicit VmCapture(CaptureConfig config);
    ~VmCapture();

    VmCapture(const VmCapture&) = delete;
    VmCapture& operator=(const VmCapture&) = delete;

    [[nodiscard]] const CaptureConfig& config() const noexcept { return config_; }

    // Called with every chunk before it is compiled. Returns the source that
    // should actually be compiled, which differs only when a substitution is
    // configured for it. The returned view stays valid until the next call.
    [[nodiscard]] std::string_view onCompile(std::string_view source);

    // True once a chunk at least `stopOnChunk` bytes has been compiled.
    [[nodiscard]] bool stopRequested() const noexcept { return stopRequested_; }

    // Registers __cap_dump / __cap_note / __cap_strings. Called after the
    // environment is built and before the script is loaded.
    void install(lua_State* state);

    // Rewrite the line info of the chunk at `index` (and every
    // prototype nested in it) so all of it reports `spoofLine`.
    void applyLineSpoof(lua_State* state, int index);

    // Deadline / budget bookkeeping, driven from the interrupt callback.
    void startRun();
    // Returns a non-null reason when the run should be stopped.
    [[nodiscard]] const char* poll(lua_State* state);
    // Records the frames and hands the reason back to the caller.
    [[nodiscard]] const char* stop(lua_State* state, const char* reason);

    void sweepStrings(lua_State* state);
    void sampleStack(lua_State* state);
    void onProtectedError(lua_State* state);
    void watchFrame(struct CallInfo* ci, struct Closure* cl);
    void writeTrace();
    void dumpHeap(lua_State* state);
    void writeProfile(lua_State* state);
    void dumpFrames(lua_State* state, std::string_view reason);
    void finish(lua_State* state, bool ok, std::string_view error);

    // Bodies of the Lua-visible entry points; public because the C thunks that
    // reach them are free functions.
    int luaDump(lua_State* state);
    int luaNote(lua_State* state);
    int luaGc(lua_State* state);
    // Records one missed global name. Public for the C __index thunk.
    void logGlobalMiss(const char* name, std::size_t len);
    [[nodiscard]] bool wantsGlobalLog() const noexcept;

    [[nodiscard]] const std::vector<std::string>& diagnostics() const noexcept { return diagnostics_; }

private:
    struct Impl;

    CaptureConfig config_;
    std::unique_ptr<Impl> impl_;
    std::vector<std::string> diagnostics_;
    bool stopRequested_ = false;
};
