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
// The name of a Luau builtin by its bytecode id -- "string.sub" for the id a
// FASTCALL carries -- so a call the compiler lowered to a builtin can be
// reported like any other. Null for an id that names nothing.
const char* luauBuiltinName(int id);
// Turn one --envdump channel on or off while the program runs.
// channel 1 = calls, 2 = missing globals, 3 = environment table reads.
// `brk` makes each logged event of that channel stop the debugger.
bool vmCaptureConfigureEnvLog(lua_State* state, int channel, bool enabled,
                              std::uint64_t max, bool brk, bool toFile);

// Capture the tables the environment exports, immediately before the program's
// first instruction. The --envdump call log uses it to tell a method on an
// environment object from a method on one the program built. Independent of the
// debugger: --envdump is used on its own, and gating this behind an active
// debugger left the log unfiltered in exactly the runs that need it most.
void vmCaptureIntegratedTables(lua_State* thread);

// Report an error the environment is about to raise, for --envdump.
//
// The VM's own protected-error callback is skipped when the error comes from
// inside a C function -- it is gated on the thread being yieldable, and a C
// call is not -- so an error like `game.NoSuchMember = 1` inside a pcall never
// reaches it. Those are exactly the errors a script swallows and never prints,
// which is what the log is for. Called before the error is thrown, because
// afterwards the stack has already been unwound.
void vmCaptureNoteEnvironmentError(lua_State* state, const char* message);
// Cheap guard so the raise path formats nothing when --envdump is off.
[[nodiscard]] bool vmCaptureWantsEnvironmentErrors();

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
            !epiloguePath.empty() || !inputs.empty() || watch || spoofLine > 0 || spoofSource ||
            sampleInterval > 0 || envLog || envLogGlobals || envLogAllGlobals || envLogTables ||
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

    // Trace every call into a C function -- print, warn, Instance.new,
    // game:GetService, and everything else the environment exposes -- to
    // log.txt, with the call site, the arguments, the results, and a running
    // total per function. Errors raised under pcall/xpcall are recorded in the
    // same file, including the ones the script swallows.
    //
    // Decoded from CALL instructions rather than by wrapping the functions
    // themselves, so it sees calls reached through metatables, __namecall and
    // upvalues, not only what happens to be reachable from the globals table.
    bool envLog = false;
    // Stop after this many entries. 0 keeps logging for the whole run.
    std::uint64_t envLogMax = 0;

    // Snapshot execution every N interrupts, appending one compact record per
    // sample to samples.jsonl: the pc, the stack depth, and each sampled
    // frame's registers and active local names.
    //
    // This exists because probing a VM-obfuscated build from Lua means hooking
    // whichever primitive that build happens to lean on -- which changes per
    // build, and which for the hot ones fires tens of millions of times, where
    // the hook cost swamps what is being measured. Sampling here is native, so
    // it works the same on any build and costs nothing per instruction that is
    // not sampled.
    //
    // N counts interrupts, not raw instructions: the VM raises those at loop
    // back edges, calls and returns. A dispatcher loop therefore yields roughly
    // one interrupt per virtual instruction, which is the granularity this is
    // for, and it avoids the single-step penalty entirely.
    std::uint64_t sampleInterval = 0;
    // How many frames to record per sample, innermost first. A dispatcher keeps
    // its state in the innermost frame, so one is usually the useful answer and
    // a full stack is mostly noise.
    int sampleFrames = 1;
    // Cap on how much of a string value a sample records.
    int sampleStringLimit = 64;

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
    // --envdump's "index" mode. Records every global read that resolved to nil
    // into the environment log, with the site that read it. Repeats are not
    // collapsed: how often a name is probed is itself the interesting part.
    bool envLogGlobals = false;
    // --envdump's "global" mode. Records every global read, not only the ones
    // that resolved to nil -- what the program reached for, whether or not the
    // environment had it.
    bool envLogAllGlobals = false;
    // Whether protected-call errors are written into the log. On by default:
    // an error a pcall swallows is usually the reason for looking at all.
    bool envLogErrors = true;
    // --envdump's "nested" mode. Logs every read of a member of an environment
    // table -- string.rep, debug.info, table.concat. xdebug is excluded: it is
    // the debugger's own surface.
    bool envLogTables = false;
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
    // One compact record appended to samples.jsonl; see sampleInterval.
    void sample(lua_State* state);
    // Decode the instruction about to run; log it when it calls a C function,
    // and pick up the results of the previous one. See envLog.
    void onEnvStep(lua_State* state);
    // Record the environment's exported C functions before the script runs, so
    // the log can tell them from closures the script makes itself.
    void snapshotEnvironment(lua_State* state);
    [[nodiscard]] bool wantsEnvLog() const noexcept;
    // Per-function totals, plus how the run ended when it ended badly.
    void writeEnvSummary(bool ok, std::string_view runError);
    // An error the environment is about to raise; see the free function above.
    void noteEnvironmentError(lua_State* state, const char* message);
    void finish(lua_State* state, bool ok, std::string_view error);

    // Bodies of the Lua-visible entry points; public because the C thunks that
    // reach them are free functions.
    int luaDump(lua_State* state);
    int luaNote(lua_State* state);
    int luaGc(lua_State* state);
    // Records one missed global name. Public for the C __index thunk.
    [[nodiscard]] bool wantsEnvGlobalLog() const noexcept;
    [[nodiscard]] bool wantsEnvTableLog() const noexcept;
    void configureEnvLog(int channel, bool enabled, std::uint64_t max, bool brk,
                         bool toFile);
    // False when the hook is already in place, so it is not wrapped twice.
    void noteEnvironmentTableAccess(lua_State* state, const char* owner,
                                    const char* key, std::size_t len);
    void noteEnvironmentGlobalMiss(lua_State* state, const char* name, std::size_t len);
    void noteEnvironmentGlobalHit(lua_State* state, const char* name, std::size_t len);
    // Decoded straight from the instruction stream; nothing is installed in
    // the guest environment for these.
    void noteEnvironmentGlobalRead(lua_State* state, const char* name, std::size_t len);
    void emitEnvLine(std::string text, std::uint64_t position);
    void drainEnvLines(bool all);

    // The site is rendered by the caller: this header stays free of VM types.
    void noteEnvironmentWrite(lua_State* state, const std::string& site, const std::string& target);
    void noteEnvironmentMemberRead(lua_State* state, void* table, const char* key, std::size_t len);
    void noteEnvironmentImportRead(lua_State* state, const char* owner, std::size_t ownerLen,
                                   const char* key, std::size_t len);
    [[nodiscard]] bool wantsAnyEnvLog() const noexcept;
    [[nodiscard]] bool isEnvironmentTable(lua_State* state, void* table);
    [[nodiscard]] const char* environmentTableName(void* table) const;

    [[nodiscard]] const std::vector<std::string>& diagnostics() const noexcept { return diagnostics_; }

private:
    struct Impl;

    CaptureConfig config_;
    std::unique_ptr<Impl> impl_;
    std::vector<std::string> diagnostics_;
    bool stopRequested_ = false;
};
