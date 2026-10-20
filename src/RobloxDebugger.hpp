#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

struct lua_State;

namespace roblox
{
// Breakpoint and watchpoint engine for the executor environment.
//
// Every stop runs one callback script. That script is compiled once and
// executed in its own environment, where the global `context` describes the
// stop: what happened, where, and the whole live Lua context around it. See
// docs/DEBUGGER.md.
//
// The callback runs at maximum privilege -- the same surface as
// `--executor --unsafe` -- whether or not --unsafe was passed on the command
// line. A debugger callback exists to inspect and rewrite a running program, so
// gating it against the thing it is for would be pointless.
class Debugger
{
public:
    using CompileCallback = std::function<std::string(std::string_view)>;

    Debugger(lua_State* globalState, CompileCallback compile);
    ~Debugger();

    Debugger(const Debugger&) = delete;
    Debugger& operator=(const Debugger&) = delete;

    // Registers the `debugger` global.
    void install();

    // Turns on the VM's single-step dispatch immediately. The interpreter picks
    // its stepping loop when it is entered, so watches only cover the frame that
    // is already running if this happened first -- which is what --debugger is
    // for. Without it, watches engage at the next interpreter entry.
    void enableSteppingNow();

    // Stop at the next line, the way a callback's own step() does. Used by
    // Capture the integrated global environment for `thread` -- every name the
    // default environment exports before the program runs. Called once the
    // --roblox / --executor surface is fully installed and immediately before
    // the program's first instruction, which is the only moment the set means
    // "what the environment provides" rather than "what exists now".
    void captureIntegratedGlobals(lua_State* thread);

    // --envdump's debug mode: stop the debugger instead of writing a line.
    void breakAtNextLine(lua_State* state, const char* label = nullptr);

    // connect("monitor", cb, "error"): stop on every error, including ones a pcall
    // would swallow, with the failing operation's cause and operands in
    // .
    // protectedCall distinguishes an error a pcall is about to swallow from
    // the one that ENDS THE RUN. Only the first used to fire, so a debugger
    // script had no way to learn the run had finished -- which is the one thing
    // it needs in order to print a summary.
    // threadEnded: the error ENDS a coroutine -- nothing inside it caught it
    // (src/luau_patch/CustomLuauHost.h custom_luau_threaderror). Reported with
    // ctx.protected = true -- the resume that ran it catches it -- and
    // ctx.threadended = true.
    void onError(lua_State* state, const char* message, bool protectedCall = true, bool threadEnded = false);
    void setCatching(bool enabled);
    [[nodiscard]] bool catching() const;

    // The run has ended, with `error` empty on success. Fires the same
    // connect("monitor", cb, "error") registrations with ctx.protected = false.
    // Separate from onError because it runs on the debugger's OWN state after
    // everything is over, never on a thread that is mid-unwind.
    void onRunFinished(const char* error);

    // A thread finished: returned (ok) or raised `error`. Fires the
    // xdebug["end"] registrations for it. Reported by whoever resumed it -- the
    // runtime for the script's own thread, the scheduler for tasks; a guest
    // coroutine is noticed by polling from the debugger's hooks.
    void onThreadFinished(lua_State* thread, bool ok, const char* error);

    // The whole run is over (`error` empty on success). Registrations for
    // threads that never finished fire, then xdebug.fend -- once per run, so a
    // run that fexit() ended does not fire it twice.
    void onRunComplete(const char* error);

    // The callback script named on the command line. Every debugger session --
    // one per thread -- starts with it.
    void setInitialCallbackPath(std::string path);

    // Instance property access, reported by the Roblox environment because an
    // Instance write never reaches a store instruction this engine can decode.
    void onInstanceAccess(
        lua_State* state,
        const void* instance,
        std::string_view instanceName,
        std::string_view key,
        bool write);
    [[nodiscard]] bool watchingInstances() const;

    // Buffer access, reported by the wrappers installed over the buffer library
    // -- buffers have no metatable, so there is no other interception point.
    void onBufferAccess(
        lua_State* state,
        const void* buffer,
        std::string_view operation,
        bool write);
    [[nodiscard]] bool watchingBuffers() const;

    // While true, executor routines that normally require --unsafe are allowed:
    // the callback is running.
    [[nodiscard]] bool callbackElevated() const;

    // Whether a stop would actually reach a callback. --executor builds a
    // Debugger whether or not --debugger was passed, so the object existing
    // proves nothing about a break being observable.
    [[nodiscard]] bool hasCallback() const;

    // fexit() was called: the whole run is being torn down, not just the thread
    // that asked. Every thread that tries to execute afterwards is unwound, the
    // scheduler stops draining, and the host reports this reason.
    [[nodiscard]] bool hardExitRequested() const;
    [[nodiscard]] const std::string& hardExitReason() const;

    // The debugger the VM callbacks should talk to. One executor environment
    // exists per process.
    [[nodiscard]] static Debugger* active();

    struct Impl;
    // The control-flow globals in the callback environment reach state here.
    [[nodiscard]] Impl* implForCallbacks() const { return impl_.get(); }

private:
    std::unique_ptr<Impl> impl_;
};

// *** EVERYTHING THE DEBUGGER ALLOCATES IS TAGGED, SO THE GUEST CANNOT FIND IT. ***
//
// The debugger shares the guest's heap and registry, and an executor script has
// getgc() and debug.getregistry(): it walked straight to the setup script's
// closures (their source names debug_env.lua), the callback contexts, and the
// xdebug table itself -- which it could then CALL. Every GC object created
// while debugger code runs is allocated in this Luau memory category; getgc
// skips it and debug.getregistry() hands back a view without it.
inline constexpr int kDebuggerMemoryCategory = 254;

// Allocate in `category` for the lifetime of the scope (default: the
// debugger's), restoring whatever was active before. Nests.
class DebuggerAllocationScope
{
public:
    explicit DebuggerAllocationScope(lua_State* state, int category = kDebuggerMemoryCategory);
    ~DebuggerAllocationScope();
    DebuggerAllocationScope(const DebuggerAllocationScope&) = delete;
    DebuggerAllocationScope& operator=(const DebuggerAllocationScope&) = delete;

private:
    lua_State* state_;
    int previous_;
    // The VM's main thread, whose own active category is switched too: parts of
    // the environment allocate through it rather than the thread at hand.
    lua_State* main_ = nullptr;
    int previousMain_ = 0;
    // GC pacing: see the constructor.
    bool ownsGcPause_ = false;
    std::size_t savedThreshold_ = 0;
    std::size_t bytesAtEntry_ = 0;
};

// True for a GC object the guest must not see: allocated in the debugger's
// category, or a Lua closure built from a debugger prototype at guest time (a
// hook body creating a function on each call). `exemptProto` is the hook
// trampoline, which hooked GUEST closures run and which must stay visible.
[[nodiscard]] bool debuggerOwnsObject(const void* gcobject, const void* exemptProto = nullptr) noexcept;
// Same test for the value at `index` (false for non-collectable values).
[[nodiscard]] bool debuggerOwnsValue(lua_State* state, int index, const void* exemptProto = nullptr) noexcept;

// lua_ref/lua_getref/lua_unref, but kept in the debugger's own table instead of
// the registry's ref slots. Debugger refs used to churn the shared allocator,
// so every ref the GUEST later caused landed on a different registry index
// than in a run without the debugger -- a deterministic tell even once the
// debugger's own entries were hidden. Same calling conventions as the stock API.
int debuggerRef(lua_State* state, int index);
int debuggerGetRef(lua_State* state, int ref);
void debuggerUnref(lua_State* state, int ref);

// A debugger callback (setup script, handler) is running on some thread.
[[nodiscard]] bool debuggerInCallback() noexcept;

// Turn the debugger's step hook and single-step dispatch on for `state`, even
// when no registration needs them -- the symbolic engine runs per instruction
// without one.
void debuggerEnsureStepping(lua_State* state);

// A symbolic-engine callback -- symbolic.csymcb's, symbolic.jcc's -- called
// with the context any registration's callback gets (event `event`, kind
// "symbolic", id the VM level): callback(context, <what pushArguments pushes;
// it returns how many>). `decorate` adds to the context; `readResult` sees
// the callback's first result on top of the stack. Never on a probe's path
// unless `duringProbe`. False when no stop can be made on `state` now (no
// session, or too deep).
struct SymbolicCall
{
    int callbackRef = -1;
    int level = 1;
    const char* event = "symbolic";
    std::function<void(lua_State*, int)> decorate;
    std::function<int(lua_State*)> pushArguments;
    std::function<void(lua_State*)> readResult;
    // Instead of readResult: every result, `count` of them from stack index
    // `first` of the state it ran on.
    std::function<void(lua_State*, int, int)> readResults;
    bool duringProbe = false;
    // Whose debugger session asks: a callback probe runs on a thread of its
    // own, which has none, so it is the session of the run's thread it came
    // from (nullptr: the state's own).
    lua_State* sessionThread = nullptr;
};
bool debuggerCallSymbolic(lua_State* state, const SymbolicCall& call);
} // namespace roblox
