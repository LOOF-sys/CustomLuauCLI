#include "RobloxDebugger.hpp"
#include "CustomLuauHost.h"
#include "ExecutorEnvironment.hpp"

#include "HostCollector.hpp"
#include "HttpClient.hpp"
#include "RobloxEnvironment.hpp"
#include "SymbolicEngine.hpp"
#include "VmCapture.hpp"

#include "lua.h"
#include "lualib.h"

#include "lobject.h"
#include "ldebug.h"
#include "lfunc.h"
#include "lgc.h"
#include "lmem.h"
#include "lstate.h"
#include "lapi.h"
#include "ldo.h"

#include "Luau/Bytecode.h"
#include "Luau/BytecodeUtils.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <list>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <vector>

namespace roblox
{

// Non-zero while a debugger callback is running. The environment log excludes
// the debugger: its calls, table reads and missing globals are the debugger
// inspecting the program, not the program touching its environment.
namespace
{
int gDebuggerCallbackDepth = 0;
// Bumped by every write through a live environment view (retireImportCache),
// so a safeenv cleared for one FASTCALL is not put back over a write's clear.
std::uint64_t gImportCacheRetirements = 0;
}

// *** THE xdebug TABLE LIVES IN THE REGISTRY, NOT IN THE GUEST'S GLOBALS. ***
//
// It used to be installed with lua_setglobal, which put the debugger's entire
// API in the environment of the program being debugged. That defeats the point:
// the debugger exists to observe a program that must not be able to tell it is
// there, and a guest could not only SEE `xdebug` but call it -- read the
// debugger's own surface, hook functions, unlock what the host locked. On top
// of that, no real Roblox client has a global named xdebug, so its presence was
// a one-index tamper tell for any sample that looks.
//
// The registry is not reachable from Lua, so the table is now invisible to the
// guest by construction rather than by filtering. Debugger code still gets it:
// ensureCallbackEnv puts it into the callback environment explicitly, which is
// the only environment that should ever have it.
constexpr const char* kDebuggerApiRegistryKey = "CustomLuau.Debugger.Api";

bool debuggerInCallback() noexcept
{
    return gDebuggerCallbackDepth > 0;
}

// Make the debugger stop at the next line. Used by --envdump's break flag, so
// a logged event hands control to the callback right after it happens.

void debuggerBreakNow(lua_State* state, const char* label) noexcept
{
    // Enabling stepping alone produces no stop: a stop needs a watch or a
    // pending one-shot. This asks for the same thing the callback's own
    // step() asks for -- stop at the next line.
    if (Debugger* active = Debugger::active())
        active->breakAtNextLine(state, label);
}
namespace
{
Debugger* gActive = nullptr;

// Every registration created by xdebug.connect is one of these. The first five
// are the resolved targets of connect("watch", ...); the rest map one-to-one to
// a connect kind.
enum class Kind
{
    Table,          // watch: a named table
    Variable,       // watch: a named local
    Buffer,         // watch: a named buffer
    Instance,       // watch: a named Instance
    GlobalVar,      // watch: a named global
    ExecLine,       // connect("execution", cb, "line")        -- every line
    ExecInstruction,// connect("execution", cb, "instruction") -- every instruction
    Operation,      // connect("operation", cb, op, target, ...)
    Calls,          // connect("monitor", cb, "calls", ...)
    GlobalAccess,   // connect("monitor", cb, "globals", mode, ...)
    Error,          // connect("monitor", cb, "error")
    Timer,          // connect("timer", cb, "clock"|"count", amount)
    Symbolic,       // a symbolic-engine level's callback: symbolic.vregs/vcontext(LX, cb, ...)
    Interrupt,      // xdebug.interrupt(thread | nil, cb): one stop per thread
};

// connect("monitor", cb, "globals", mode, ...): which global accesses fire.
enum class GlobalMode
{
    Invalid,      // only reads that resolve to nil
    BaseGlobals,  // every global read
    Nested,       // base globals plus reads of members of tables in the global env
};

enum class Access
{
    Write,
    Read,
    Both,
};

[[nodiscard]] bool wantsWrite(Access access)
{
    return access == Access::Write || access == Access::Both;
}

[[nodiscard]] bool wantsRead(Access access)
{
    return access == Access::Read || access == Access::Both;
}

[[nodiscard]] const char* kindName(Kind kind)
{
    switch (kind)
    {
    case Kind::Table: return "table";
    case Kind::Variable: return "variable";
    case Kind::Buffer: return "buffer";
    case Kind::Instance: return "instance";
    case Kind::GlobalVar: return "global";
    case Kind::ExecLine: return "line";
    case Kind::ExecInstruction: return "instruction";
    case Kind::Operation: return "operation";
    case Kind::Calls: return "call";
    case Kind::GlobalAccess: return "globalaccess";
    case Kind::Error: return "error";
    case Kind::Timer: return "timer";
    case Kind::Symbolic: return "symbolic";
    case Kind::Interrupt: return "interrupt";
    }
    return "unknown";
}

struct Watch
{
    int id = 0;
    Kind kind = Kind::Table;
    Access access = Access::Write;
    bool enabled = true;
    int hits = 0;

    // Every registration carries its own callback -- connect(kind, callback,...).
    int callbackRef = LUA_NOREF;

    // connect("monitor","calls",...): the functions to report, by identity.
    // Empty with allCalls set means every default environment function.
    std::unordered_set<const void*> callFunctions;
    bool allCalls = false;

    // connect("monitor","globals",mode,...).
    GlobalMode globalMode = GlobalMode::BaseGlobals;
    std::unordered_set<std::string> extraGlobals;

    // connect("operation",op,...): the operation names, and optional custom
    // parameters handed back to the callback.
    std::unordered_set<std::string> operations;
    int paramsRef = LUA_NOREF;

    // connect("watch",...) / connect("operation",...): an optional target that
    // restricts the registration to one function (by identity) or one stack
    // level instead of the whole environment.
    const void* targetFunction = nullptr;

    // What the user named, kept for reporting even once it is resolved.
    std::string name;
    // -1 means "at any level".
    int level = -1;

    // Execution breakpoints.
    int line = -1;
    std::string source;

    // Resolved object identity for table/buffer/instance watches. Pointer
    // comparison is what makes a same-named object at another level a
    // different watch.
    const void* pointer = nullptr;

    // Variable watches. The frame is stored as a depth from the stack base so
    // it stays meaningful as the stack grows and shrinks. A local lives in one
    // frame of one thread's stack, so this is the one kind of registration
    // that is bound to a thread: the one whose stack it was found on.
    int frameDepth = -1;
    int localIndex = -1;
    bool hasLast = false;
    TValue last{};
    lua_State* boundThread = nullptr;

    // The name did not exist yet when the watch was created -- the usual case
    // for a breakpoint armed from the init call, which runs before the script
    // has declared anything. Resolution is retried as the program runs.
    bool pending = false;

    // Disconnected, or connected, while the thread's registrations were being
    // walked: not live (enabled is false) until the walk ends, when a dead one
    // is erased and an arming one is enabled. See WatchWalk.
    bool dead = false;
    bool arming = false;
};

// *** ONE SET OF REGISTRATIONS, FOR EVERY THREAD. *** (owner, 2026-10-18)
// Everything xdebug.connect registers applies on every thread the guest runs
// -- the main thread, every coroutine, every scheduler task -- exactly as on
// the thread that registered it, the way the symbolic engine's callbacks
// already did. A coroutine is not a blind spot: nothing has to be registered
// again on it, and nothing can be missed inside it. A callback that wants one
// thread only asks `context.thread` or `coroutine.running()`. What IS per
// thread is execution state -- the Session below: the line a thread is on, a
// step() it asked for, the call it is stopped in.
//
// The registry also holds what describes the ENVIRONMENT rather than a thread:
// the one callback environment every callback runs in (so the debugger's own
// code is recognised as such on any thread), and the environment's names and
// tables as they stood before the program's first instruction.
struct Registry
{
    // A list, so a registration connected or disconnected from a callback
    // moves none of the others under a walk that is still going (WatchWalk).
    std::list<Watch> watches;
    // Walks of `watches` in progress -- on any thread: a callback on one thread
    // can run guest code on another, which walks the same list -- and whether a
    // registration died or was born during one.
    int walking = 0;
    bool watchesChanged = false;
    int nextId = 1;
    // How many watches are still waiting for their name to appear.
    int pendingWatches = 0;
    // Stops open right now, on every thread together. A callback can run guest
    // code on another thread, which stops there in turn, so the cap on nesting
    // (fire) has to count across threads or it bounds nothing.
    int stopsOpen = 0;
    // Every guest thread has been armed for stepping (armGuestThreads); once
    // is enough, as every later thread inherits it from the one creating it.
    bool guestThreadsArmed = false;

    // The environment the setup script and every connect() callback run in. It
    // persists for the run, so a callback keeps its own state and reaches
    // xdebug across stops, on whichever thread it fires.
    int callbackEnvRef = LUA_NOREF;
    const void* callbackEnvPointer = nullptr;

    // Tables reachable from the global environment, for monitor globals
    // "nested". Collected once: this is consulted per instruction.
    std::unordered_set<const void*> envTables;
    bool envTablesCollected = false;
    // The environment's global NAMES, captured before the program's first
    // instruction. Under --no-sandbox the guest writes into the same table the
    // environment uses, so "is it a raw key" cannot separate them there; a name
    // that did not exist before the program started is the program's.
    std::unordered_set<std::string> envGlobalNames;
    bool envGlobalNamesCollected = false;
    // Set when the walk met an __index that is a FUNCTION. Such a chain cannot
    // be listed -- names can only be probed -- so the captured set is known to
    // be incomplete and a miss cannot be read as "the program defined it".
    bool envChainUnenumerable = false;
    // Qualified names for the environment's own functions -- "Instance.new"
    // rather than a bare "new", which several constructors share. Collected
    // once, lazily, on the first call a monitor reports.
    std::unordered_map<const void*, std::string> envPaths;
    bool envPathsCollected = false;
};

// One thread's execution state under the debugger. The registrations are not
// here: they are the Registry's, and apply on every thread.
struct Session
{
    // The registrations, shared by every session (set by sessionFor).
    Registry* registry = nullptr;
    bool enabled = true;

    // The one-shot setup script has been executed on this thread.
    bool setupDone = false;

    // Handed to resume()/step(); becomes the next stop's `report`.
    int reportRef = LUA_NOREF;
    int pendingReportRef = LUA_NOREF;

    bool inCallback = false;
    // How many callbacks are on the stack. A callback may run guest code, and
    // that guest code is monitored, so a stop can nest -- but not without end.
    int fireDepth = 0;
    bool steppingEnabled = false;
    bool stepOnce = false;
    // Several registrations can fire for one interrupt. step() must win over a
    // resume() from any other handler for the same stop, so a step is latched
    // for the duration of the dispatch and resume() cannot clear it.
    bool stepRequestedThisStop = false;
    // Every registration whose callback asked to step, re-invoked at the next
    // line. More than one handler may step on the same stop.
    std::vector<int> stepOnceCallbacks;
    // The callback currently being fired, so ctx.step() knows which
    // registration to re-invoke at the next line.
    int firingCallbackRef = LUA_NOREF;
    bool exitRequested = false;
    std::string exitMessage;
    // xdebug.interrupt on a thread that is not running: its callback runs on
    // the thread's own stack while it is suspended, where an exit() cannot
    // raise. It is raised when the thread next runs an instruction instead.
    bool deferExit = false;
    bool pendingExit = false;

    // Line watches fire once per line, not once per instruction on it.
    int lastLine = -1;
    Proto* lastProto = nullptr;
    Watch stepOnceWatch;
    // The line this thread last retried waiting watches at, so the retry does
    // not run a name search on every instruction (the count is the Registry's).
    int resolveLastLine = -1;

    // ctx.skip(): do not perform the call stopped on. Outranks resume.
    //
    // A step hook cannot move the program counter -- luau_callhook advances
    // savedpc before calling out and the VM never reads it back, which is also
    // why every stepped instruction is not already skipped -- so this works the
    // only way it can from here: by replacing the callee with a function that
    // does nothing. That covers a call stop, which is what skipping is for; a
    // non-call stop reports that it cannot be skipped rather than pretending.
    bool skipRequested = false;
    bool skipThisStop = false;
    int skipCalleeRegister = -1;
    // The argument registers of the call stopped on, so a callback that edits
    // ctx.args can have those edits reach the callee.
    //
    // A namecall's arguments are not one contiguous run: the hook fires before
    // NAMECALL executes, so R[A+1] does not hold the receiver yet and args[1]
    // has to be written back to the source register NAMECALL is about to copy
    // from. The extras are already in place above the callee. So args[1] is
    // tracked apart from the contiguous tail, and argFirstIndex says which
    // ctx.args index that tail begins at.
    int argRegisterBase = -1;
    int argRegisterCount = 0;
    int argFirstIndex = 1;
    int argSelfSlot = -1;

    // The method name from the NAMECALL that set up the CALL now executing.
    // Luau emits NAMECALL immediately followed by CALL, so obj:Method() is one
    // call whose name is only known at the first of the two instructions.
    std::string pendingNamecall;
    // A FASTCALL recorded but not yet reported. Luau's FASTCALL is a GUARDED
    // fast path: when the guard fails it bails into the GETIMPORT+CALL that
    // follows, and that CALL reports the same call again. Settled on the next
    // instruction, the way the env log settles its own.
    bool pendingFastcall = false;
    const Instruction* pendingFastcallResume = nullptr;
    const void* pendingFastcallCi = nullptr;
    std::string pendingFastcallPath;
    // A FASTCALL made to bail (forceFastcallBail): the environment whose
    // safeenv was cleared for that one instruction, and the CALL it bails into
    // -- by frame INDEX, as the call-frame array can move.
    LuaTable* bailEnv = nullptr;
    std::uint64_t bailEnvRetirements = 0;
    lua_State* bailThread = nullptr;
    std::ptrdiff_t bailCi = -1;
    const Instruction* bailCallPc = nullptr;
    // The frame whose forced call is running with its frames left out of the
    // guest's count (CUSTOM_LUAU_WORD_UNCOUNTED), until control is back in it.
    lua_State* uncountedThread = nullptr;
    std::ptrdiff_t uncountedCi = -1;
};

// *** A REGISTRATION IS NEVER REMOVED WHILE ITS THREAD'S LIST IS WALKED. ***
// (owner, 2026-10-13; D2) Dispatch walks a thread's registrations and fires
// each match's callback in the middle of the walk. xdebug.disconnect used to
// erase from the vector there and then: the walk stepped past the end of the
// shrunk vector and read a moved-from registration (a segfault in
// unordered_set::count on infyield and unknown-obfuscated setups whenever a
// `calls` monitor disconnected itself with another registered after it), and
// the one moved into the freed slot was skipped for that event. A connect
// there could also reallocate the vector under the walk. Every walk that can
// call out holds a WatchWalk: while one is open, disconnect only marks the
// registration dead and connect marks the new one arming (both not enabled);
// the last walk to close erases the dead and enables the arming, so a
// registration connected from a callback is live from the next event, as before.
// The list is every thread's (Registry), so the count is too: a callback on one
// thread that resumes guest code on another opens a second walk inside the
// first, and only the outermost closing settles.
void settleWatches(Registry& registry)
{
    registry.watchesChanged = false;
    for (auto it = registry.watches.begin(); it != registry.watches.end();)
    {
        if (it->dead)
        {
            it = registry.watches.erase(it);
            continue;
        }
        if (it->arming)
        {
            it->arming = false;
            it->enabled = true;
        }
        ++it;
    }
}

struct WatchWalk
{
    explicit WatchWalk(Registry& registry)
        : registry_(registry)
    {
        ++registry_.walking;
    }
    explicit WatchWalk(Session& session)
        : WatchWalk(*session.registry)
    {
    }
    ~WatchWalk()
    {
        if (--registry_.walking == 0 && registry_.watchesChanged)
            settleWatches(registry_);
    }
    WatchWalk(const WatchWalk&) = delete;
    WatchWalk& operator=(const WatchWalk&) = delete;

private:
    Registry& registry_;
};

// Read register `index` of the frame that is currently executing.
[[nodiscard]] const TValue* registerAt(lua_State* state, int index)
{
    const StkId base = state->base;
    if (index < 0 || base + index >= state->top)
        return nullptr;
    return base + index;
}

[[nodiscard]] Proto* currentProto(lua_State* state)
{
    if (state->ci == state->base_ci)
        return nullptr;
    const TValue* func = state->ci->func;
    if (!ttisfunction(func))
        return nullptr;
    Closure* closure = clvalue(func);
    return closure->isC ? nullptr : closure->l.p;
}

// The closure running the current frame, for restricting a registration to one
// function.
[[nodiscard]] const void* currentFunctionPointer(lua_State* state)
{
    if (state->ci == state->base_ci || !ttisfunction(state->ci->func))
        return nullptr;
    return clvalue(state->ci->func);
}

// The name a closure carries: a C function's registered debug name, or a Lua
// function's prototype name. This is the same name debug.info reports, which is
// the bare leaf ("create", not "table.create") on Roblox.
[[nodiscard]] const char* closureDebugName(const Closure* cl)
{
    if (!cl)
        return nullptr;
    if (cl->isC)
        return cl->c.debugname;
    return cl->l.p && cl->l.p->debugname ? getstr(cl->l.p->debugname) : nullptr;
}

// Whether the closure that is about to make a call belongs to the debugger
// environment rather than to the program being debugged.
//
// A call made *directly* by the debugger is the operator's own traffic and is
// not part of what the program touched, so it is not logged. A call made by a
// guest function that the debugger invoked is the program's, and is: by then the
// running closure is the guest's, not the debugger's. Relative to the callee
// this is the frame two levels up -- the callee has not been entered yet, so the
// caller is simply the frame running now.
[[nodiscard]] bool callerIsDebuggerEnv(lua_State* state, Session& session)
{
    // One callback environment for every thread (Registry), so a callback's own
    // code is recognised on a coroutine as surely as on the thread that set it up.
    const void* debuggerEnv = session.registry ? session.registry->callbackEnvPointer : nullptr;
    if (!debuggerEnv)
        return false;
    if (state->ci == state->base_ci || !ttisfunction(state->ci->func))
        return false;
    const Closure* cl = clvalue(state->ci->func);
    // A C closure carries the environment it was created with rather than the
    // caller's, so it cannot be attributed this way; only Lua closures are.
    if (!cl || cl->isC)
        return false;
    return static_cast<const void*>(cl->env) == debuggerEnv;
}

// Whether the code that called into here belongs to the debugger's own
// environment -- the setup script, or anything it installed.
//
// callerIsDebuggerEnv above asks about the TOP frame, which is never right for
// a C function: when writefile runs, the top frame is writefile itself and it
// is a C closure, so the answer was always false. A hook the setup script
// installs is reached as
//
//     writefile (C)  <-  the script's Lua closure  <-  newcclosure wrapper (C)
//
// so the question that matters is who the nearest LUA frame belongs to. That
// attributes a hook body to the operator even though it runs mid-guest, which
// is what separates "the debugger wrote this" from "the program did".
// *** THE DEBUGGER'S ENVIRONMENT NEEDS ITS OWN FUNCTION OBJECTS. ***
//
// hookfunction installs a hook by MUTATING THE TARGET CLOSURE IN PLACE --
// `target->c.f = &lCHookTrampoline` for a C function, `target->l.p =
// trampoline->l.p` for a Lua one. The hook therefore lives on the closure
// OBJECT, not on the name it was reached through.
//
// The callback environment used to be a SHALLOW snapshot: it copied references,
// so both environments named the SAME Closure. Hooking `loadstring` from the
// setup script mutated the object the guest calls, and -- far worse -- a hook
// the GUEST installed executed inside the debugger's own code. A program under
// inspection could intercept the thing inspecting it. It also cross-wired:
// hooking two different builtins made the debugger's `string.rep` answer with
// the guest's `tostring` hook, because the shared objects were being rewritten
// underneath both.
//
// So every function reachable from the debugger's environment is CLONED, and
// every library table holding those functions is copied, recursively. A clone
// keeps the same lua_CFunction, continuation, upvalues and prototype, so it
// behaves identically and `owner(state)` dispatch still resolves -- it is only
// a different object to mutate.
//
// The cost, stated plainly because the old comment here rejected this change
// for exactly this reason: cross-environment identity comparison stops holding.
// `xdebug.getfenv().print == print` is now FALSE. That is the right trade --
// isolation is what the debugger is for, and two environments that share
// mutable objects are not two environments. Identity equality across the
// boundary was arguably a tell in its own right.
//
// NOT copied, deliberately:
//   userdata   game, workspace, script and every Instance must remain the SAME
//              object, or the debugger would be observing a different tree from
//              the one running.
//   _G, shared guest state the operator wants to watch LIVE, not a frozen copy.
constexpr int kIsolationDepthLimit = 6;

// Every NATIVE (C) function the debugger environment owns, by closure identity.
//
// The clones made below are what make the debugger's `print` a different object
// from the guest's, and that difference is what secure_call needs: switching a
// call into the guest environment is meaningful only for a function that
// belongs to the guest. Asking to environment-switch the debugger's own native
// is a category error, and is reported as one rather than silently doing
// nothing.
//
// Identity is enough -- these objects live as long as the session, held by the
// callback environment table.
std::unordered_set<const void*> gDebuggerNativeFunctions;
// Each of those copies -> the guest's function it was copied from.
std::unordered_map<const void*, const void*> gDebuggerNativeOriginals;

void pushIsolatedFunction(lua_State* state, int index)
{
    index = lua_absindex(state, index);
    const Closure* source = static_cast<const Closure*>(lua_topointer(state, index));
    if (!source)
    {
        lua_pushvalue(state, index);
        return;
    }
    luaC_checkGC(state);
    luaC_threadbarrier(state);
    lua_checkstack(state, 2);
    if (!source->isC)
    {
        // Shares the prototype; a distinct closure is all that is needed --
        // with the SOURCE's environment, which lua_clonefunction does not keep.
        lua_clonefunction(state, index);
        lua_getfenv(state, index);
        lua_setfenv(state, -2);
        return;
    }
    Closure* clone = luaF_newCclosure(state, source->nupvalues, source->env);
    clone->c.f = source->c.f;
    clone->c.cont = source->c.cont;
    clone->c.debugname = source->c.debugname;
    for (int i = 0; i < source->nupvalues; ++i)
        setobj2n(state, &clone->c.upvals[i], &source->c.upvals[i]);
    setclvalue(state, state->top, clone);
    ++state->top;
    // Remember it as debugger-owned; secure_call refuses to environment-switch
    // one of these, because there is no other environment for it to belong to.
    gDebuggerNativeFunctions.insert(static_cast<const void*>(clone));
    gDebuggerNativeOriginals[static_cast<const void*>(clone)] = static_cast<const void*>(source);
}

// Pushes an isolated copy of the value at `index`. `seen` maps an original
// table to its copy so shared sub-tables stay shared inside the snapshot and a
// cycle terminates.
void pushIsolatedValue(lua_State* state, int index,
                       std::unordered_map<const void*, int>& seen, int depth)
{
    const int absolute = lua_absindex(state, index);
    const int type = lua_type(state, absolute);

    if (type == LUA_TFUNCTION)
    {
        pushIsolatedFunction(state, absolute);
        return;
    }
    if (type != LUA_TTABLE || depth >= kIsolationDepthLimit)
    {
        lua_pushvalue(state, absolute);
        return;
    }

    const void* identity = lua_topointer(state, absolute);
    if (const auto found = seen.find(identity); found != seen.end())
    {
        debuggerGetRef(state, found->second);
        return;
    }

    lua_checkstack(state, 6);
    lua_newtable(state);
    const int copy = lua_gettop(state);
    lua_pushvalue(state, copy);
    seen.emplace(identity, debuggerRef(state, -1));
    lua_pop(state, 1);

    lua_pushnil(state);
    while (lua_next(state, absolute) != 0)
    {
        // key at -2, value at -1
        pushIsolatedValue(state, -1, seen, depth + 1); // copy at -1
        lua_pushvalue(state, -3);                      // key
        lua_pushvalue(state, -2);                      // copied value
        lua_rawset(state, copy);
        lua_pop(state, 2); // the copy and the original value
    }

    // A library table's metatable is carried across as-is: it is what makes a
    // frozen table refuse writes, and dropping it would let the debugger mutate
    // something the guest cannot.
    if (lua_getmetatable(state, absolute))
        lua_setmetatable(state, copy);
    return;
}

[[nodiscard]] bool nearestLuaCallerIsDebuggerEnv(lua_State* state, Session& session)
{
    const void* debuggerEnv = session.registry ? session.registry->callbackEnvPointer : nullptr;
    if (!debuggerEnv)
        return false;
    for (CallInfo* frame = state->ci; frame > state->base_ci; --frame)
    {
        if (!ttisfunction(frame->func))
            continue;
        const Closure* closure = clvalue(frame->func);
        if (!closure || closure->isC)
            continue; // a C closure carries its own env, so it says nothing
        return static_cast<const void*>(closure->env) == debuggerEnv;
    }
    return false;
}

// Whether a global name belongs to the environment or to the program.
//
// Measured identically across --roblox local, --roblox server, --executor and
// --executor --no-sandbox: the environment seeds exactly _G, script and shared
// as raw keys of the thread's own globals table, and puts everything else --
// print, debug, writefile, every library -- behind the sandbox metatable. So a
// name that is raw and is not one of those three was assigned by the program.
//
// This is a raw read; it runs no metamethod and so cannot be observed by the
// program it is watching.
[[nodiscard]] bool isEnvironmentGlobal(lua_State* state, Session& session, const std::string& key)
{
    // An INTEGRATED global is one that already resolved to a value at T0 -- the
    // first instruction of the program -- before it defined, wrapped or deleted
    // anything. Everything that appears afterwards is the program's own state.
    // So the T0 snapshot is the whole answer and nothing else is consulted.
    //
    // In particular this does NOT ask whether the name is a raw key of the
    // thread's table. That happens to separate the two under a sandbox, but it
    // is the wrong question: a host is free to seed integrated names raw -- _G,
    // script and shared already are -- and those would be misreported as the
    // program's. Presence at T0 is the definition; raw-ness is an artifact of
    // one sandboxing strategy.
    if (!session.registry->envGlobalNamesCollected)
        return true; // nothing observed yet; do not silently drop reads
    if (session.registry->envGlobalNames.count(key) != 0)
        return true;

    // A miss is decisive only when the T0 set was complete. If the environment
    // resolves through an __index FUNCTION -- which is also how a lazy global
    // is born -- the set never could be complete, so fall back to asking where
    // the name lives: raw in the thread's own table means the program put it
    // there, and anything else reached it through the environment's chain.
    if (!session.registry->envChainUnenumerable)
        return false;
    lua_pushvalue(state, LUA_GLOBALSINDEX);
    lua_pushlstring(state, key.data(), key.size());
    lua_rawget(state, -2);
    const bool ownedByProgram = !lua_isnil(state, -1);
    lua_pop(state, 2);
    return !ownedByProgram;
}

// The operation name a connect("operation", ...) registration matches against,
// or nullptr for an instruction that performs no operation of interest. The K
// and RK variants fold into the same name as their register form.
[[nodiscard]] const char* opcodeOperationName(int opcode)
{
    switch (opcode)
    {
    case LOP_ADD: case LOP_ADDK: return "add";
    case LOP_SUB: case LOP_SUBK: case LOP_SUBRK: return "sub";
    case LOP_MUL: case LOP_MULK: return "mul";
    case LOP_DIV: case LOP_DIVK: case LOP_DIVRK: return "div";
    case LOP_MOD: case LOP_MODK: return "mod";
    case LOP_POW: case LOP_POWK: return "pow";
    case LOP_IDIV: return "idiv";
    case LOP_CONCAT: return "concat";
    case LOP_LENGTH: return "len";
    case LOP_MINUS: return "unm";
    case LOP_NOT: return "not";
    case LOP_AND: case LOP_ANDK: return "and";
    case LOP_OR: case LOP_ORK: return "or";
    case LOP_GETTABLE: case LOP_GETTABLEKS: case LOP_GETTABLEN: return "index";
    case LOP_SETTABLE: case LOP_SETTABLEKS: case LOP_SETTABLEN: return "newindex";
    case LOP_NAMECALL: return "namecall";
    // *** ALL FIFTEEN CONDITIONAL JUMPS, NOT THREE. ***
    //
    // Only JUMPIFEQ/LT/LE were mapped, and measuring the branch mix of a real
    // obfuscated payload showed how badly that skews an operation watch:
    //
    //     JUMPIFNOTLE  17,427   55% of all branches   was INVISIBLE
    //     JUMPIFNOT     4,517                         was INVISIBLE
    //     JUMPIFLE      1,938   the ONLY conditional the channel could see
    //     JUMPXEQKN       645                         was INVISIBLE
    //     JUMPIF          645                         was INVISIBLE
    //
    // So ~87% of conditional branches raised no operation, and an analysis
    // drawn from what the channel DID report was drawn from the wrong 13% --
    // the dominant opcode was the missing one.
    //
    // The negated forms get their OWN names rather than folding into eq/lt/le.
    // Folding was tried first and is worse for both parties: it silently
    // changes the counts every existing "eq"/"lt"/"le" registration sees, and
    // it denies a caller the ability to watch just the 55% opcode. Separate
    // names are purely additive -- nothing already registered changes.
    //
    // The four JUMPXEQK* forms compare a register against a CONSTANT of a
    // specific type; they share one name because the distinction is the
    // constant's type, not the operation.
    case LOP_JUMPIFEQ: return "eq";
    case LOP_JUMPIFLT: return "lt";
    case LOP_JUMPIFLE: return "le";
    case LOP_JUMPIF: return "if";
    case LOP_JUMPIFNOT: return "ifnot";
    case LOP_JUMPIFNOTEQ: return "noteq";
    case LOP_JUMPIFNOTLT: return "notlt";
    case LOP_JUMPIFNOTLE: return "notle";
    case LOP_JUMPXEQKNIL: case LOP_JUMPXEQKB:
    case LOP_JUMPXEQKN: case LOP_JUMPXEQKS: return "eqk";
    default: return nullptr;
    }
}

// The real line for an instruction, even when --spoof-lines has already
// rewritten the prototype's line table. The debugger is the one caller that
// must not be lied to; everything else still sees the spoofed value.
[[nodiscard]] int trueLine(Proto* proto, const Instruction* pc)
{
    if (!proto)
        return -1;
    const int index = pcRel(pc + 1, proto);
    if (vmCaptureLinesAreSpoofed())
    {
        const int original = vmCaptureOriginalLine(proto, index);
        if (original >= 0)
            return original;
    }
    return luaG_getline(proto, index);
}

// The real line and source of the frame `level` frames out from the innermost
// one, seeing through --spoof-lines / --spoof-source. Returns -1 / nullptr for a
// C frame or one that was never spoofed, so callers fall back to the VM.
[[nodiscard]] int trueLineForLevel(lua_State* state, int level)
{
    if (level < 0 || state->ci - level < state->base_ci)
        return -1;
    CallInfo* ci = state->ci - level;
    if (!ttisfunction(ci->func))
        return -1;
    Closure* closure = clvalue(ci->func);
    if (closure->isC || !closure->l.p)
        return -1;
    Proto* proto = closure->l.p;
    const int index = pcRel(ci->savedpc, proto);
    if (vmCaptureLinesAreSpoofed())
    {
        const int original = vmCaptureOriginalLine(proto, index);
        if (original >= 0)
            return original;
    }
    return luaG_getline(proto, index);
}

[[nodiscard]] const char* trueSourceForLevel(lua_State* state, int level)
{
    if (!vmCaptureLinesAreSpoofed() || level < 0 || state->ci - level < state->base_ci)
        return nullptr;
    CallInfo* ci = state->ci - level;
    if (!ttisfunction(ci->func))
        return nullptr;
    Closure* closure = clvalue(ci->func);
    if (closure->isC || !closure->l.p)
        return nullptr;
    const char* source = vmCaptureOriginalSource(closure->l.p);
    // Chunk names carry a leading '@' (file) or '=' (literal) that short_src
    // strips; match short_src so the two agree.
    return source && (*source == '@' || *source == '=') ? source + 1 : source;
}

// Constant `index` of the executing function, when it is a string.
[[nodiscard]] std::string constantString(Proto* proto, int index)
{
    if (!proto || index < 0 || index >= proto->sizek)
        return {};
    const TValue* value = &proto->k[index];
    if (!ttisstring(value))
        return {};
    const TString* text = tsvalue(value);
    return std::string(getstr(text), text->len);
}
} // namespace

struct Debugger::Impl
{
    lua_State* globalState = nullptr;
    CompileCallback compile;

    // Per-thread execution state. A thread that never touches the debugger
    // never gets an entry, which is also what keeps the step callback cheap
    // for it.
    std::unordered_map<lua_State*, Session> sessions;
    // The registrations -- every thread's, the same set (see Registry).
    Registry registry;

    // Every callback ever loaded, kept referenced for the life of the process
    // and deliberately never released. A callback's prototypes can still be
    // reachable from a hook it installed, and a callback that swaps itself out
    // is usually still on the stack doing so.
    std::vector<int> retainedCallbacks;

    // The callback named on the command line. Every new session starts with it.
    std::string initialCallbackPath;
    // The one-shot setup script: compiled once, executed once before the guest
    // runs. It calls xdebug.connect(...) to register handlers; it is not a
    // per-stop callback.
    int setupScriptRef = LUA_NOREF;
    bool setupComplete = false;

    bool elevated = false;
    void (*previousDebugStep)(lua_State*, lua_Debug*) = nullptr;
    void (*previousInterrupt)(lua_State*, int) = nullptr;

    // Set by fexit(). Unlike exit(), which unwinds one thread, this has to
    // reach every thread that is still willing to run.
    bool hardExit = false;
    std::string hardExitReason;

    // xdebug["end"](cb[, thread]): cb(ok, error, thread) when that thread ends.
    struct ThreadEndRegistration
    {
        lua_State* thread = nullptr;
        int threadRef = LUA_NOREF;
        int callbackRef = LUA_NOREF;
    };
    std::vector<ThreadEndRegistration> threadEndCallbacks;
    // xdebug.fend(cb): cb(ok, reason) once, when the whole run is about to be
    // torn down -- by fexit() or by running out of work.
    std::vector<int> fullEndCallbacks;
    bool fullEndFired = false;

    void invokeLifecycle(int callbackRef, const std::function<int(lua_State*)>& pushArguments);
    void fireThreadEnd(lua_State* thread, bool ok, const std::string& error);
    void pollThreadEnds(lua_State* running);
    void fireFullEnd(bool ok, const std::string& reason);

    static void onInterrupt(lua_State* state, int gc);
    void chainInterrupt(lua_State* state);

    Session& sessionFor(lua_State* state)
    {
        Session& session = sessions[state];
        session.registry = &registry;
        return session;
    }

    Session* existingSession(lua_State* state)
    {
        const auto found = sessions.find(state);
        return found == sessions.end() ? nullptr : &found->second;
    }

    [[nodiscard]] bool anyKind(Kind kind) const
    {
        for (const Watch& watch : registry.watches)
            if (watch.enabled && watch.kind == kind)
                return true;
        return false;
    }

    static bool needsStepping(const Session& session)
    {
        return session.registry && needsStepping(*session.registry);
    }

    static bool needsStepping(const Registry& registry)
    {
        for (const Watch& watch : registry.watches)
        {
            // an arming registration is live from the next event: it counts
            if (!watch.enabled && !watch.arming)
                continue;
            switch (watch.kind)
            {
            case Kind::ExecLine:
            case Kind::ExecInstruction:
            case Kind::Table:
            case Kind::Variable:
            case Kind::GlobalVar:
            case Kind::Operation:
            case Kind::Calls:
            case Kind::GlobalAccess:
                return true;
            // Buffers, Instances and error monitors are reported by their own
            // interception points and need no instruction decoding.
            case Kind::Buffer:
            case Kind::Instance:
            case Kind::Error:
            case Kind::Timer: // process-wide, kept in Impl::timers
            case Kind::Symbolic: // never a watch: the engine fires it
            case Kind::Interrupt: // never a watch: xdebug.interrupt fires it
                break;
            }
        }
        return false;
    }

    void enableStepping(lua_State* state, Session& session)
    {
        chainInterrupt(state);
        lua_Callbacks* callbacks = lua_callbacks(state);
        if (callbacks->debugstep != &Impl::onDebugStep)
        {
            previousDebugStep = callbacks->debugstep;
            callbacks->debugstep = &Impl::onDebugStep;
        }
        if (!session.steppingEnabled)
        {
            lua_singlestep(state, 1);
            session.steppingEnabled = true;
        }
    }

    static void onDebugStep(lua_State* state, lua_Debug* ar);

    void step(lua_State* state, Session& session);
    const char* environmentPathFor(lua_State* state, Session& session, int index);
    void runInit(lua_State* state, Session& session);
    // The callback is called as callback(context, event, <registration
    // params>), or -- with pushArguments -- callback(context, <what it pushes>).
    // readResult sees its first result (readResults all of them); a symbolic
    // engine's callback may run on a probe's path (evenSpeculating), which
    // nothing else reports from.
    void fire(lua_State* state, Session& session, Watch& watch, const char* event,
        const std::function<void(lua_State*, int)>& decorate,
        const std::function<int(lua_State*)>& pushArguments = {},
        const std::function<void(lua_State*)>& readResult = {}, bool evenSpeculating = false,
        const std::function<void(lua_State*, int, int)>& readResults = {});

    // Compile `source` into a callback closure for `session`, retained forever.
    bool loadCallback(lua_State* state, Session& session, std::string_view source,
        const char* chunkName, bool pending, std::string& error);
    void ensureCallbackEnv(lua_State* state, Session& session);
    void describeFailingInstruction(lua_State* state, int contextIndex);
    bool catchErrors = false;
    void seedSession(lua_State* state, Session& session);

    // connect("timer", cb, "clock"|"count", amount). Process-wide rather than
    // per thread: a timer exists to stop a run that will not stop by itself,
    // and that has to work on whichever thread is spinning. Checked after
    // every other event for the instruction has been delivered.
    struct TimerRegistration
    {
        int id = 0;
        int callbackRef = LUA_NOREF;
        bool clock = false;
        double amount = 0; // milliseconds, or guest instructions
        std::chrono::steady_clock::time_point last{};
        std::uint64_t counted = 0; // guest instructions since the last firing
        int hits = 0;
    };
    std::vector<TimerRegistration> timers;
    int nextTimerId = 1 << 24; // apart from the per-session registration ids
    void checkTimers(lua_State* state, Session& session);

    // xdebug.fire_signal(signal, ...): each a ref to {[0] = n, signal, ...},
    // handed to the scheduler once the stop that asked has handed the thread
    // back to the guest.
    std::vector<int> pendingFires;
    void flushFiredSignals(lua_State* state);

    // xdebug.interrupt(thread | nil, cb): delivered at the same point.
    struct InterruptRequest
    {
        int id = 0;
        int threadRef = LUA_NOREF; // the thread; LUA_NOREF: every thread
        int callbackRef = LUA_NOREF;
    };
    std::vector<InterruptRequest> pendingInterrupts;
    int nextInterruptId = 1;
    void deliverInterrupts(lua_State* state);
    void interruptThread(lua_State* state, lua_State* thread, const InterruptRequest& request);
    // What is queued for the end of the step.
    [[nodiscard]] bool deferredWork() const { return !pendingFires.empty() || !pendingInterrupts.empty(); }
    void flushDeferred(lua_State* state);
};

// ---------------------------------------------------------- context plumbing

namespace
{
// `context` is read/write: assigning through it reaches into the interrupted
// thread. Each record carries the coordinates it was read from, and one shared
// __newindex per category performs the store.
constexpr const char* kLocalRecordMeta = "CustomLuau.Debugger.LocalRecord";
constexpr const char* kUpvalueRecordMeta = "CustomLuau.Debugger.UpvalueRecord";
constexpr const char* kRegisterRecordMeta = "CustomLuau.Debugger.RegisterRecord";
constexpr const char* kContextMeta = "CustomLuau.Debugger.Context";

Debugger::Impl* activeImpl()
{
    Debugger* debugger = Debugger::active();
    return debugger ? debugger->implForCallbacks() : nullptr;
}

// The stops whose handlers are still running, innermost last. Every record --
// a local, an upvalue, a register -- and the context itself carry the stop
// they were built for (__stop). While that stop is open a record's `value` is
// read from the frame, so a write through one view shows in every other: a
// local and the register it lives in are one slot, and so are a write stop's
// `value` and its source register. A write reaches the stopped thread's frame
// whichever thread the handler writes from. Once the stop has returned its
// frame is gone, or another call's: a record keeps the value it last read or
// wrote, and writing it changes only the record.
struct OpenStop
{
    int serial = 0;
    lua_State* thread = nullptr;
};
std::vector<OpenStop> gOpenStops;
int gStopSerial = 0;

class OpenStopScope
{
public:
    explicit OpenStopScope(lua_State* thread)
        : serial(++gStopSerial)
        , size_(gOpenStops.size())
    {
        gOpenStops.push_back({serial, thread});
    }
    ~OpenStopScope()
    {
        close();
    }
    OpenStopScope(const OpenStopScope&) = delete;
    OpenStopScope& operator=(const OpenStopScope&) = delete;
    void close()
    {
        if (gOpenStops.size() > size_)
            gOpenStops.resize(size_);
    }
    const int serial;

private:
    const std::size_t size_;
};

// The stopped thread and frame depth of a record whose stop is still open, or
// null.
lua_State* openStopOf(lua_State* state, int record, int* depth)
{
    const int top = lua_gettop(state);
    lua_rawgetfield(state, record, "__stop");
    lua_rawgetfield(state, record, "depth");
    const bool numbers = lua_isnumber(state, -2) && lua_isnumber(state, -1);
    const int serial = numbers ? static_cast<int>(lua_tointeger(state, -2)) : 0;
    *depth = numbers ? static_cast<int>(lua_tointeger(state, -1)) : -1;
    lua_settop(state, top);
    if (!numbers || *depth < 0)
        return nullptr;
    for (auto stop = gOpenStops.rbegin(); stop != gOpenStops.rend(); ++stop)
    {
        if (stop->serial != serial)
            continue;
        lua_State* thread = stop->thread;
        return thread->base_ci + *depth <= thread->ci ? thread : nullptr;
    }
    return nullptr;
}

// The register a record stands for, while its stop is open: a local's or a
// register's `register`, a write stop's `__valueregister`. Null once the stop
// has returned, for a record with no register (an upvalue), or when the frame
// has no such register.
TValue* openSlot(lua_State* state, int record, lua_State** thread)
{
    int depth = -1;
    lua_State* owner = openStopOf(state, record, &depth);
    if (!owner)
        return nullptr;
    lua_rawgetfield(state, record, "register");
    if (lua_isnil(state, -1))
    {
        lua_pop(state, 1);
        lua_rawgetfield(state, record, "__valueregister");
    }
    const int slot = lua_isnumber(state, -1) ? static_cast<int>(lua_tointeger(state, -1)) : -1;
    lua_pop(state, 1);
    CallInfo* ci = owner->base_ci + depth;
    if (slot < 0 || !ttisfunction(ci->func) || clvalue(ci->func)->isC || slot >= clvalue(ci->func)->l.p->maxstacksize)
        return nullptr;
    if (thread)
        *thread = owner;
    return ci->base + slot;
}

// `value` is deliberately not a raw key on any of these tables: Lua only calls
// __newindex for a key that is absent, so storing it raw would make every
// write-through silently do nothing. It lives under __value and is served by
// this __index instead -- from the frame while the stop is open.
int lValueProxyIndex(lua_State* state)
{
    const char* key = lua_tostring(state, 2);
    if (!key || std::strcmp(key, "value") != 0)
    {
        lua_pushnil(state);
        return 1;
    }
    if (const TValue* slot = openSlot(state, 1, nullptr))
    {
        lua_checkstack(state, 2);
        luaC_threadbarrier(state);
        setobj2s(state, state->top, slot);
        state->top++;
        // what the record reads once its stop has returned
        lua_pushvalue(state, -1);
        lua_rawsetfield(state, 1, "__value");
        return 1;
    }
    lua_rawgetfield(state, 1, "__value");
    return 1;
}

// A local, a register, and a write stop's `value` are each one register of
// the stopped frame, written directly while the stop is open.
int lSlotNewIndex(lua_State* state)
{
    const char* key = lua_tostring(state, 2);
    if (key && std::strcmp(key, "value") == 0)
    {
        lua_State* owner = nullptr;
        if (TValue* slot = openSlot(state, 1, &owner))
        {
            luaC_threadbarrier(owner);
            setobj(owner, slot, state->base + 2);
        }
        lua_pushvalue(state, 3);
        lua_rawsetfield(state, 1, "__value");
        return 0;
    }
    lua_pushvalue(state, 2);
    lua_pushvalue(state, 3);
    lua_rawset(state, 1);
    return 0;
}

int lUpvalueRecordNewIndex(lua_State* state)
{
    const char* key = lua_tostring(state, 2);
    if (key && std::strcmp(key, "value") == 0)
    {
        int depth = -1;
        lua_rawgetfield(state, 1, "index");
        const int index = lua_isnumber(state, -1) ? static_cast<int>(lua_tointeger(state, -1)) : 0;
        lua_pop(state, 1);
        if (lua_State* owner = openStopOf(state, 1, &depth); owner && index > 0)
        {
            CallInfo* ci = owner->base_ci + depth;
            if (ttisfunction(ci->func))
            {
                lua_checkstack(state, 2);
                luaC_threadbarrier(state);
                setobj2s(state, state->top, ci->func);
                state->top++;
                lua_pushvalue(state, 3);
                lua_setupvalue(state, -2, index);
                lua_pop(state, 1);
            }
        }
        lua_pushvalue(state, 3);
        lua_rawsetfield(state, 1, "__value");
        return 0;
    }
    lua_pushvalue(state, 2);
    lua_pushvalue(state, 3);
    lua_rawset(state, 1);
    return 0;
}

// Kept in the debugger's private ref store, NOT under their names in the
// registry: four new registry keys appeared the first time a callback ran, and
// growing the registry (a guest-category table) to hold them cost the guest's
// heap 800 bytes that collectgarbage("count") could see.
void pushRecordMetatable(lua_State* state, const char* key, lua_CFunction newIndex)
{
    static std::map<std::pair<const void*, std::string>, int> refs;
    const auto slot = std::make_pair(static_cast<const void*>(state->global), std::string(key));
    const auto found = refs.find(slot);
    if (found != refs.end())
    {
        if (debuggerGetRef(state, found->second) == LUA_TTABLE)
            return;
        lua_pop(state, 1);
    }
    DebuggerAllocationScope allocation(state);
    lua_createtable(state, 0, 2);
    lua_pushcfunction(state, newIndex, key);
    lua_setfield(state, -2, "__newindex");
    lua_pushcfunction(state, &lValueProxyIndex, "value.__index");
    lua_setfield(state, -2, "__index");
    refs[slot] = debuggerRef(state, -1);
}

void pushFrames(lua_State* state, int startLevel)
{
    lua_newtable(state);
    int written = 0;
    for (int level = startLevel; level < 200; ++level)
    {
        lua_Debug info{};
        if (lua_getinfo(state, level, "sln", &info) == 0)
            break;
        lua_createtable(state, 0, 5);
        lua_pushinteger(state, level);
        lua_setfield(state, -2, "level");
        if (const char* trueSource = trueSourceForLevel(state, level))
            lua_pushstring(state, trueSource);
        else
            lua_pushstring(state, info.short_src ? info.short_src : "");
        lua_setfield(state, -2, "source");
        const int frameLine = trueLineForLevel(state, level);
        lua_pushinteger(state, frameLine >= 0 ? frameLine : info.currentline);
        lua_setfield(state, -2, "line");
        lua_pushstring(state, info.name ? info.name : "");
        lua_setfield(state, -2, "name");
        lua_pushstring(state, info.what ? info.what : "");
        lua_setfield(state, -2, "what");
        lua_rawseti(state, -2, ++written);
    }
}

// A Lua frame's prototype, and the pc lua_getlocal reads its locals at. Null
// for a C frame.
Proto* frameProto(CallInfo* ci, int* pc)
{
    if (!ttisfunction(ci->func) || clvalue(ci->func)->isC || !clvalue(ci->func)->l.p)
        return nullptr;
    Proto* proto = clvalue(ci->func)->l.p;
    *pc = pcRel(ci->savedpc, proto);
    return proto;
}

// Named locals of one frame, each with the register it lives in. Assigning a
// record's `value` writes the local.
//
// *** A LOCAL'S NUMBER IS NOT ITS REGISTER, NOR ITS DECLARATION ORDER. ***
// lua_getlocal numbers the locals active at the pc in the order the compiler
// listed them, which is the order their scopes END: inside `do local z ... end`
// z is local 1 and the function's first parameter local 2, while z lives in R4.
// Code is written in locals and an instruction names registers, so each local
// says its register (`registers[register + 1]` is the same slot) and each
// register the local it holds.
void pushLocals(lua_State* state, int level, int stop)
{
    lua_newtable(state);
    int pc = 0;
    Proto* proto = level >= 0 && state->ci - level >= state->base_ci ? frameProto(state->ci - level, &pc) : nullptr;
    int written = 0;
    for (int index = 1; index <= 255; ++index)
    {
        const char* name = lua_getlocal(state, level, index);
        if (!name)
            break;
        lua_createtable(state, 0, 8);
        // the same lookup lua_getlocal made, for the register it read
        if (const LocVar* variable = proto ? luaF_getlocal(proto, index, pc) : nullptr)
        {
            lua_pushinteger(state, variable->reg);
            lua_setfield(state, -2, "register");
        }
        lua_pushinteger(state, stop);
        lua_setfield(state, -2, "__stop");
        lua_pushinteger(state, index);
        lua_setfield(state, -2, "index");
        lua_pushinteger(state, level);
        lua_setfield(state, -2, "level");
        // Absolute, so it survives the frames the callback itself pushes.
        lua_pushinteger(state, static_cast<int>(state->ci - state->base_ci) - level);
        lua_setfield(state, -2, "depth");
        lua_pushstring(state, name);
        lua_setfield(state, -2, "name");
        lua_pushvalue(state, -2);
        lua_setfield(state, -2, "__value");
        lua_pushboolean(state, 1);
        lua_setfield(state, -2, "live");
        pushRecordMetatable(state, kLocalRecordMeta, &lSlotNewIndex);
        lua_setmetatable(state, -2);
        lua_remove(state, -2);
        lua_rawseti(state, -2, ++written);
    }
}

// `level` is counted from the stopped frame, the same numbering context.frames
// and context.locals use -- not from this C function, whose own depth depends on
// how the callback was reached.
int stoppedRelativeLevel(lua_State* state, int requested)
{
    const int stoppedDepth = static_cast<int>(lua_tointeger(state, lua_upvalueindex(1)));
    const int current = static_cast<int>(state->ci - state->base_ci);
    return current - stoppedDepth + requested;
}

// A function may be given instead of a level -- the innermost live frame running
// it. Returns a level counted from this C function, ready for lua_getlocal, or
// -1 when the function is not on the stack.
int contextFrameLevel(lua_State* state, int index)
{
    if (!lua_isfunction(state, index))
        return stoppedRelativeLevel(state, static_cast<int>(luaL_optinteger(state, index, 0)));

    const void* target = lua_topointer(state, index);
    for (int level = 0; state->ci - level >= state->base_ci; ++level)
    {
        CallInfo* ci = state->ci - level;
        if (ttisfunction(ci->func) && static_cast<const void*>(clvalue(ci->func)) == target)
            return level;
    }
    return -1;
}

// A function that is not running has no frame, but its prototype still carries
// the names it declares. Same answer debug.getlocals gives, so the two agree.
void pushDeclaredLocals(lua_State* state, int functionIndex)
{
    Proto* proto = nullptr;
    if (lua_isfunction(state, functionIndex) && !lua_iscfunction(state, functionIndex))
    {
        const Closure* closure = static_cast<const Closure*>(lua_topointer(state, functionIndex));
        if (closure && !closure->isC)
            proto = closure->l.p;
    }

    lua_createtable(state, proto ? proto->sizelocvars : 0, 0);
    if (!proto)
        return;
    int written = 0;
    for (int index = 0; index < proto->sizelocvars; ++index)
    {
        const LocVar& variable = proto->locvars[index];
        if (!variable.varname)
            continue;
        lua_createtable(state, 0, 4);
        lua_pushinteger(state, ++written);
        lua_setfield(state, -2, "index");
        lua_pushlstring(state, getstr(variable.varname), variable.varname->len);
        lua_setfield(state, -2, "name");
        // No `value`: there is no frame to read one from.
        lua_pushboolean(state, 0);
        lua_setfield(state, -2, "live");
        lua_pushinteger(state, variable.reg);
        lua_setfield(state, -2, "register");
        lua_rawseti(state, -2, written);
    }
}

int lContextGetLocals(lua_State* state)
{
    const int level = contextFrameLevel(state, 1);
    if (level < 0)
    {
        pushDeclaredLocals(state, 1);
        return 1;
    }
    pushLocals(state, level, static_cast<int>(lua_tointeger(state, lua_upvalueindex(2))));
    return 1;
}

int lContextSetLocal(lua_State* state)
{
    const int level = contextFrameLevel(state, 1);
    const int index = luaL_checkinteger(state, 2);
    luaL_checkany(state, 3);
    if (level < 0)
    {
        lua_pushboolean(state, 0);
        return 1;
    }
    lua_pushvalue(state, 3);
    const char* name = lua_setlocal(state, level, index);
    lua_pushboolean(state, name != nullptr);
    return 1;
}

void pushUpvalues(lua_State* state, int level, int stop)
{
    lua_newtable(state);
    lua_Debug info{};
    if (lua_getinfo(state, level, "f", &info) == 0)
        return;
    const int functionIndex = lua_gettop(state);
    int written = 0;
    for (int index = 1; index <= 255; ++index)
    {
        const char* name = lua_getupvalue(state, functionIndex, index);
        if (!name)
            break;
        lua_createtable(state, 0, 5);
        lua_pushinteger(state, index);
        lua_setfield(state, -2, "index");
        lua_pushinteger(state, level);
        lua_setfield(state, -2, "level");
        lua_pushinteger(state, static_cast<int>(state->ci - state->base_ci) - level);
        lua_setfield(state, -2, "depth");
        lua_pushstring(state, *name ? name : "");
        lua_setfield(state, -2, "name");
        lua_pushinteger(state, stop);
        lua_setfield(state, -2, "__stop");
        lua_pushvalue(state, -2);
        lua_setfield(state, -2, "__value");
        pushRecordMetatable(state, kUpvalueRecordMeta, &lUpvalueRecordNewIndex);
        lua_setmetatable(state, -2);
        lua_remove(state, -2);
        lua_rawseti(state, -3, ++written);
    }
    lua_remove(state, functionIndex);
}

void pushRegisters(lua_State* state, int level, int stop)
{
    lua_newtable(state);
    if (level < 0 || state->ci - level < state->base_ci)
        return;
    CallInfo* ci = state->ci - level;
    int pc = 0;
    Proto* proto = frameProto(ci, &pc);
    // A Lua frame's registers are its prototype's maxstacksize. A step hook
    // sets the frame's top LUA_MINSTACK past the stack's (29 slots for a
    // function of 7 registers), and the slots above the frame's held whatever
    // was last there -- the handler's own strings from earlier stops among
    // them -- so they are not the frame's and are not listed.
    int count = static_cast<int>(ci->top - ci->base);
    if (proto)
        count = std::min(count, static_cast<int>(proto->maxstacksize));
    else if (level > 0)
        count = std::min(count, static_cast<int>((ci + 1)->func - ci->base));

    // The local each register holds at the frame's pc, numbered as
    // lua_getlocal and context.locals number them.
    std::vector<std::pair<int, const LocVar*>> holder(std::max(count, 0), {0, nullptr});
    if (proto)
    {
        int number = 0;
        for (int index = 0; index < proto->sizelocvars; ++index)
        {
            const LocVar& variable = proto->locvars[index];
            if (pc < variable.startpc || pc >= variable.endpc)
                continue;
            ++number;
            if (variable.reg < count)
                holder[variable.reg] = {number, &variable};
        }
    }

    for (int index = 0; index < count; ++index)
    {
        lua_createtable(state, 0, 8);
        lua_pushinteger(state, index + 1);
        lua_setfield(state, -2, "index");
        lua_pushinteger(state, index);
        lua_setfield(state, -2, "register");
        lua_pushinteger(state, level);
        lua_setfield(state, -2, "level");
        lua_pushinteger(state, static_cast<int>(state->ci - state->base_ci) - level);
        lua_setfield(state, -2, "depth");
        lua_pushinteger(state, stop);
        lua_setfield(state, -2, "__stop");
        if (const LocVar* variable = holder[index].second; variable && variable->varname)
        {
            lua_pushlstring(state, getstr(variable->varname), variable->varname->len);
            lua_setfield(state, -2, "name");
            lua_pushinteger(state, holder[index].first);
            lua_setfield(state, -2, "localindex");
        }
        lua_checkstack(state, 1);
        setobj2s(state, state->top, ci->base + index);
        state->top++;
        lua_setfield(state, -2, "__value");
        pushRecordMetatable(state, kRegisterRecordMeta, &lSlotNewIndex);
        lua_setmetatable(state, -2);
        lua_rawseti(state, -2, index + 1);
    }
}

// --------------------------------------------------- callback control globals

int lResume(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    Session* session = impl ? impl->existingSession(state) : nullptr;
    if (!session)
        return 0;
    if (session->pendingReportRef != LUA_NOREF)
    {
        debuggerUnref(state, session->pendingReportRef);
        session->pendingReportRef = LUA_NOREF;
    }
    if (!lua_isnoneornil(state, 1))
    {
        lua_pushvalue(state, 1);
        session->pendingReportRef = debuggerRef(state, -1);
        lua_pop(state, 1);
    }
    // A step requested by any handler for this same stop outranks this resume:
    // all handlers for one interrupt run, and step wins over resume. skip()
    // ranks above resume the same way, and is latched on the session.
    if (!session->stepRequestedThisStop)
        session->stepOnce = false;
    return 0;
}

// The stand-in for a call a handler skipped: it accepts anything and returns
// nothing, which is what the call site sees when the call does not happen.
int lSkippedCall(lua_State* state)
{
    (void)state;
    return 0;
}

// skip() -- continue without executing the call the callback stopped on.
//
// Ranks above resume(): a stop that any handler asked to skip is skipped, even
// if another handler resumed. Like resume/step it does not return early from
// the callback; the decision is applied once every handler has run.
int lSkip(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    Session* session = impl ? impl->existingSession(state) : nullptr;
    if (!session)
        return 0;
    if (session->skipCalleeRegister < 0)
        luaL_error(state,
            "xdebug skip: only a call stop can be skipped -- the VM reloads no "
            "program counter from a step hook, so a non-call instruction cannot "
            "be stepped over");
    session->skipRequested = true;
    session->skipThisStop = true;
    lResume(state);
    return 0;
}

int lStepControl(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    Session* session = impl ? impl->existingSession(state) : nullptr;
    if (session)
        session->stepRequestedThisStop = true;
    lResume(state);
    if (session)
    {
        session->stepOnce = true;
        // Re-invoke the registration whose callback asked to step. Several
        // handlers may step on the same stop; each is re-invoked once.
        const int callback = session->firingCallbackRef;
        if (callback != LUA_NOREF
            && std::find(session->stepOnceCallbacks.begin(), session->stepOnceCallbacks.end(),
                   callback)
                == session->stepOnceCallbacks.end())
            session->stepOnceCallbacks.push_back(callback);
        impl->enableStepping(state, *session);
    }
    return 0;
}

int lExit(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    Session* session = impl ? impl->existingSession(state) : nullptr;
    if (!session)
        return 0;
    std::size_t length = 0;
    const char* text = lua_isstring(state, 1) ? lua_tolstring(state, 1, &length) : nullptr;
    session->exitMessage.assign(text ? text : "", text ? length : 0);
    session->exitRequested = true;
    return 0;
}

// fexit(reason) -- stop the entire run, not just this thread. exit() raises on
// the thread that called it, which is enough for the main script but leaves the
// rest of a program running when a coroutine calls it.
int lFullExit(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    if (!impl)
        return 0;
    std::size_t length = 0;
    const char* text = lua_isstring(state, 1) ? lua_tolstring(state, 1, &length) : nullptr;
    impl->hardExitReason.assign(text ? text : "debugger requested a full exit",
        text ? length : std::strlen("debugger requested a full exit"));
    impl->hardExit = true;

    // Nothing else runs while this callback does, so every other thread is
    // already parked where it stood: xdebug.fend handlers get their last look
    // at the run here, before it is torn down.
    impl->fireFullEnd(false, impl->hardExitReason);

    // Every other thread is stopped by the interrupt and step hooks; this one is
    // already here, so unwind it directly once the callback returns.
    if (Session* session = impl->existingSession(state))
    {
        session->exitMessage = impl->hardExitReason;
        session->exitRequested = true;
    }
    return 0;
}

// xdebug["end"](cb[, thread]) -- also xdebug.onend, since `end` is a keyword
// and xdebug.end does not parse. cb(ok, error, thread) runs once when the
// thread ends: it returned, it raised, or the run ended with it unfinished.
// Without a thread argument it is the thread that called, which for the setup
// script is the program's own main thread.
int lThreadEnd(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    if (!impl)
        return 0;
    luaL_checktype(state, 1, LUA_TFUNCTION);
    lua_State* thread = state;
    if (!lua_isnoneornil(state, 2))
    {
        luaL_checktype(state, 2, LUA_TTHREAD);
        thread = lua_tothread(state, 2);
    }
    DebuggerAllocationScope allocation(state);
    Debugger::Impl::ThreadEndRegistration registration;
    registration.thread = thread;
    if (thread == state)
        lua_pushthread(state);
    else
        lua_pushvalue(state, 2);
    registration.threadRef = debuggerRef(state, -1);
    lua_pop(state, 1);
    lua_pushvalue(state, 1);
    registration.callbackRef = debuggerRef(state, -1);
    lua_pop(state, 1);
    impl->threadEndCallbacks.push_back(registration);
    return 0;
}

// xdebug.fend(cb) -- cb(ok, reason) once, as the whole run is about to end:
// inside fexit(), with every thread parked, or after the last thread finished.
// The place to turn what was collected into output, e.g.
// writefile("out.lua", symbolic.decompile()).
int lFullEnd(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    if (!impl)
        return 0;
    luaL_checktype(state, 1, LUA_TFUNCTION);
    DebuggerAllocationScope allocation(state);
    lua_pushvalue(state, 1);
    impl->fullEndCallbacks.push_back(debuggerRef(state, -1));
    lua_pop(state, 1);
    return 0;
}

} // namespace

// ------------------------------------------------------------ callback setup

void Debugger::Impl::ensureCallbackEnv(lua_State* state, Session& session)
{
    if (session.registry->callbackEnvRef != LUA_NOREF)
        return;

    lua_newtable(state);

    // The debugger gets its own environment rather than a view onto the
    // debugged script's. Chaining __index straight to the live globals would
    // mean a script that replaced `print`, or cleared a library, changed what
    // the debugger sees -- and a build that suspects it is being watched can do
    // exactly that. What is captured here is a snapshot of the environment as
    // it stood when this session started.
    //
    // The snapshot is shallow: the tables it names are the same objects, so a
    // script mutating `string` in place is still visible. Copying deeply would
    // break identity comparisons against everything else in the host.
    lua_newtable(state);
    const int base = lua_gettop(state);

    // A sandboxed thread's own globals table holds only a few keys -- script,
    // shared, _G -- and reaches everything else, xdebug included, through its
    // metatable's __index. Copying raw pairs out of LUA_GLOBALSINDEX would
    // therefore snapshot almost nothing, so the __index chain is flattened
    // here: furthest table copied first, so nearer ones shadow it the way a
    // lookup would.
    std::vector<int> chain;
    lua_pushvalue(state, LUA_GLOBALSINDEX);
    for (int guard = 0; guard < 8 && lua_istable(state, -1); ++guard)
    {
        chain.push_back(lua_gettop(state));
        if (lua_getmetatable(state, -1) == 0)
            break;
        lua_getfield(state, -1, "__index");
        lua_remove(state, -2); // the metatable
        if (!lua_istable(state, -1))
        {
            lua_pop(state, 1);
            break;
        }
    }

    for (auto entry = chain.rbegin(); entry != chain.rend(); ++entry)
    {
        lua_pushnil(state);
        while (lua_next(state, *entry) != 0)
        {
            lua_pushvalue(state, -2);
            lua_pushvalue(state, -2);
            lua_rawset(state, base);
            lua_pop(state, 1);
        }
    }
    lua_settop(state, base);

    // Under --roblox --debugger the guest environment deliberately excludes the
    // executor surface, but the debugger's own environment is a separate table
    // and nothing it holds reaches the guest -- so the full surface is merged in
    // here, giving a callback the same tools in both modes.
    lua_getfield(state, LUA_REGISTRYINDEX, "__customluau_executor_genv");
    if (lua_istable(state, -1))
    {
        const int executorHalf = lua_gettop(state);
        lua_pushnil(state);
        while (lua_next(state, executorHalf) != 0)
        {
            lua_pushvalue(state, -2);
            lua_pushvalue(state, -2);
            lua_rawset(state, base);
            lua_pop(state, 1);

    // Members the executor took back out of shared tables (debug.getproto and
    // friends). The snapshot gets its own copy of each such table with them
    // restored, so a callback has the full surface while the guest's table stays
    // clean.
    lua_getfield(state, LUA_REGISTRYINDEX, "__customluau_executor_members");
    if (lua_istable(state, -1))
    {
        const int members = lua_gettop(state);
        lua_pushnil(state);
        while (lua_next(state, members) != 0)
        {
            const int bucket = lua_gettop(state);
            lua_newtable(state);
            const int merged = lua_gettop(state);
            lua_pushvalue(state, -3); // the table's name
            lua_rawget(state, base);
            if (lua_istable(state, -1))
            {
                const int original = lua_gettop(state);
                lua_pushnil(state);
                while (lua_next(state, original) != 0)
                {
                    lua_pushvalue(state, -2);
                    lua_pushvalue(state, -2);
                    lua_rawset(state, merged);
                    lua_pop(state, 1);
                }
            }
            lua_pop(state, 1);
            lua_pushnil(state);
            while (lua_next(state, bucket) != 0)
            {
                lua_pushvalue(state, -2);
                lua_pushvalue(state, -2);
                lua_rawset(state, merged);
                lua_pop(state, 1);
            }
            lua_pushvalue(state, -3); // name
            lua_pushvalue(state, merged);
            lua_rawset(state, base);
            lua_settop(state, bucket);
            lua_pop(state, 1);
        }
    }
    lua_pop(state, 1);
        }
    }
    lua_pop(state, 1);

    // *** ISOLATE. *** Everything gathered above is still the GUEST's objects.
    // Replace each with a clone so a hook installed on either side cannot reach
    // the other -- see pushIsolatedValue for why this has to be deep rather
    // than a top-level copy: `string.rep` lives inside the shared `string`
    // table, so leaving the table shared would leave the hook target shared.
    //
    // Done BEFORE xdebug is inserted: the debugger's own API is already
    // debugger-owned and must stay the object the rest of the engine holds.
    {
        std::unordered_map<const void*, int> seen;
        std::vector<std::string> names;
        lua_pushnil(state);
        while (lua_next(state, base) != 0)
        {
            if (lua_type(state, -2) == LUA_TSTRING)
                names.emplace_back(lua_tostring(state, -2));
            lua_pop(state, 1);
        }
        for (const std::string& name : names)
        {
            // Guest state the operator watches live, and the script identity,
            // stay shared on purpose.
            if (name == "_G" || name == "shared" || name == "script" || name == "_ENV")
                continue;
            lua_getfield(state, base, name.c_str());
            const int type = lua_type(state, -1);
            if (type != LUA_TFUNCTION && type != LUA_TTABLE)
            {
                lua_pop(state, 1);
                continue;
            }
            pushIsolatedValue(state, -1, seen, 0);
            lua_setfield(state, base, name.c_str());
            lua_pop(state, 1); // the original
        }
        for (const auto& [ignored, reference] : seen)
            debuggerUnref(state, reference);
    }

    // *** xdebug GOES IN HERE, AND ONLY HERE. *** It is not a guest global any
    // more (see kDebuggerApiRegistryKey), so the snapshot above cannot have
    // picked it up -- the flattened chain it copies is the GUEST's, which no
    // longer contains it. Putting it into the callback environment explicitly
    // is what keeps the debugger's own API reachable from setup scripts and
    // callbacks while leaving it unreachable from the program being debugged.
    lua_getfield(state, LUA_REGISTRYINDEX, kDebuggerApiRegistryKey);
    if (lua_istable(state, -1))
        lua_setfield(state, base, "xdebug");
    else
        lua_pop(state, 1);
    // The symbolic accelerator, for the same reason and in the same way.
    symbolic::pushApi(state);
    if (lua_istable(state, -1))
        lua_setfield(state, base, "symbolic");
    else
        lua_pop(state, 1);

    lua_newtable(state);
    lua_pushvalue(state, base);
    lua_setfield(state, -2, "__index");
    lua_setmetatable(state, -3);
    lua_pop(state, 1); // the base table; the metatable holds it now

    // Control flow (resume/step/exit/fexit) lives on the ctx handed to each
    // callback, not as globals here, so it is only in scope where it means
    // something -- inside a firing callback.

    // One environment for the whole run, every thread's callbacks included
    // (Registry): its pointer is what recognises the debugger's own code.
    session.registry->callbackEnvPointer = lua_topointer(state, -1);
    session.registry->callbackEnvRef = debuggerRef(state, -1);
    lua_pop(state, 1);
}

bool Debugger::Impl::loadCallback(lua_State* state, Session& session, std::string_view source,
    const char* chunkName, bool pending, std::string& error)
{
    // The setup chunk's prototypes are allocated here: everything compiled from
    // it -- hook bodies included -- is the debugger's, wherever it later runs.
    DebuggerAllocationScope allocation(state);
    ensureCallbackEnv(state, session);

    const std::string bytecode = compile(source);
    if (luau_load(state, chunkName, bytecode.data(), bytecode.size(), 0) != LUA_OK)
    {
        const char* message = lua_tostring(state, -1);
        error = message ? message : "debugger callback failed to compile";
        lua_pop(state, 1);
        return false;
    }

    debuggerGetRef(state, session.registry->callbackEnvRef);
    lua_setfenv(state, -2);

    // Compiled once; executed once by runInit before the guest runs.
    setupScriptRef = debuggerRef(state, -1);
    lua_pop(state, 1);
    retainedCallbacks.push_back(setupScriptRef);
    return true;
}

void Debugger::Impl::seedSession(lua_State* state, Session& session)
{
    if (initialCallbackPath.empty() || setupScriptRef != LUA_NOREF)
        return;
    std::ifstream file(initialCallbackPath, std::ios::binary);
    if (!file)
    {
        std::fprintf(stderr, "debugger: cannot open callback script '%s'\n",
            initialCallbackPath.c_str());
        initialCallbackPath.clear();
        return;
    }
    std::ostringstream contents;
    contents << file.rdbuf();

    std::string error;
    const std::string chunkName = std::string("=") + initialCallbackPath;
    if (!loadCallback(state, session, contents.str(), chunkName.c_str(), false, error))
    {
        // A setup script that does not compile used to be reported and then
        // skipped, so the guest ran undebugged and the process still exited 0 --
        // indistinguishable from a debugger that loaded and simply never fired.
        // The whole of the debugger is this script, so failing to load it is a
        // failure of the run.
        std::fprintf(stderr, "debugger: %s\n", error.c_str());
        std::fprintf(stderr, "debugger: setup script failed to load; aborting\n");
        std::exit(3);
    }
}

// ------------------------------------------------------------------- stopping

namespace {
// Defined below with the other environment helpers; fire() hands it out as
// context.env. Declared in the SAME anonymous namespace as the
// definition, or the two have different linkage and it does not link.
void pushFullEnvProxy(lua_State* state, int envIndex, lua_State* thread);
} // namespace

void Debugger::Impl::fire(lua_State* state, Session& session, Watch& watch, const char* event,
    const std::function<void(lua_State*, int)>& decorate, const std::function<int(lua_State*)>& pushArguments,
    const std::function<void(lua_State*)>& readResult, bool evenSpeculating,
    const std::function<void(lua_State*, int, int)>& readResults)
{
    // A stop may nest: a callback can run guest code, and that guest code is
    // monitored. Cap the depth so a handler that re-triggers itself through the
    // guest stops instead of recursing until the stack gives out.
    constexpr int kMaxNestedStops = 4;
    if (session.fireDepth >= kMaxNestedStops || (session.registry && session.registry->stopsOpen >= kMaxNestedStops))
        return;
    // Nothing reports from a speculative path: its state is discarded.
    if (symbolic::speculating() && !evenSpeculating)
        return;

    // Each registration carries its own callback; nothing fires without one.
    if (watch.callbackRef == LUA_NOREF)
        return;

    // The context, its closures and whatever the callback builds are the
    // debugger's -- see kDebuggerMemoryCategory.
    DebuggerAllocationScope allocation(state);
    // closed before an exit() unwinds, below
    OpenStopScope openStop(state);
    ++watch.hits;
    ++session.fireDepth;
    if (session.registry)
        ++session.registry->stopsOpen;
    const bool wasInCallback = session.inCallback;
    const bool wasElevated = elevated;
    session.inCallback = true;
    session.firingCallbackRef = watch.callbackRef;
    ++gDebuggerCallbackDepth;
    elevated = true;

    const int restore = lua_gettop(state);

    debuggerGetRef(state, session.registry->callbackEnvRef);
    const int envIndex = lua_gettop(state);

    lua_createtable(state, 0, 28);
    const int context = lua_gettop(state);

    // Control flow lives on the ctx handed to the callback, so a callback reads
    // `ctx.resume()` / `ctx.step()` / `ctx.exit()` / `ctx.fexit()`. These reach
    // the thread's session, so they need no upvalue.
    lua_pushcfunction(state, &lResume, "resume");
    lua_setfield(state, context, "resume");
    lua_pushcfunction(state, &lStepControl, "step");
    lua_setfield(state, context, "step");
    lua_pushcfunction(state, &lSkip, "skip");
    lua_setfield(state, context, "skip");
    lua_pushcfunction(state, &lExit, "exit");
    lua_setfield(state, context, "exit");
    lua_pushcfunction(state, &lFullExit, "fexit");
    lua_setfield(state, context, "fexit");

    // The last value handed to resume()/step() at the previous stop.
    if (session.reportRef != LUA_NOREF)
        debuggerGetRef(state, session.reportRef);
    else
        lua_pushnil(state);
    lua_setfield(state, context, "report");

    lua_pushstring(state, event);
    lua_setfield(state, context, "event");
    lua_pushstring(state, kindName(watch.kind));
    lua_setfield(state, context, "kind");
    lua_pushinteger(state, watch.id);
    lua_setfield(state, context, "id");
    lua_pushlstring(state, watch.name.data(), watch.name.size());
    lua_setfield(state, context, "name");
    lua_pushinteger(state, watch.hits);
    lua_setfield(state, context, "hits");

    // Instance and buffer stops are raised from inside a C function, so level 0
    // has no line. Walk out to the first Lua frame, which is the code that
    // actually performed the access -- that is the line the user wants.
    lua_Debug info{};
    bool haveInfo = lua_getinfo(state, 0, "sln", &info) != 0;
    int sourceLevel = 0;
    while (haveInfo && info.currentline < 0 && sourceLevel < 8)
    {
        lua_Debug outer{};
        if (lua_getinfo(state, ++sourceLevel, "sln", &outer) == 0)
            break;
        info = outer;
    }
    // The debugger is the one caller --spoof-lines must not lie to.
    const int trueLineHere = trueLineForLevel(state, sourceLevel);
    lua_pushinteger(state, trueLineHere >= 0 ? trueLineHere : (haveInfo ? info.currentline : -1));
    lua_setfield(state, context, "line");
    if (const char* trueSource = trueSourceForLevel(state, sourceLevel))
        lua_pushstring(state, trueSource);
    else
        lua_pushstring(state, haveInfo && info.short_src ? info.short_src : "");
    lua_setfield(state, context, "source");
    lua_pushstring(state, haveInfo && info.name ? info.name : "");
    lua_setfield(state, context, "func");
    lua_pushstring(state, haveInfo && info.what ? info.what : "");
    lua_setfield(state, context, "what");
    lua_pushinteger(state, 0);
    lua_setfield(state, context, "level");
    lua_pushinteger(state, static_cast<int>(state->ci - state->base_ci));
    lua_setfield(state, context, "depth");
    lua_pushinteger(state, sourceLevel);
    lua_setfield(state, context, "__sourcelevel");
    lua_pushinteger(state, openStop.serial);
    lua_setfield(state, context, "__stop");
    lua_pushthread(state);
    lua_setfield(state, context, "thread");

    // Everything below describes the stopped Lua frame. For an instance or
    // buffer stop that is not level 0 -- the accessor's C frame is -- so the
    // whole context is built from sourceLevel instead.
    pushFrames(state, sourceLevel);
    lua_setfield(state, context, "frames");
    pushLocals(state, sourceLevel, openStop.serial);
    lua_setfield(state, context, "locals");
    pushUpvalues(state, sourceLevel, openStop.serial);
    lua_setfield(state, context, "upvalues");
    pushRegisters(state, sourceLevel, openStop.serial);
    lua_setfield(state, context, "registers");

    // The function that was stopped at, so a callback never has to work out a
    // level for it. The level varies by stop type; this does not.
    lua_Debug functionInfo{};
    if (lua_getinfo(state, sourceLevel, "f", &functionInfo) != 0)
        lua_setfield(state, context, "fn");

    // What raw debug.info needs from inside the callback body: the callback's
    // own frame sits one above the stopped frame, and an accessor's C frame
    // adds another.
    lua_pushinteger(state, 2 + sourceLevel);
    lua_setfield(state, context, "stacklevel");

    const int stoppedDepth = static_cast<int>(state->ci - state->base_ci) - sourceLevel;
    lua_pushinteger(state, stoppedDepth);
    lua_pushinteger(state, openStop.serial);
    lua_pushcclosure(state, &lContextGetLocals, "context.getlocals", 2);
    lua_setfield(state, context, "getlocals");
    lua_pushinteger(state, stoppedDepth);
    lua_pushcclosure(state, &lContextSetLocal, "context.setlocal", 1);
    lua_setfield(state, context, "setlocal");

    lua_pushvalue(state, LUA_GLOBALSINDEX);
    lua_setfield(state, context, "globals");
    lua_pushvalue(state, LUA_REGISTRYINDEX);
    lua_setfield(state, context, "registry");

    luaL_traceback(state, state, nullptr, 0);
    lua_setfield(state, context, "traceback");

    // The constants, the running env, and the raw instruction of the stopped
    // Lua frame. Writing to the returned tables reaches the live program, which
    // is the point -- a callback can rewrite what the guest is about to use.
    // (Child prototypes are reachable as debug.getprotos(context.fn).)
    if (CallInfo* stoppedCi = state->ci - sourceLevel;
        stoppedCi >= state->base_ci && ttisfunction(stoppedCi->func))
    {
        Closure* stopped = clvalue(stoppedCi->func);
        if (!stopped->isC && stopped->l.p)
        {
            Proto* proto = stopped->l.p;
            lua_createtable(state, proto->sizek, 0);
            for (int index = 0; index < proto->sizek; ++index)
            {
                lua_checkstack(state, 2);
                setobj2s(state, state->top, &proto->k[index]);
                state->top++;
                lua_rawseti(state, -2, index + 1);
            }
            lua_setfield(state, context, "constants");

            if (const Instruction* savedpc = stoppedCi->savedpc; savedpc && savedpc > proto->code)
            {
                const Instruction current = *(savedpc - 1);
                lua_pushinteger(state, static_cast<int>(current));
                lua_setfield(state, context, "instruction");

                // *** THE A OPERAND AND THE AUX WORD. ***
                //
                // ctx.instruction alone leaves a comparison UNREADABLE. Luau's
                // JUMPIFEQ/LE/LT and their NOT-forms test R[A] against
                // R[AUX], and the JUMPXEQK* family tests R[A] against a
                // constant indexed by AUX -- but AUX lives in the SECOND word,
                // which nothing exposed. Analysis was reduced to dumping every
                // register and guessing which one was the operand, which does
                // not resolve: at one site four different registers all fitted.
                //
                // With ctx.a and ctx.aux the test reads directly, because
                // ctx.registers is already on every context:
                //     registers[ctx.a]  <=  registers[ctx.aux]
                //
                // savedpc has been advanced past the instruction, so the AUX
                // word is exactly what it now points at -- the same convention
                // the operation decoder uses one function below.
                lua_pushinteger(state, LUAU_INSN_A(current));
                lua_setfield(state, context, "a");
                // B and C alongside A, because A alone does not identify what an
                // instruction TOUCHED. LOP_SETTABLE is R[B][R[C]] = R[A] and
                // LOP_GETTABLE is R[A] = R[B][R[C]], so a newindex watch that
                // sees only A reports the value written and not the table or the
                // key it went into -- which is precisely what is needed to walk
                // back from a wrong register to the write that produced it.
                //
                // Meaningless for instructions that do not use them; they are
                // reported as the raw operand bytes rather than omitted, so a
                // consumer decides per opcode instead of testing for absence.
                lua_pushinteger(state, LUAU_INSN_B(current));
                lua_setfield(state, context, "b");
                lua_pushinteger(state, LUAU_INSN_C(current));
                lua_setfield(state, context, "c");
                if (Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(current))) == 2)
                {
                    // A double, not an integer: AUX is a full uint32 and the
                    // JUMPXEQK* forms set bit 31 as their negation flag, which
                    // would come back NEGATIVE through lua_pushinteger.
                    lua_pushnumber(state, static_cast<double>(*savedpc));
                    lua_setfield(state, context, "aux");
                }
            }
        }
        // *** A PROXY, NOT THE RAW TABLE. *** Handing back stopped->env
        // directly looked right and was useless for writing: this host keeps
        // the globals table EMPTY and puts the names in the genv/renv tables
        // behind __index, so `context.env.print = nil` set nil on a table that
        // never held print and the read still resolved through the metatable to
        // the owner. Measured: rawget(env, "print") is nil while env.print is a
        // function, and the assignment changed neither.
        //
        // The same full-access proxy xdebug.getfenv() hands out fixes it --
        // its __newindex walks the chain and writes to the table that OWNS the
        // name. Nothing but a type check depended on the raw table.
        //
        // Clearing safeenv is necessary too but was NOT sufficient on its own:
        // retiring the import cache makes a REMOVAL visible, and there was no
        // removal to see until the write reached the owning table. It is
        // cleared by the proxy's first write (lFullEnvNewIndex), not here: a
        // safeenv clear turns the guest's FASTCALL builtins into real calls,
        // each a frame the guest can count, and every stop did it. A builtin
        // the debugger watches or hooks is made to bail one call at a time
        // instead (forceFastcallBail).
        lua_checkstack(state, 4);
        sethvalue(state, state->top, stopped->env);
        state->top++;
        const int stoppedEnv = lua_gettop(state);
        pushFullEnvProxy(state, stoppedEnv, state);
        lua_setfield(state, context, "env");
        lua_remove(state, stoppedEnv);
    }

    if (decorate)
        decorate(state, context);

    pushRecordMetatable(state, kContextMeta, &lSlotNewIndex);
    lua_setmetatable(state, context);

    debuggerGetRef(state, watch.callbackRef);
    if (lua_isfunction(state, -1))
    {
        // function(context, reason, ...) -- reason is the event string; any
        // custom parameters the registration carried are forwarded after it.
        // A symbolic level's callback gets its data instead.
        lua_pushvalue(state, context);
        int arguments = 1;
        if (pushArguments)
        {
            arguments += pushArguments(state);
        }
        else
        {
            lua_pushstring(state, event);
            ++arguments;
            if (watch.paramsRef != LUA_NOREF)
            {
                debuggerGetRef(state, watch.paramsRef);
                const int params = lua_gettop(state);
                const int count = lua_objlen(state, params);
                lua_checkstack(state, count + 1);
                for (int index = 1; index <= count; ++index)
                {
                    lua_rawgeti(state, params, index);
                    ++arguments;
                }
                lua_remove(state, params);
            }
        }
        const int callee = lua_gettop(state) - arguments;
        if (lua_pcall(state, arguments, readResults ? LUA_MULTRET : readResult ? 1 : 0, 0) != LUA_OK)
        {
            std::fprintf(stderr, "debugger callback error: %s\n", lua_tostring(state, -1));
            lua_pop(state, 1);
        }
        else if (readResults)
        {
            readResults(state, callee, lua_gettop(state) - callee + 1);
            lua_settop(state, callee - 1);
        }
        else if (readResult)
        {
            readResult(state);
            lua_pop(state, 1);
        }
    }
    else
    {
        lua_pop(state, 1);
    }

    if (session.pendingReportRef != LUA_NOREF)
    {
        if (session.reportRef != LUA_NOREF)
            debuggerUnref(state, session.reportRef);
        session.reportRef = session.pendingReportRef;
        session.pendingReportRef = LUA_NOREF;
    }

    // A handler asked to skip this call: put a function that does nothing in
    // the callee register, so the call still happens but performs nothing and
    // yields no results. The arguments are left alone -- they are already
    // evaluated, and a skipped call is not a reason to unwind them.
    if (session.skipThisStop && session.skipCalleeRegister >= 0)
    {
        lua_pushcfunction(state, &lSkippedCall, "");
        lua_replace(state, session.skipCalleeRegister + 1);
        session.skipThisStop = false;
        session.skipRequested = false;
    }

    // Write back any argument the callback changed, before the call runs.
    //
    // The registers still hold what the call site evaluated, so they are the
    // comparison: an entry of ctx.args that differs from its register was
    // edited by the handler and is written through. Entries it left alone are
    // not touched, so a handler that wrote the register directly keeps that
    // write -- whichever way it edited the argument, that is what the callee
    // receives.
    if ((session.argRegisterBase >= 0 || session.argSelfSlot >= 0) && lua_istable(state, context))
    {
        lua_getfield(state, context, "args");
        if (lua_istable(state, -1))
        {
            const int edited = lua_gettop(state);
            // The receiver of a namecall, which lives apart from the tail.
            if (session.argSelfSlot >= 0)
            {
                lua_rawgeti(state, edited, 1);
                if (!lua_rawequal(state, -1, session.argSelfSlot))
                    lua_replace(state, session.argSelfSlot);
                else
                    lua_pop(state, 1);
            }
            for (int index = 0; index < session.argRegisterCount; ++index)
            {
                const int slot = session.argRegisterBase + index + 1;
                lua_rawgeti(state, edited, session.argFirstIndex + index);
                if (!lua_rawequal(state, -1, slot))
                    lua_replace(state, slot);
                else
                    lua_pop(state, 1);
            }
        }
        lua_pop(state, 1);
    }
    session.argRegisterBase = -1;
    session.argRegisterCount = 0;
    session.argFirstIndex = 1;
    session.argSelfSlot = -1;

    lua_settop(state, restore);
    elevated = wasElevated;
    session.inCallback = wasInCallback;
    --session.fireDepth;
    if (session.registry)
        --session.registry->stopsOpen;
    --gDebuggerCallbackDepth;
    openStop.close();

    if (session.exitRequested && session.deferExit)
    {
        session.exitRequested = false;
        session.pendingExit = true;
    }
    else if (session.exitRequested)
    {
        session.exitRequested = false;
        const std::string message = session.exitMessage;
        std::fwrite(message.data(), 1, message.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
        // Luau explicitly allows a step hook to put the thread into an error
        // state, which is how execution actually stops here.
        lua_pushlstring(state, message.data(), message.size());
        lua_error(state);
    }
}

namespace
{
void bindWatchTarget(lua_State* state, Watch& watch, int level, int localIndex);
int resolveName(lua_State* state, const std::string& name, int requestedLevel, int* localIndex,
    int defaultFirstLevel);
} // namespace

// The name the environment knows a function by, qualified with the table it
// lives in. Built once by walking the global environment and its libraries --
// the same chain walk the "nested" global monitor uses, for the same reason:
// luaL_sandbox puts the real globals behind __index, so a raw walk finds
// nothing.
const char* Debugger::Impl::environmentPathFor(lua_State* state, Session& session, int index)
{
    if (!session.registry->envPathsCollected)
    {
        session.registry->envPathsCollected = true;
        const int base = lua_gettop(state);
        lua_pushvalue(state, LUA_GLOBALSINDEX);
        for (int depth = 0; depth < 8 && lua_istable(state, -1); ++depth)
        {
            const int level = lua_gettop(state);
            lua_pushnil(state);
            while (lua_next(state, level) != 0)
            {
                const char* key = lua_type(state, -2) == LUA_TSTRING
                    ? lua_tostring(state, -2) : nullptr;
                if (key && lua_isfunction(state, -1))
                {
                    session.registry->envPaths.emplace(lua_topointer(state, -1), key);
                }
                else if (key && lua_istable(state, -1))
                {
                    const int library = lua_gettop(state);
                    lua_pushnil(state);
                    while (lua_next(state, library) != 0)
                    {
                        if (lua_type(state, -2) == LUA_TSTRING && lua_isfunction(state, -1))
                        {
                            std::string path = key;
                            path += ".";
                            path += lua_tostring(state, -2);
                            session.registry->envPaths.emplace(lua_topointer(state, -1), std::move(path));
                        }
                        lua_pop(state, 1);
                    }
                }
                lua_pop(state, 1);
            }
            if (!lua_getmetatable(state, level))
                break;
            lua_getfield(state, -1, "__index");
            lua_remove(state, -2);
        }
        lua_settop(state, base);
    }
    const auto found = session.registry->envPaths.find(lua_topointer(state, index));
    return found == session.registry->envPaths.end() ? nullptr : found->second.c_str();
}

namespace
{
// The function a FASTCALL's fallback would call: what the instructions it
// skips load into the CALL's function register -- GETIMPORT's constant (the
// value the import resolved to when the code was loaded, which is what a
// safeenv FASTCALL stands for), a local's MOVE or an upvalue -- or, loaded
// before the FASTCALL, the register itself.
const Closure* fastcallTarget(lua_State* state, const Closure* running, const Instruction* pc,
    int opcode, const Instruction* callPc)
{
    const Proto* proto = running->l.p;
    const int reg = LUAU_INSN_A(*callPc);
    const TValue* found = nullptr;
    for (const Instruction* at = pc + Luau::getOpLength(static_cast<LuauOpcode>(opcode)); at < callPc;
         at += Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(*at))))
    {
        const Instruction insn = *at;
        if (int(LUAU_INSN_A(insn)) != reg)
            continue;
        switch (LUAU_INSN_OP(insn))
        {
        case LOP_GETIMPORT:
            found = &proto->k[LUAU_INSN_D(insn)];
            break;
        case LOP_MOVE:
            found = registerAt(state, LUAU_INSN_B(insn));
            break;
        case LOP_GETUPVAL:
        {
            const TValue* ref = &running->l.uprefs[LUAU_INSN_B(insn)];
            found = ttisupval(ref) ? upvalue(ref)->v : ref;
            break;
        }
        default:
            break;
        }
    }
    if (!found)
        found = registerAt(state, reg);
    return found && ttisfunction(found) ? clvalue(found) : nullptr;
}

// *** A BUILTIN THE DEBUGGER WATCHES OR HOOKS BAILS, ONE CALL AT A TIME. ***
//
// While the environment is safeenv, FASTCALL runs a builtin inline: no call,
// no frame, no closure -- so a hook on it never runs and a calls monitor naming
// it has nothing to match. Clearing safeenv for good (which every stop once
// did) makes every builtin call a real one and gives each a frame the guest
// can count at the depth limit. So it is cleared for THIS instruction only,
// when a calls monitor would match the builtin or a hook the debugger made is
// on it; the VM bails into the GETIMPORT+CALL that follows, the CALL is
// reported with its callee and arguments (skip and argument edits work as for
// any call), and its frames are left out of the guest's count
// (CUSTOM_LUAU_WORD_UNCOUNTED) as the inline call had none. A hook the GUEST
// installed is not a reason: without the debugger FASTCALL passes it by too.
//
// The one thing this cannot reproduce: a FASTCALL whose guard would have
// failed anyway (math.floor("x")) has a frame without the debugger. Its frame
// is left out all the same, so at exactly the depth limit such a call errors
// for its argument where it would have overflowed.
bool forceFastcallBail(lua_State* state, Session& session, const Instruction* pc, int opcode)
{
    if (!ttisfunction(state->ci->func))
        return false;
    Closure* running = clvalue(state->ci->func);
    if (running->isC || !running->env || !running->env->safeenv)
        return false;
    const Proto* proto = running->l.p;
    const Instruction* callPc = pc + 1 + LUAU_INSN_C(*pc);
    if (callPc <= pc || callPc >= proto->code + proto->sizecode || LUAU_INSN_OP(*callPc) != LOP_CALL)
        return false;
    const Closure* target = fastcallTarget(state, running, pc, opcode, callPc);
    if (!target || !target->isC)
        return false;
    bool wanted = false;
    for (const Watch& watch : session.registry->watches)
    {
        if (watch.enabled && watch.kind == Kind::Calls
            && (watch.allCalls || watch.callFunctions.count(target) != 0))
        {
            wanted = true;
            break;
        }
    }
    if (!wanted && !executorHookedByHost(state, target))
        return false;
    running->env->safeenv = false;
    session.bailEnv = running->env;
    session.bailEnvRetirements = gImportCacheRetirements;
    session.bailThread = state;
    session.bailCi = state->ci - state->base_ci;
    session.bailCallPc = callPc;
    return true;
}

// Before each instruction: put back the safeenv a forced bail cleared (its
// FASTCALL has run), and end a forced call's uncounted frames once control is
// back in the frame that made it (or below, after an error).
void settleFastcallBail(lua_State* state, Session& session)
{
    if (session.bailEnv)
    {
        if (session.bailEnvRetirements == gImportCacheRetirements)
            session.bailEnv->safeenv = true;
        session.bailEnv = nullptr;
    }
    if (session.uncountedThread == state && state->ci - state->base_ci <= session.uncountedCi)
    {
        custom_luau_setword(state, custom_luau_word(state) & ~CUSTOM_LUAU_WORD_UNCOUNTED);
        session.uncountedThread = nullptr;
        session.uncountedCi = -1;
    }
}
} // namespace

void Debugger::Impl::step(lua_State* state, Session& session)
{
    // Every walk of session.registry->watches below may fire a callback (D2).
    WatchWalk walk(session);
    settleFastcallBail(state, session);
    if (!session.enabled)
        return;
    // A callback in progress suppresses stepping only for the debugger's own
    // frames. When a callback calls into the guest -- to run one of the
    // program's own functions -- that guest code is still the program, and what
    // it touches is still worth reporting, so stepping continues there. The
    // callback may be on ANOTHER thread: one that creates and resumes a
    // coroutine of its own runs debugger code on a thread whose session is not
    // in a callback, and that code is the operator's all the same.
    if ((session.inCallback || debuggerInCallback()) && callerIsDebuggerEnv(state, session))
        return;

    // One interrupt, one dispatch: the step latch covers every handler that
    // fires for this instruction and is released before the next one.
    session.stepRequestedThisStop = false;
    session.skipThisStop = false;
    session.skipCalleeRegister = -1;

    // Watches armed before their target existed -- the normal case for anything
    // armed from the init call. A name search is far too expensive to run on
    // every instruction, but a local only comes into scope at a new line, so
    // retrying when the line changes is both cheap and timely.
    if (session.registry->pendingWatches > 0)
    {
        Proto* pendingProto = currentProto(state);
        const Instruction* pendingPc = pendingProto ? state->ci->savedpc : nullptr;
        const int pendingLine = pendingPc && pendingPc > pendingProto->code
            ? trueLine(pendingProto, pendingPc - 1)
            : -1;
        if (pendingLine == session.resolveLastLine)
            goto pendingDone;
        session.resolveLastLine = pendingLine;
    }
    if (session.registry->pendingWatches > 0)
    {
        for (Watch& watch : session.registry->watches)
        {
            if (!watch.pending)
                continue;
            int localIndex = -1;
            const int level = resolveName(state, watch.name, watch.level,
                watch.kind == Kind::Variable ? &localIndex : nullptr, 0);
            if (level < 0)
                continue;
            if (watch.kind == Kind::Variable && localIndex < 0)
            {
                lua_pop(state, 1);
                continue;
            }
            bindWatchTarget(state, watch, level, localIndex);
            lua_pop(state, 1);
            // Clear the flag as well as the counter: leaving it set re-binds
            // this watch on every line change and drives the counter below the
            // number still waiting, which stops resolution for the others.
            watch.pending = false;
            --session.registry->pendingWatches;
        }
    }
pendingDone:;

    Proto* proto = currentProto(state);
    if (!proto)
        return;

    // luau_callhook advances savedpc by one word before calling the hook, so
    // that "pc points to the next instruction" holds for the caller. The
    // instruction actually about to execute is therefore one word back, and its
    // AUX word is what savedpc now points at.
    const Instruction* pc = state->ci->savedpc;
    if (!pc)
        return;
    // Normally savedpc has been advanced past the instruction and the one about
    // to run is a word back. On the FIRST instruction of a prototype it has not
    // been advanced yet, so savedpc points straight at it. This used to return
    // instead of handling that case, which silently dropped the opening
    // instruction of every prototype -- a program whose first statement read a
    // global never reported it, and a single padding statement made it appear.
    if (pc > proto->code)
        --pc;
    const Instruction instruction = *pc;
    const int opcode = LUAU_INSN_OP(instruction);

    // The CALL a forced FASTCALL bailed into (forceFastcallBail): what it runs
    // is left out of the guest's count until control is back in this frame. A
    // forced call already running below covers this one too.
    if (opcode == LOP_CALL && session.bailThread == state && session.bailCallPc == pc
        && state->ci - state->base_ci == session.bailCi)
    {
        session.bailThread = nullptr;
        if ((custom_luau_word(state) & CUSTOM_LUAU_WORD_UNCOUNTED) == 0)
        {
            custom_luau_setword(state, custom_luau_word(state) | CUSTOM_LUAU_WORD_UNCOUNTED);
            session.uncountedThread = state;
            session.uncountedCi = session.bailCi;
        }
    }

    // Settle the FASTCALL recorded on the previous instruction, now that the VM
    // has shown which path it took. Only a resolution in the SAME frame can
    // speak for it: a bail that calls out, or an error that unwinds, lands in a
    // frame that is not the one that issued the FASTCALL.
    if (session.pendingFastcall)
    {
        const bool sameFrame = static_cast<const void*>(state->ci)
            == session.pendingFastcallCi;
        const bool ran = sameFrame && pc != session.pendingFastcallResume;
        session.pendingFastcall = false;
        if (ran && !callerIsDebuggerEnv(state, session))
        {
            const std::string path = session.pendingFastcallPath;
            const std::size_t dot = path.find('.');
            const std::string bare = dot == std::string::npos ? path : path.substr(dot + 1);
            for (Watch& watch : session.registry->watches)
            {
                if (!watch.enabled || watch.kind != Kind::Calls)
                    continue;
                // A registration naming specific functions cannot match here:
                // the builtin runs inline, so there is no closure to compare.
                if (!watch.allCalls)
                    continue;
                fire(state, session, watch, "call",
                    [&](lua_State* target, int context) {
                        lua_pushlstring(target, bare.data(), bare.size());
                        lua_setfield(target, context, "calleename");
                        lua_pushlstring(target, path.data(), path.size());
                        lua_setfield(target, context, "calleepath");
                        lua_pushboolean(target, 0);
                        lua_setfield(target, context, "namecall");
                        // Reported so a handler can tell why there is no callee
                        // reference: the builtin never becomes a closure.
                        lua_pushboolean(target, 1);
                        lua_setfield(target, context, "builtin");
                    });
            }
        }
    }

    // --- per-instruction execution registrations -------------------------
    // connect("execution", cb, "instruction") fires on every instruction, with
    // reason "step".
    for (Watch& watch : session.registry->watches)
    {
        if (watch.enabled && watch.kind == Kind::ExecInstruction)
            fire(state, session, watch, "step", {});
    }

    // --- operation registrations -----------------------------------------
    // connect("operation", cb, op, ...) fires when this instruction performs
    // that VM operation. reason is the operation name, e.g. "add" or "concat".
    //
    // "jcc" is every conditional change of control flow -- the fifteen jump
    // forms, the numeric and generic for-loop tests, CMPPROTO -- and "symjcc"
    // only those whose condition reads a transparently-symbolized value, i.e.
    // the virtual program's own branches rather than the VM's dispatch.
    {
        const char* operationName = opcodeOperationName(opcode);
        const bool conditional = symbolic::isConditionalJump(opcode);
        symbolic::JccView jump;
        if (conditional)
            jump = symbolic::currentJcc(state);
        const auto decorateJump = [&](lua_State* target, int context) {
            lua_createtable(target, 0, 6);
            lua_pushinteger(target, jump.pc);
            lua_setfield(target, -2, "pc");
            lua_pushinteger(target, jump.target);
            lua_setfield(target, -2, "target");
            lua_pushinteger(target, jump.fallthrough);
            lua_setfield(target, -2, "fallthrough");
            if (jump.predicted >= 0)
            {
                lua_pushboolean(target, jump.predicted);
                lua_setfield(target, -2, "taken");
            }
            lua_pushboolean(target, jump.symbolic);
            lua_setfield(target, -2, "symbolic");
            // the symbolic engine's VM levels it is symbolic at: {1}, {2}, {1, 2}
            lua_createtable(target, 2, 0);
            for (int level = 1, n = 0; level <= 32; ++level)
                if (jump.levels & (1u << (level - 1)))
                {
                    lua_pushinteger(target, level);
                    lua_rawseti(target, -2, ++n);
                }
            lua_setfield(target, -2, "levels");
            lua_setfield(target, context, "jcc");
        };
        for (Watch& watch : session.registry->watches)
        {
            if (!watch.enabled || watch.kind != Kind::Operation)
                continue;
            const char* reason = nullptr;
            if (operationName && watch.operations.count(operationName) != 0)
                reason = operationName;
            else if (conditional && watch.operations.count("jcc") != 0)
                reason = "jcc";
            else if (conditional && jump.symbolic && watch.operations.count("symjcc") != 0)
                reason = "symjcc";
            if (!reason)
                continue;
            if (watch.targetFunction && watch.targetFunction != currentFunctionPointer(state))
                continue;
            if (conditional)
                fire(state, session, watch, reason, decorateJump);
            else
                fire(state, session, watch, reason, {});
        }
    }

    // --- call monitors ---------------------------------------------------
    // connect("monitor", cb, "calls", ...) fires on each call to a watched
    // function -- or every environment function when none was named. Decoded
    // from the CALL opcode, so nothing is installed in the guest.
    // obj:Method() is NAMECALL followed immediately by CALL. The method name is
    // only in the NAMECALL, and the function it resolves to is only in the CALL,
    // so the name is carried across and the pair is reported as the one call it
    // is -- rather than as a call to whatever __namecall handler the object has,
    // which is what the CALL alone would say.
    if (opcode == LOP_NAMECALL)
    {
        // A method call is a call. `obj:Method()` invokes the same function
        // `obj.Method` hands back, with the receiver passed as the first
        // argument, so it is reported exactly like `Method(obj)` would be --
        // same reason, same callee. There is no separate kind of event for it.
        //
        // It has to be decoded here rather than at the CALL that follows,
        // because Luau's NAMECALL falls through into CALL without returning to
        // the dispatch loop ("intentional fallthrough to CALL" in
        // lvmexecute.cpp), so the hook is never invoked for that CALL.
        const std::string method = constantString(proto, static_cast<int>(pc[1]));
        session.pendingNamecall = method;
        const int objectRegister = LUAU_INSN_B(instruction);
        const int calleeRegister = LUAU_INSN_A(instruction);
        // NAMECALL is two words and the VM asserts the next instruction is the
        // CALL it falls into, so its argument count is readable from here.
        const Instruction fused = pc[2];
        const int fusedB = LUAU_INSN_B(fused);
        // CALL's B is the argument count plus one for the callee, and self is
        // one of those arguments. Everything past the callee and self is an
        // argument written at the call site.
        //
        // B == 0 is variadic -- obj:m(f()) or obj:m(...) -- and has no static
        // count, but it is not unknowable: the multret expression that produced
        // the arguments already set L->top to the end of them, and this hook
        // runs before NAMECALL touches anything. So the count is read off the
        // stack rather than reported as zero, which is what used to hand every
        // variadic call an args table holding only the receiver.
        const int extraArguments = fusedB > 1
            ? fusedB - 2
            : (fusedB == 0 ? std::max(0,
                   static_cast<int>(state->top - state->base) - (calleeRegister + 2))
                           : 0);

        // Resolve the callee the way the VM is about to, but rawly, so nothing
        // in the guest runs. For a table receiver the method is a raw field; for
        // an Instance it is the closure the environment caches per method name,
        // which is the same object `game.Destroy` returns -- that is what lets a
        // registration naming game.Destroy match game:Destroy() too.
        const void* candidate = nullptr;
        // Whether the resolved method is a C function. A Roblox member is
        // dispatched by one; a method on a table the program built itself is an
        // ordinary Lua closure, and that is what separates the environment's
        // surface from the program's own code.
        bool candidateIsC = false;
        std::string calleeName = method;
        {
            const int restore = lua_gettop(state);
            const TValue* receiver = registerAt(state, objectRegister);
            if (receiver && ttistable(receiver))
            {
                lua_pushvalue(state, objectRegister + 1);
                lua_pushlstring(state, method.data(), method.size());
                lua_rawget(state, -2);
                if (lua_isfunction(state, -1))
                {
                    candidate = lua_topointer(state, -1);
                    candidateIsC = lua_iscfunction(state, -1);
                }
            }
            else
            {
                // Read the member the way the call site would. The per-name
                // method cache is filled lazily by `.` reads, so a method only
                // ever invoked with `:` was never in it -- looking only there
                // reported no function at all for exactly the calls this is
                // meant to describe.
                lua_pushvalue(state, objectRegister + 1);
                lua_getfield(state, -1, method.c_str());
                if (lua_isfunction(state, -1))
                {
                    candidate = lua_topointer(state, -1);
                    candidateIsC = lua_iscfunction(state, -1);
                }
            }
            lua_settop(state, restore);
        }

        if (!callerIsDebuggerEnv(state, session))
        {
            for (Watch& watch : session.registry->watches)
            {
                if (!watch.enabled || watch.kind != Kind::Calls)
                    continue;
                // "all" covers every call; a registration naming functions
                // matches when the method resolves to one of them.
                if (!watch.allCalls
                    && (!candidate || watch.callFunctions.count(candidate) == 0))
                    continue;
                // ...but "all" still means the ENVIRONMENT's surface, exactly as
                // it does for LOP_CALL. That branch assumed a namecall is always
                // dispatched by a C closure, which holds for a Roblox member and
                // NOT for a method on a table the program built: `t:zO(...)`
                // calls an ordinary Lua closure and was being reported as an
                // environment call, burying the log under the program's own VM
                // dispatch. A registration that named the function explicitly
                // still matches above, so watching one guest method stays
                // possible; only the blanket "all" is narrowed. An unresolved
                // callee is still reported rather than guessed away.
                if (watch.allCalls)
                {
                    // A resolved Lua closure is the program's own code.
                    if (candidate && !candidateIsC)
                        continue;
                    // ...and so is a method this could not resolve at all when
                    // the RECEIVER is a table the program built. The lookup
                    // above is a rawget, so a method supplied through the
                    // table's metatable leaves candidate null -- which is
                    // exactly the shape an obfuscated VM's dispatch table has,
                    // and why filtering on the method alone left 21,000 calls
                    // each of zO and hO in the log. The receiver answers it:
                    // integrated tables were captured at T0, and a table that
                    // is not one of them is the program's own object. Roblox
                    // members are userdata, so they are untouched by this.
                    const TValue* self = registerAt(state, objectRegister);
                    if (self && ttistable(self)
                        && session.registry->envTables.count(hvalue(self)) == 0)
                        continue;
                }
                fire(state, session, watch, "call",
                    [&](lua_State* target, int context) {
                        lua_pushlstring(target, calleeName.data(), calleeName.size());
                        lua_setfield(target, context, "calleename");
                        // The function itself, read the same way the call site
                        // reaches it, so it compares equal to `obj.Method`.
                        lua_pushvalue(target, objectRegister + 1);
                        lua_getfield(target, -1, method.c_str());
                        lua_remove(target, -2);
                        lua_setfield(target, context, "callee");
                        // The arguments, exactly as the callee will receive
                        // them: the receiver is argument 1, because that is what
                        // `obj:Method(x)` passes. The rest were evaluated into
                        // the registers above the call frame before NAMECALL ran
                        // -- Luau requires NAMECALL to be immediately followed by
                        // its CALL, so the arguments are already in place -- and
                        // that CALL's B field says how many there are.
                        lua_createtable(target, 1 + extraArguments, 0);
                        lua_pushvalue(target, objectRegister + 1);
                        lua_rawseti(target, -2, 1);
                        for (int index = 0; index < extraArguments; ++index)
                        {
                            lua_pushvalue(target, calleeRegister + 3 + index);
                            lua_rawseti(target, -2, index + 2);
                        }
                        // Remember where those arguments live so edits to the
                        // table can be written back to the registers the callee
                        // will read. The receiver is argument 1.
                        // `n` so an argument list containing nil stays
                        // countable; `#args` stops at the first hole. Same field
                        // the error context already puts on `parameters`.
                        lua_pushinteger(target, 1 + extraArguments);
                        lua_setfield(target, -2, "n");
                        session.skipCalleeRegister = calleeRegister;
                        // args[1] is the receiver, written back to the register
                        // NAMECALL is about to copy from; args[2..] are the
                        // extras, already sitting above the callee. Tracking
                        // only the receiver here silently dropped every edit a
                        // handler made to an actual argument.
                        session.argSelfSlot = objectRegister + 1;
                        session.argRegisterBase = calleeRegister + 2;
                        session.argRegisterCount = extraArguments;
                        session.argFirstIndex = 2;
                        lua_setfield(target, context, "args");
                        // Same event as any other call, with an indicator of how
                        // it was written at the call site.
                        lua_pushboolean(target, 1);
                        lua_setfield(target, context, "namecall");
                    });
            }
        }
    }
    else if (opcode == LOP_FASTCALL || opcode == LOP_FASTCALL1 || opcode == LOP_FASTCALL2
        || opcode == LOP_FASTCALL2K || opcode == LOP_FASTCALL3)
    {
        // A call the compiler lowered to a builtin. FASTCALL runs the builtin
        // inline and jumps over the ordinary GETIMPORT+CALL that follows it, so
        // that CALL never executes -- decoding CALL alone missed every builtin
        // call: string.sub, buffer.writeu8, math.floor and the rest. The
        // builtin's id is operand A in every FASTCALL form.
        const char* builtin = luauBuiltinName(LUAU_INSN_A(instruction));
        if (builtin && !callerIsDebuggerEnv(state, session)
            && forceFastcallBail(state, session, pc, opcode))
        {
            // Made to bail: the CALL below reports it, callee and arguments.
        }
        else if (builtin && !callerIsDebuggerEnv(state, session))
        {
            // NOT reported here. The guard fails for the whole library surface
            // once the environment stops being safeenv -- which is every
            // debugged run -- and the VM then bails into the GETIMPORT+CALL
            // below, so firing at the FASTCALL reported each such builtin
            // TWICE: once with builtin=true and no callee or args, once for
            // real. Record it; the next instruction says which path ran.
            session.pendingFastcall = true;
            session.pendingFastcallPath = builtin;
            // The BAIL address -- the instruction after this one, where a
            // failed guard continues. A success jumps past the GETIMPORT+CALL
            // instead, so "the next pc is not this" is what proves the builtin
            // ran inline. FASTCALL is one word but the 2/2K/3 forms carry an
            // AUX word, so a fixed +1 would misread every two-word form;
            // getOpLength is the VM's own answer.
            session.pendingFastcallResume =
                pc + Luau::getOpLength(static_cast<LuauOpcode>(opcode));
            session.pendingFastcallCi = state->ci;
        }
    }
    else if (opcode == LOP_CALL)
    {
        const TValue* callee = registerAt(state, LUAU_INSN_A(instruction));
        // Already reported at the NAMECALL. The VM falls through, so this
        // normally never runs; it keeps the pair reported once if it ever does.
        const bool alreadyReported = !session.pendingNamecall.empty();
        session.pendingNamecall.clear();
        if (!alreadyReported && callee && ttisfunction(callee)
            && !callerIsDebuggerEnv(state, session))
        {
            // *** NOTHING POINTING INTO THE STACK OUTLIVES A CALLBACK. *** `callee`
            // is a slot of the Lua stack, and a callback that deepens this
            // thread reallocates the stack -- after the first stop below it
            // pointed into the freed one. The closure (a heap object) is taken
            // here, once; the register is read again after the stops (the
            // segfault under a calls monitor deep in a Luraph coroutine,
            // 2026-10-18, stack ~4000 frames deep where it doubles).
            Closure* const calleeClosure = clvalue(callee);
            const void* fn = calleeClosure;
            for (Watch& watch : session.registry->watches)
            {
                if (!watch.enabled || watch.kind != Kind::Calls)
                    continue;
                if (!watch.allCalls && watch.callFunctions.count(fn) == 0)
                    continue;
                // "all" means every environment (C) function, never the guest's
                // own Lua closures, which are its code rather than the surface.
                // A method reached through __namecall is dispatched by a C
                // closure, so it qualifies either way.
                if (watch.allCalls && !calleeClosure->isC)
                    continue;
                const int calleeRegister = LUAU_INSN_A(instruction);
                const char* calleeName = closureDebugName(calleeClosure);
                // B counts the callee itself; 0 means "everything to the top".
                // That has no *static* count, but it reads off the stack: the
                // preceding multret expression set L->top to the end of the
                // arguments, which is the very boundary the VM is about to use.
                // Reporting 0 handed every f(...) and f(g()) an empty args.
                const int argumentField = LUAU_INSN_B(instruction);
                const int argumentCount = argumentField > 0
                    ? argumentField - 1
                    : std::max(0, static_cast<int>(state->top - state->base)
                                      - (calleeRegister + 1));
                fire(state, session, watch, "call",
                    [&](lua_State* target, int context) {
                        // The function itself, for identity comparisons, and the
                        // name it carries, for reading. A calls monitor that
                        // cannot say which function was called answers half the
                        // question it exists to answer.
                        lua_pushvalue(target, calleeRegister + 1);
                        lua_setfield(target, context, "callee");
                        lua_pushstring(target, calleeName ? calleeName : "");
                        lua_setfield(target, context, "calleename");
                        // The path the environment knows it by -- "Instance.new"
                        // rather than a bare "new", which three different
                        // constructors would otherwise share. The bare name is
                        // kept because that is what debug.info reports.
                        if (const char* path =
                                environmentPathFor(target, session, calleeRegister + 1))
                        {
                            lua_pushstring(target, path);
                            lua_setfield(target, context, "calleepath");
                        }
                        lua_pushboolean(target, 0);
                        lua_setfield(target, context, "namecall");
                        // The arguments, in the order the callee receives them.
                        lua_createtable(target, argumentCount, 0);
                        for (int index = 0; index < argumentCount; ++index)
                        {
                            lua_pushvalue(target, calleeRegister + 2 + index);
                            lua_rawseti(target, -2, index + 1);
                        }
                        lua_pushinteger(target, argumentCount);
                        lua_setfield(target, -2, "n");
                        session.skipCalleeRegister = calleeRegister;
                        session.argRegisterBase = calleeRegister + 1;
                        session.argRegisterCount = argumentCount;
                        session.argFirstIndex = 1;
                        lua_setfield(target, context, "args");
                    });
            }

            // *** pcall AND xpcall DISPATCH THEIR CALLEE INSIDE C, NOT THROUGH
            // LOP_CALL, SO THIS WATCH NEVER SAW IT. ***
            //
            //     pcall(Instance.new, "BoolValue")   <- Instance.new never fired
            //     pcall(function() Instance.new(...) end)
            //                                        <- fires, because the Lua
            //                                           closure runs bytecode
            //
            // Measured before fixing: a guest calling Instance.new five times
            // through assorted pcall shapes fired this watch TWICE, and a
            // pcall(string.rep, ...) never fired at all. The pcall itself always
            // fired, carrying the callee as an argument, so the watch looked
            // alive -- which is exactly what makes this dangerous. A call that
            // happened and never fired is indistinguishable from one that never
            // happened.
            //
            // Same defect and same fix as the --envdump logger. The callee is
            // still sitting in a register here, so one unwrap catches it; the
            // loop is for nesting, pcall(pcall, f, ...).
            //
            // REPORT-ONLY, DELIBERATELY. The editing fields are cleared rather
            // than pointed at the inner registers: ctx.args rewriting and callee
            // skipping are verified for the direct LOP_CALL path only, and
            // silently extending them to a callee that pcall is about to consume
            // would be shipping unverified semantics. Visibility is what was
            // missing; editing can follow if it is ever asked for.
            const auto isProtectedCall = [](const char* fn) {
                if (!fn) return false;
                // Luau registers pcall's C function under the name ypcall.
                return std::strcmp(fn, "pcall") == 0 || std::strcmp(fn, "ypcall") == 0
                    || std::strcmp(fn, "xpcall") == 0;
            };
            const int outerRegister = LUAU_INSN_A(instruction);
            const int outerField = LUAU_INSN_B(instruction);
            int remaining = outerField > 0
                ? outerField - 1
                : std::max(0, static_cast<int>(state->top - state->base)
                                  - (outerRegister + 1));
            // Read the register again: the stops above may have moved the stack
            // (and a skip() replaced the callee).
            const TValue* outerCallee = registerAt(state, outerRegister);
            const char* via = outerCallee && ttisfunction(outerCallee) ? closureDebugName(clvalue(outerCallee)) : nullptr;
            int innerRegister = outerRegister + 1;
            while (isProtectedCall(via))
            {
                const int consumed = std::strcmp(via, "xpcall") == 0 ? 2 : 1;
                const int innerCount = remaining - consumed;
                if (remaining <= 0 || innerCount < 0)
                    break;
                const TValue* innerCallee = registerAt(state, innerRegister);
                if (!innerCallee || !ttisfunction(innerCallee))
                    break;
                Closure* innerClosure = clvalue(innerCallee);
                // A Lua callee runs bytecode, so its own calls are already seen.
                if (!innerClosure->isC)
                    break;
                const int innerArgBase = innerRegister + consumed;
                const void* innerFn = innerClosure;
                const char* innerName = closureDebugName(innerClosure);
                const char* dispatcher = via;
                for (Watch& watch : session.registry->watches)
                {
                    if (!watch.enabled || watch.kind != Kind::Calls)
                        continue;
                    if (!watch.allCalls && watch.callFunctions.count(innerFn) == 0)
                        continue;
                    fire(state, session, watch, "call",
                        [&](lua_State* target, int context) {
                            lua_pushvalue(target, innerRegister + 1);
                            lua_setfield(target, context, "callee");
                            lua_pushstring(target, innerName ? innerName : "");
                            lua_setfield(target, context, "calleename");
                            if (const char* path = environmentPathFor(
                                    target, session, innerRegister + 1))
                            {
                                lua_pushstring(target, path);
                                lua_setfield(target, context, "calleepath");
                            }
                            lua_pushboolean(target, 0);
                            lua_setfield(target, context, "namecall");
                            // Which builtin dispatched it. Without this a
                            // consumer cannot tell a direct call from one pcall
                            // made on the guest's behalf, and the two differ in
                            // whether an error propagates.
                            lua_pushstring(target, dispatcher ? dispatcher : "");
                            lua_setfield(target, context, "dispatchedby");
                            lua_createtable(target, innerCount, 0);
                            for (int index = 0; index < innerCount; ++index)
                            {
                                // innerArgBase is already the first argument's REGISTER, so the
                                // stack index is +1. The direct path above uses +2 because its
                                // base is the CALLEE's register, one earlier.
                                lua_pushvalue(target, innerArgBase + 1 + index);
                                lua_rawseti(target, -2, index + 1);
                            }
                            lua_pushinteger(target, innerCount);
                            lua_setfield(target, -2, "n");
                            session.skipCalleeRegister = -1;
                            session.argRegisterBase = -1;
                            session.argRegisterCount = 0;
                            lua_setfield(target, context, "args");
                        });
                }
                via = innerName;
                innerRegister = innerArgBase;
                remaining = innerCount;
            }
        }
    }
    else if (opcode != LOP_PREPVARARGS && opcode != LOP_GETVARARGS)
    {
        // Any other instruction between the two would mean the pair was broken
        // up; drop the name rather than attach it to an unrelated call.
        session.pendingNamecall.clear();
    }

    // --- global-access monitors ------------------------------------------
    // connect("monitor", cb, "globals", mode, ...) fires on a global read; the
    // mode decides which. Decoded from GETGLOBAL, so it needs no metatable and
    // sees even reads that resolve to nil.
    //
    // "globals" means the ENVIRONMENT's globals, not every global the program
    // happens to create. `retard = {}` followed by reads of `retard` is the
    // program's own data; reporting it buries the surface being watched under
    // the guest's own variables.
    std::string globalKey;
    bool haveGlobalRead = false;
    if (opcode == LOP_GETGLOBAL)
    {
        globalKey = constantString(proto, static_cast<int>(pc[1]));
        haveGlobalRead = true;
    }
    else if (opcode == LOP_GETIMPORT)
    {
        // The fused form -O1 emits for a known global: the aux word packs a
        // count and up to three constant indices, and the first is the root
        // global. Without this the monitor would be blind at -O1, exactly as a
        // metatable scheme is.
        const std::uint32_t aux = pc[1];
        const int count = static_cast<int>(aux >> 30);
        if (count >= 1)
        {
            globalKey = constantString(proto, static_cast<int>((aux >> 20) & 1023));
            haveGlobalRead = true;
        }
    }
    // "nested" additionally covers reads of members of tables that live in the
    // global environment -- string.rep, math.floor and so on. GETIMPORT already
    // carries the root global above; this is the unfused GETTABLEKS form.
    if (!haveGlobalRead && opcode == LOP_GETTABLEKS)
    {
        const TValue* owner = registerAt(state, LUAU_INSN_B(instruction));
        if (owner && ttistable(owner))
        {
            const void* ownerPointer = hvalue(owner);
            const std::string member = constantString(proto, static_cast<int>(pc[1]));
            for (Watch& watch : session.registry->watches)
            {
                if (!watch.enabled || watch.kind != Kind::GlobalAccess)
                    continue;
                if (watch.globalMode != GlobalMode::Nested)
                    continue;
                // Only tables reachable from the global environment count; a
                // table the guest built itself is its own data. The set is
                // collected once -- walking the globals on every GETTABLEKS is
                // ruinous, and this runs on every instruction.
                if (!session.registry->envTablesCollected)
                {
                    session.registry->envTablesCollected = true;
                    // luaL_sandbox puts the real globals behind __index, so the
                    // thread's own table holds almost nothing -- the chain has
                    // to be walked or this finds no libraries at all.
                    const int base = lua_gettop(state);
                    lua_pushvalue(state, LUA_GLOBALSINDEX);
                    for (int depth = 0; depth < 8 && lua_istable(state, -1); ++depth)
                    {
                        const int level = lua_gettop(state);
                        lua_pushnil(state);
                        while (lua_next(state, level) != 0)
                        {
                            // Depth 0 is the thread's own globals table, which
                            // is where the program's globals land. A table it
                            // defined before this walk ran would otherwise be
                            // collected as environment and its members reported
                            // for the rest of the run -- the same defect as the
                            // base path, just dependent on when it fired.
                            const bool guestOwned = depth == 0
                                && !(lua_type(state, -2) == LUA_TSTRING
                                    && isEnvironmentGlobal(state, session, lua_tostring(state, -2)));
                            if (!guestOwned && lua_istable(state, -1))
                                session.registry->envTables.insert(lua_topointer(state, -1));
                            lua_pop(state, 1);
                        }
                        if (!lua_getmetatable(state, level))
                            break;
                        lua_getfield(state, -1, "__index");
                        lua_remove(state, -2);
                    }
                    lua_settop(state, base);
                }
                if (session.registry->envTables.count(ownerPointer) == 0)
                    continue;
                fire(state, session, watch, "read", [&](lua_State* target, int context) {
                    lua_pushlstring(target, member.data(), member.size());
                    lua_setfield(target, context, "key");
                });
            }
        }
    }

    if (haveGlobalRead)
    {
        for (Watch& watch : session.registry->watches)
        {
            if (!watch.enabled || watch.kind != Kind::GlobalAccess)
                continue;
            const bool named = !watch.extraGlobals.empty() && watch.extraGlobals.count(globalKey) != 0;
            bool matched = false;
            if (watch.globalMode == GlobalMode::Invalid)
            {
                lua_getglobal(state, globalKey.c_str());
                matched = lua_isnil(state, -1);
                lua_pop(state, 1);
            }
            else
            {
                // BaseGlobals and Nested both fire on a base global read -- of
                // an environment global. A name the program defined is its own
                // data and is not part of the surface being watched.
                matched = isEnvironmentGlobal(state, session, globalKey);
            }
            if (matched || named)
                fire(state, session, watch, "read", [&](lua_State* target, int context) {
                    lua_pushlstring(target, globalKey.data(), globalKey.size());
                    lua_setfield(target, context, "key");
                });
        }
    }

    const bool anyLine = [&] {
        for (const Watch& watch : session.registry->watches)
            if (watch.enabled && watch.kind == Kind::ExecLine)
                return true;
        return false;
    }();

    // --- line execution registrations, and a one-shot step() -------------
    // connect("execution", cb, "line") fires on every line change with reason
    // "breakpoint"; a callback's own ctx.step() re-invokes that callback at the
    // next line with reason "step".
    if (anyLine || session.stepOnce)
    {
        const int line = trueLine(proto, pc);
        if (line != session.lastLine || proto != session.lastProto)
        {
            session.lastLine = line;
            session.lastProto = proto;

            if (session.stepOnce)
            {
                session.stepOnce = false;
                std::vector<int> stepping;
                stepping.swap(session.stepOnceCallbacks);
                session.stepOnceWatch.kind = Kind::ExecLine;
                session.stepOnceWatch.name = "step";
                for (const int callback : stepping)
                {
                    if (callback == LUA_NOREF)
                        continue;
                    session.stepOnceWatch.callbackRef = callback;
                    fire(state, session, session.stepOnceWatch, "step", {});
                    // exit() from one of them unwinds; nothing after it runs.
                    if (session.exitRequested)
                        break;
                }
            }

            for (Watch& watch : session.registry->watches)
            {
                if (!watch.enabled || watch.kind != Kind::ExecLine)
                    continue;
                fire(state, session, watch, "breakpoint", {});
            }
        }
    }

    // --- variable writes, by value change --------------------------------
    // Change detection rather than opcode matching: a local is written by many
    // different instructions, and a call result lands in one with no store
    // instruction at all.
    for (Watch& watch : session.registry->watches)
    {
        if (!watch.enabled || watch.kind != Kind::Variable || !wantsWrite(watch.access))
            continue;
        // A local is a frame of one thread's stack: the same depth on another
        // thread is some other function's frame.
        if (watch.boundThread && watch.boundThread != state)
            continue;
        const int depth = static_cast<int>(state->ci - state->base_ci);
        if (watch.frameDepth < 0 || depth < watch.frameDepth)
            continue;
        const int level = depth - watch.frameDepth;
        const char* name = lua_getlocal(state, level, watch.localIndex);
        if (!name)
            continue;
        const TValue* current = state->top - 1;
        const bool changed = !watch.hasLast || !luaO_rawequalObj(&watch.last, current);
        const TValue previous = watch.last;
        const bool hadPrevious = watch.hasLast;
        const TValue updated = *current;
        watch.last = updated;
        watch.hasLast = true;
        lua_pop(state, 1);

        if (changed && hadPrevious)
        {
            fire(state, session, watch, "write", [&](lua_State* target, int context) {
                lua_checkstack(target, 2);
                setobj2s(target, target->top, &updated);
                target->top++;
                lua_setfield(target, context, "__value");
                setobj2s(target, target->top, &previous);
                target->top++;
                lua_setfield(target, context, "old");
            });
        }
    }

    // --- table and global access via store/load opcodes ------------------
    bool haveDataWatches = false;
    for (const Watch& watch : session.registry->watches)
        if (watch.enabled && (watch.kind == Kind::Table || watch.kind == Kind::GlobalVar))
            haveDataWatches = true;
    if (!haveDataWatches)
        return;

    const Instruction aux = pc[1];
    const TValue* tableSlot = nullptr;
    std::string key;
    const TValue* newValue = nullptr;
    bool isWrite = false;
    bool isRead = false;
    bool isGlobal = false;

    switch (opcode)
    {
    case LOP_SETTABLEKS:
        isWrite = true;
        tableSlot = registerAt(state, LUAU_INSN_B(instruction));
        key = constantString(proto, static_cast<int>(aux));
        newValue = registerAt(state, LUAU_INSN_A(instruction));
        break;
    case LOP_GETTABLEKS:
        isRead = true;
        tableSlot = registerAt(state, LUAU_INSN_B(instruction));
        key = constantString(proto, static_cast<int>(aux));
        break;
    case LOP_SETTABLEN:
        isWrite = true;
        tableSlot = registerAt(state, LUAU_INSN_B(instruction));
        key = std::to_string(LUAU_INSN_C(instruction) + 1);
        newValue = registerAt(state, LUAU_INSN_A(instruction));
        break;
    case LOP_GETTABLEN:
        isRead = true;
        tableSlot = registerAt(state, LUAU_INSN_B(instruction));
        key = std::to_string(LUAU_INSN_C(instruction) + 1);
        break;
    case LOP_SETTABLE:
        isWrite = true;
        tableSlot = registerAt(state, LUAU_INSN_B(instruction));
        newValue = registerAt(state, LUAU_INSN_A(instruction));
        break;
    case LOP_GETTABLE:
        isRead = true;
        tableSlot = registerAt(state, LUAU_INSN_B(instruction));
        break;
    case LOP_SETGLOBAL:
        isWrite = true;
        isGlobal = true;
        key = constantString(proto, static_cast<int>(aux));
        newValue = registerAt(state, LUAU_INSN_A(instruction));
        break;
    case LOP_GETGLOBAL:
        isRead = true;
        isGlobal = true;
        key = constantString(proto, static_cast<int>(aux));
        break;
    default:
        return;
    }

    const void* tablePointer = nullptr;
    if (!isGlobal)
    {
        if (!tableSlot)
            return;
        if (ttistable(tableSlot))
            tablePointer = hvalue(tableSlot);
        else if (ttisuserdata(tableSlot))
            tablePointer = uvalue(tableSlot);
        else
            return;
    }

    // Copy the values out ONCE, before any stop: building a context -- and the
    // callback itself -- can reallocate the stack these point into. Copying
    // per registration read them through the stale pointers from the second
    // matching registration on.
    TValue accessValue{};
    const bool accessHasValue = newValue != nullptr;
    if (accessHasValue)
        accessValue = *newValue;
    TValue accessTarget{};
    const bool accessHasTarget = tableSlot != nullptr;
    if (accessHasTarget)
        accessTarget = *tableSlot;
    newValue = nullptr;
    tableSlot = nullptr;

    for (Watch& watch : session.registry->watches)
    {
        if (!watch.enabled)
            continue;
        if (isWrite && !wantsWrite(watch.access))
            continue;
        if (isRead && !wantsRead(watch.access))
            continue;
        // connect("watch", ..., fn) restricts the registration to accesses made
        // from inside one function.
        if (watch.targetFunction && watch.targetFunction != currentFunctionPointer(state))
            continue;

        if (watch.kind == Kind::GlobalVar && isGlobal)
        {
            if (watch.name != key)
                continue;
        }
        else if (watch.kind == Kind::Table && !isGlobal)
        {
            if (watch.pointer != tablePointer)
                continue;
        }
        else
        {
            continue;
        }

        // The copies taken before the loop (accessValue, accessTarget).
        const std::string capturedKey = key;
        const TValue capturedValue = accessValue;
        const bool haveValue = accessHasValue;
        const TValue capturedTarget = accessTarget;
        const bool haveTarget = accessHasTarget;
        const int sourceRegister = isWrite ? LUAU_INSN_A(instruction) : -1;

        fire(state, session, watch, isWrite ? "write" : "read",
            [&](lua_State* target, int context) {
                lua_pushlstring(target, capturedKey.data(), capturedKey.size());
                lua_setfield(target, context, "key");
                if (haveValue)
                {
                    lua_checkstack(target, 1);
                    setobj2s(target, target->top, &capturedValue);
                    target->top++;
                    lua_setfield(target, context, "__value");
                }
                if (haveTarget)
                {
                    lua_checkstack(target, 1);
                    setobj2s(target, target->top, &capturedTarget);
                    target->top++;
                    lua_setfield(target, context, "target");
                }
                if (sourceRegister >= 0)
                {
                    // Lets context.value = x rewrite the pending store.
                    lua_pushinteger(target, sourceRegister);
                    lua_setfield(target, context, "__valueregister");
                }
            });
    }
}

// Installed alongside whatever the runtime already had. The interrupt fires at
// loop back edges and calls, which is how a thread that is not being stepped
// still notices that the run has been torn down.
void Debugger::Impl::onInterrupt(lua_State* state, int gc)
{
    Debugger* debugger = gActive;
    Impl* impl = debugger ? debugger->implForCallbacks() : nullptr;
    if (impl && impl->previousInterrupt)
        impl->previousInterrupt(state, gc);
    if (gc < 0 && impl && !impl->threadEndCallbacks.empty() && !impl->elevated)
        impl->pollThreadEnds(state);
    if (gc >= 0 || !impl || !impl->hardExit)
        return;
    // Not while the callback that asked for it is still on the stack.
    if (impl->elevated)
        return;
    luaL_error(state, "%s", impl->hardExitReason.c_str());
}

void Debugger::Impl::chainInterrupt(lua_State* state)
{
    lua_Callbacks* callbacks = lua_callbacks(state);
    if (callbacks->interrupt == &Impl::onInterrupt)
        return;
    previousInterrupt = callbacks->interrupt;
    callbacks->interrupt = &Impl::onInterrupt;
}

namespace
{
// *** GIVE THE GUEST'S STACK BACK. *** Callbacks run on the program's own thread,
// so a callback that calls a Lua function deepens that thread's call chain, and
// Luau grows the stack and CallInfo arrays -- charged to the THREAD's memory
// category, which is the guest's. They never shrink back on their own, so the
// guest's heap read 800 bytes larger after a single line stop. On leaving the
// stop, anything the debugger grew is shrunk back to its size on entry.
//
// Only where a reallocation is already possible: a callback in the step hook
// can grow the stack arbitrarily, so the interpreter reloads its stack pointers
// after the hook returns, and a shrink is the same kind of reallocation. Not on
// the protected-error path, which runs during unwinding.
class GuestStackGuard
{
public:
    explicit GuestStackGuard(lua_State* state)
        : state_(state)
        , stack_(state ? state->stacksize - EXTRA_STACK : 0)
        , callInfos_(state ? state->size_ci : 0)
    {
    }

    ~GuestStackGuard()
    {
        // This runs on EVERY instruction under the step hook, so the common
        // case -- nothing grew -- must cost two compares, not a frame walk.
        if (!state_
            || (state_->stacksize - EXTRA_STACK <= stack_ && state_->size_ci <= callInfos_))
            return;
        // In use: the deepest top any live frame claims (as lgc's shrinkstack).
        StkId limit = state_->top;
        for (CallInfo* ci = state_->base_ci; ci <= state_->ci; ++ci)
            if (limit < ci->top)
                limit = ci->top;
        const int stackUsed = static_cast<int>(limit - state_->stack);
        const int callInfosUsed = static_cast<int>(state_->ci - state_->base_ci) + 1;
        if (state_->size_ci > callInfos_ && callInfosUsed <= callInfos_)
            luaD_reallocCI(state_, callInfos_);
        if (state_->stacksize - EXTRA_STACK > stack_ && stackUsed <= stack_)
            luaD_reallocstack(state_, stack_, 0);
    }

    GuestStackGuard(const GuestStackGuard&) = delete;
    GuestStackGuard& operator=(const GuestStackGuard&) = delete;

private:
    lua_State* state_;
    int stack_;
    int callInfos_;
};
} // namespace

void Debugger::Impl::onDebugStep(lua_State* state, lua_Debug* ar)
{
    // A speculative path (symbolic.jcc) is executing state that will be
    // thrown away. Only the symbolic engine sees it: no registration fires, the
    // env log is not chained, and nothing here may allocate in the guest's
    // category.
    if (symbolic::speculating())
    {
        DebuggerAllocationScope allocation(state);
        symbolic::beforeInstruction(state);
        // The probe's own jumps and callbacks, as deep as nesting allows.
        symbolic::afterInstruction(state);
        return;
    }
    Debugger* debugger = gActive;
    Impl* impl = debugger ? debugger->implForCallbacks() : nullptr;
    if (impl && impl->previousDebugStep)
        impl->previousDebugStep(state, ar);
    if (!impl)
        return;
    // Everything the per-instruction work allocates (watch resolution, value
    // comparison, stops) is the debugger's: hidden, and off the guest's GC pace.
    // The stack guard is declared first so it runs last, after the scope.
    GuestStackGuard stackGuard(state);
    // Then what xdebug.interrupt and xdebug.fire_signal asked for: once the
    // scope below has ended, so a fired signal's handlers are the guest's own
    // threads, in its memory category and outside any debugger callback (the
    // engine and the registrations see them). Not while an error unwinds the
    // step.
    struct FireQueued
    {
        Impl* impl;
        lua_State* state;
        int exceptions = std::uncaught_exceptions();
        ~FireQueued()
        {
            if (std::uncaught_exceptions() == exceptions && impl->deferredWork())
                impl->flushDeferred(state);
        }
    } fireQueued{impl, state};
    DebuggerAllocationScope allocation(state);

    if (impl->hardExit && !impl->elevated)
        luaL_error(state, "%s", impl->hardExitReason.c_str());

    // An exit() an interrupt asked for while this thread was suspended: it
    // unwinds now, the first thing the thread does.
    if (Session* exiting = impl->existingSession(state); exiting && exiting->pendingExit && !exiting->inCallback)
    {
        exiting->pendingExit = false;
        const std::string message = exiting->exitMessage;
        std::fwrite(message.data(), 1, message.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
        lua_pushlstring(state, message.data(), message.size());
        lua_error(state);
    }

    // The symbolic engine decodes the instruction before any registration
    // fires, so a handler sees this instruction's symbols and can call
    // symbolic.symbolize / symbolic.jcc on it.
    symbolic::beforeInstruction(state);

    Session* session = impl->existingSession(state);
    if (!session)
    {
        // First instruction this thread executes under stepping. If a script
        // was named on the command line and has not run yet, run it here so it
        // can arm its breakpoints -- that is what makes the setup a Lua problem
        // instead of a command-line one.
        if (impl->initialCallbackPath.empty() && impl->registry.watches.empty())
            return;
        Session& fresh = impl->sessionFor(state);
        impl->seedSession(state, fresh);
        if (!impl->setupComplete && !impl->initialCallbackPath.empty())
        {
            impl->runInit(state, fresh);
            return;
        }
        // Any other thread -- a coroutine, a scheduler task -- is dispatched
        // from its very first instruction: the registrations are every
        // thread's, and this one is not a moment late for them.
        session = &fresh;
    }
    if (!impl->setupComplete && !impl->initialCallbackPath.empty())
    {
        impl->runInit(state, *session);
        return;
    }
    impl->step(state, *session);
    if (!impl->threadEndCallbacks.empty() && !impl->elevated)
        impl->pollThreadEnds(state);
    // A jcc exploration a handler asked for runs here, once every handler for
    // the instruction has returned and the guest frame is on top again.
    symbolic::afterInstruction(state);
    // Timers last: after every symbolic and registration event for this
    // instruction has been delivered and has completed.
    impl->checkTimers(state, *session);
}

// What a stop queued for the end of its step: interrupts first, then events;
// an interrupt's callback may queue more of either.
void Debugger::Impl::flushDeferred(lua_State* state)
{
    for (int round = 0; round < 16 && deferredWork(); ++round)
    {
        if (hardExit || symbolic::speculating() || debuggerInCallback())
            return;
        if (!pendingInterrupts.empty())
            deliverInterrupts(state);
        if (!pendingFires.empty())
            flushFiredSignals(state);
    }
}

namespace
{
// Every guest thread with a Lua frame to stop in that has not finished, the
// running one first. Threads the debugger made (a probe's, its own) are not
// the guest's.
struct ThreadWalk
{
    global_State* g = nullptr;
    bool sweeping = false;
    std::vector<lua_State*> threads;
};

bool collectThread(void* context, lua_Page* page, GCObject* o)
{
    (void)page;
    ThreadWalk& walk = *static_cast<ThreadWalk*>(context);
    if (o->gch.tt != LUA_TTHREAD || (walk.sweeping && isdead(walk.g, o)) || o->gch.memcat == kDebuggerMemoryCategory)
        return false;
    walk.threads.push_back(gco2th(o));
    return false;
}

// Every guest thread that exists, stepping from its next entry into the VM.
// The registrations are every thread's, so a coroutine or task created before
// one that needs stepping was connected -- from a thread that was not stepping
// -- would otherwise run past it unseen. New threads inherit the flag from the
// thread that creates them (lua_newthread), and the global state is armed too
// for the ones made from it.
void armGuestThreads(lua_State* state)
{
    ThreadWalk walk;
    walk.g = state->global;
    walk.sweeping = walk.g->gcstate == GCSsweep;
    luaM_visitgco(state, &walk, &collectThread);
    for (lua_State* thread : walk.threads)
        lua_singlestep(thread, 1);
    lua_singlestep(state, 1);
    lua_singlestep(state->global->mainthread, 1);
}

std::vector<lua_State*> interruptibleThreads(lua_State* state)
{
    ThreadWalk walk;
    walk.g = state->global;
    walk.sweeping = walk.g->gcstate == GCSsweep;
    luaM_visitgco(state, &walk, &collectThread);
    std::vector<lua_State*> result{state};
    for (lua_State* thread : walk.threads)
    {
        if (thread == state || thread->ci == thread->base_ci)
            continue;
        const int status = lua_costatus(state, thread);
        if (status == LUA_COFIN || status == LUA_COERR)
            continue;
        result.push_back(thread);
    }
    return result;
}
} // namespace

// *** xdebug.interrupt: EVERY THREAD (OR ONE) STOPS, IN TURN. *** (owner,
// 2026-10-12) Delivered once the callback that asked has returned, at the end
// of the step: the running thread stops where it stands, as any stop; a
// thread that is not running -- suspended in a yield, parked in the
// scheduler, or waiting in the resume of the thread that runs -- stops where
// it waits, with its callback run on its own stack, made the running thread
// for the duration. Each callback(context) is a stop of its thread: frames,
// locals, registers, writable as always. Then every thread goes on as it
// would have: the running one with its next operation, the others when they
// are resumed.
void Debugger::Impl::deliverInterrupts(lua_State* state)
{
    std::vector<InterruptRequest> requests = std::move(pendingInterrupts);
    pendingInterrupts.clear();
    for (const InterruptRequest& request : requests)
    {
        std::vector<lua_State*> targets;
        if (request.threadRef == LUA_NOREF)
        {
            targets = interruptibleThreads(state);
        }
        else
        {
            debuggerGetRef(state, request.threadRef);
            lua_State* thread = lua_tothread(state, -1);
            lua_pop(state, 1);
            if (thread)
                targets.push_back(thread);
        }
        // The threads stay referenced on the stack while they are interrupted.
        {
            DebuggerAllocationScope allocation(state);
            lua_checkstack(state, static_cast<int>(targets.size()) + 1);
            for (lua_State* thread : targets)
            {
                setthvalue(state, state->top, thread);
                state->top++;
            }
        }
        const int anchored = lua_gettop(state) - static_cast<int>(targets.size());
        for (lua_State* thread : targets)
            interruptThread(state, thread, request);
        lua_settop(state, anchored);
        if (request.threadRef != LUA_NOREF)
            debuggerUnref(state, request.threadRef);
        // the callback stays referenced: context.step() may re-invoke it
    }
}

void Debugger::Impl::interruptThread(lua_State* state, lua_State* thread, const InterruptRequest& request)
{
    if (thread != state)
    {
        if (thread->ci == thread->base_ci)
            return; // never started, or nothing left to stop in
        const int status = lua_costatus(state, thread);
        if (status == LUA_COFIN || status == LUA_COERR)
            return;
    }
    Session& session = sessionFor(thread);
    if (session.inCallback || session.fireDepth >= 4)
        return; // already stopped, in the debugger's hands
    const char* status = thread == state ? "running"
                         : thread->status == LUA_YIELD ? "suspended"
                                                       : "normal";
    Watch watch;
    watch.id = request.id;
    watch.kind = Kind::Interrupt;
    watch.callbackRef = request.callbackRef;
    watch.name = "interrupt";
    const auto decorate = [&](lua_State* on, int context) {
        lua_createtable(on, 0, 3);
        lua_pushinteger(on, request.id);
        lua_setfield(on, -2, "id");
        lua_pushstring(on, status);
        lua_setfield(on, -2, "status");
        lua_pushboolean(on, request.threadRef == LUA_NOREF);
        lua_setfield(on, -2, "all");
        lua_setfield(on, context, "interrupt");
    };
    if (thread == state)
    {
        fire(state, session, watch, "interrupt", decorate);
        return;
    }
    // A thread that is not running is made the running one for the callback:
    // active (the collector's barriers assume it), not yielded, and given back
    // exactly as it was, its stack too.
    GuestStackGuard stackGuard(thread);
    const std::uint8_t savedStatus = thread->status;
    const bool savedActive = thread->isactive;
    thread->status = LUA_OK;
    thread->isactive = true;
    luaC_threadbarrier(thread);
    session.deferExit = true;
    try
    {
        fire(thread, session, watch, "interrupt", decorate);
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "xdebug.interrupt: %s\n", error.what());
    }
    session.deferExit = false;
    thread->status = savedStatus;
    thread->isactive = savedActive;
}

namespace
{
// One queued xdebug.fire_signal, fired on `state`: Environment::fireSignalNow
// with the signal and arguments the request packed, the handlers each on a new
// thread in the guest's memory category.
void fireQueuedSignal(lua_State* state, int ref)
{
    const int top = lua_gettop(state);
    int count = 0;
    {
        DebuggerAllocationScope allocation(state);
        const Debugger* debugger = Debugger::active();
        if (!debugger || debugger->hardExitRequested())
        {
            debuggerUnref(state, ref);
            return;
        }
        lua_pushcfunction(state, &Environment::fireSignalNow, "fire_signal");
        debuggerGetRef(state, ref);
        const int packed = lua_gettop(state);
        lua_rawgeti(state, packed, 0);
        count = static_cast<int>(lua_tointeger(state, -1));
        lua_pop(state, 1);
        lua_checkstack(state, count + 2);
        for (int i = 1; i <= count; ++i)
            lua_rawgeti(state, packed, i);
        lua_remove(state, packed);
        debuggerUnref(state, ref);
    }
    if (lua_pcall(state, count, 0, 0) != LUA_OK)
        std::fprintf(stderr, "%s\n", lua_tostring(state, -1) ? lua_tostring(state, -1) : "xdebug.fire_signal: error");
    lua_settop(state, top);
}
} // namespace

// *** xdebug.fire_signal: THE SIGNAL FIRES AT THE SCHEDULER'S NEXT STEP. ***
// (owner, 2026-10-14; as xdebug.fire_event did, D3 2026-10-12) Fired inside a
// callback -- firesignal from a setup does exactly that -- the handlers are
// the debugger's own traffic: the engine skips it (measured: 0 instructions,
// nothing symbolized), no registration fires on it, and they allocate in the
// debugger's category for the rest of their lives. Fired at the end of the
// step that asked, they would still run between two of the guest's
// instructions and on its native stack: a fire asked for from a fired handler
// nests a level deeper each time (about 300 ended the process with
// 0xC00000FD), and one landing inside a Luraph VM's lazy decoding of an
// instruction runs the handlers on a half-decoded instruction. So a request
// is handed to the scheduler (Environment::fireSignalLater) and fires at its
// next step, between thread resumes, as the engine fires one.
void Debugger::Impl::flushFiredSignals(lua_State* state)
{
    if (hardExit || symbolic::speculating() || debuggerInCallback())
        return;
    std::vector<int> fires = std::move(pendingFires);
    pendingFires.clear();
    for (const int ref : fires)
    {
        const int top = lua_gettop(state);
        bool later = false;
        {
            DebuggerAllocationScope allocation(state);
            debuggerGetRef(state, ref);
            lua_rawgeti(state, -1, 1);
            later = Environment::fireSignalLater(state, lua_gettop(state), [ref](lua_State* L) { fireQueuedSignal(L, ref); });
        }
        lua_settop(state, top);
        // no scheduler to wait for: now
        if (!later)
            fireQueuedSignal(state, ref);
    }
}

void Debugger::Impl::checkTimers(lua_State* state, Session& session)
{
    if (timers.empty() || session.inCallback || symbolic::speculating() || debuggerInCallback())
        return;
    // Only the guest's own instructions count; a hook body is the operator's.
    if (state->ci == state->base_ci || !ttisfunction(state->ci->func))
        return;
    const Closure* running = clvalue(state->ci->func);
    if (running->isC || running->l.p->memcat == kDebuggerMemoryCategory)
        return;

    // A handler may connect or disconnect timers, so walk a snapshot of ids.
    std::vector<int> ids;
    ids.reserve(timers.size());
    for (const TimerRegistration& timer : timers)
        ids.push_back(timer.id);
    for (const int id : ids)
    {
        auto it = std::find_if(timers.begin(), timers.end(), [&](const TimerRegistration& t) { return t.id == id; });
        if (it == timers.end())
            continue;
        TimerRegistration& timer = *it;
        ++timer.counted;
        bool due = false;
        double elapsedMs = 0;
        if (!timer.clock)
        {
            due = static_cast<double>(timer.counted) >= timer.amount;
        }
        else if ((timer.counted & 63) == 0)
        {
            // The clock is read every 64 instructions, not on each one.
            const auto now = std::chrono::steady_clock::now();
            elapsedMs = std::chrono::duration<double, std::milli>(now - timer.last).count();
            due = elapsedMs >= timer.amount;
        }
        if (!due)
            continue;
        const auto now = std::chrono::steady_clock::now();
        if (!timer.clock)
            elapsedMs = std::chrono::duration<double, std::milli>(now - timer.last).count();
        const std::uint64_t counted = timer.counted;
        const double amount = timer.amount;
        const bool clock = timer.clock;
        timer.counted = 0;
        timer.last = now;
        ++timer.hits;

        Watch watch;
        watch.id = timer.id;
        watch.kind = Kind::Timer;
        watch.name = clock ? "clock" : "count";
        watch.callbackRef = timer.callbackRef;
        watch.hits = timer.hits - 1; // fire() counts this one
        fire(state, session, watch, "timer", [&](lua_State* target, int context) {
            lua_pushstring(target, clock ? "clock" : "count");
            lua_setfield(target, context, "mode");
            lua_pushnumber(target, amount);
            lua_setfield(target, context, "amount");
            lua_pushnumber(target, elapsedMs);
            lua_setfield(target, context, "elapsed");
            lua_pushnumber(target, static_cast<double>(counted));
            lua_setfield(target, context, "instructions");
        });
    }
}

// The one-shot setup: run the --debugger script exactly once, before the guest.
// It calls xdebug.connect(...) to register handlers; it is never re-entered.
// Runs at callback elevation so its hookfunc/connect calls are the debugger's.
void Debugger::Impl::runInit(lua_State* state, Session& session)
{
    if (setupComplete || session.inCallback || setupScriptRef == LUA_NOREF)
        return;
    DebuggerAllocationScope allocation(state);
    setupComplete = true;
    session.setupDone = true;

    ++gDebuggerCallbackDepth;
    elevated = true;
    session.inCallback = true;
    const int restore = lua_gettop(state);

    debuggerGetRef(state, setupScriptRef);
    if (lua_pcall(state, 0, 0, 0) != LUA_OK)
    {
        std::fprintf(stderr, "debugger setup error: %s\n", lua_tostring(state, -1));
        lua_pop(state, 1);
    }

    lua_settop(state, restore);
    session.inCallback = false;
    elevated = false;
    --gDebuggerCallbackDepth;

    if (needsStepping(session))
        enableStepping(state, session);
}

// --------------------------------------------------------------- Lua surface

namespace
{
Session* sessionOf(lua_State* state, bool create)
{
    Debugger::Impl* impl = activeImpl();
    if (!impl)
        return nullptr;
    if (!create)
        return impl->existingSession(state);
    Session& session = impl->sessionFor(state);
    impl->seedSession(state, session);
    return &session;
}

Access parseAccess(lua_State* state, int index, const char* field)
{
    lua_getfield(state, index, field);
    const std::string value = lua_isstring(state, -1) ? lua_tostring(state, -1) : "write";
    lua_pop(state, 1);
    if (value == "read") return Access::Read;
    if (value == "both" || value == "readwrite") return Access::Both;
    return Access::Write;
}

std::string stringField(lua_State* state, int index, const char* field)
{
    lua_getfield(state, index, field);
    std::string value;
    if (lua_isstring(state, -1))
    {
        std::size_t length = 0;
        const char* text = lua_tolstring(state, -1, &length);
        value.assign(text, length);
    }
    lua_pop(state, 1);
    return value;
}

int integerField(lua_State* state, int index, const char* field, int fallback)
{
    lua_getfield(state, index, field);
    const int value = lua_isnumber(state, -1) ? static_cast<int>(lua_tointeger(state, -1)) : fallback;
    lua_pop(state, 1);
    return value;
}

// Find `name` as a local, then as a global, leaving its value on the stack.
// `defaultFirstLevel` is where the search starts when no level was requested.
// Called from a C entry point that is one frame above the script, it is 1;
// called from the step hook -- which pushes no frame -- the script is level 0.
int resolveName(lua_State* state, const std::string& name, int requestedLevel, int* localIndex,
    int defaultFirstLevel)
{
    const int firstLevel = requestedLevel >= 0 ? requestedLevel : defaultFirstLevel;
    const int lastLevel = requestedLevel >= 0 ? requestedLevel : 100;

    for (int level = firstLevel; level <= lastLevel; ++level)
    {
        lua_Debug probe{};
        if (lua_getinfo(state, level, "s", &probe) == 0)
            break;
        for (int index = 1; index <= 255; ++index)
        {
            const char* found = lua_getlocal(state, level, index);
            if (!found)
                break;
            if (name == found)
            {
                if (localIndex)
                    *localIndex = index;
                return level;
            }
            lua_pop(state, 1);
        }
    }

    lua_getglobal(state, name.c_str());
    if (!lua_isnil(state, -1))
        return 0;
    lua_pop(state, 1);
    return -1;
}

// Bind a watch to the value on top of the stack. Pops nothing.
void bindWatchTarget(lua_State* state, Watch& watch, int level, int localIndex)
{
    if (watch.kind == Kind::Variable)
    {
        watch.localIndex = localIndex;
        watch.frameDepth = static_cast<int>(state->ci - state->base_ci) - level;
        // a frame of THIS thread's stack (see Watch::boundThread)
        watch.boundThread = state;
        watch.last = *(state->top - 1);
        watch.hasLast = true;
    }
    else
    {
        const TValue* value = state->top - 1;
        if (const void* instance = instanceIdentity(state, -1))
            watch.pointer = instance;
        else if (lua_isbuffer(state, -1))
        {
            std::size_t length = 0;
            watch.pointer = lua_tobuffer(state, -1, &length);
        }
        else if (ttistable(value))
            watch.pointer = hvalue(value);
        else if (ttisuserdata(value))
            watch.pointer = uvalue(value);
        else
            watch.pointer = lua_topointer(state, -1);
    }
    watch.level = level;
    watch.pending = false;
}

// xdebug.getfenv() -- the environment the debugged script runs in, not the
// debugger's own. The callback executes on the same thread with its own
// environment swapped in, so the script's is reached through the thread rather
// than through getfenv(), which would answer for the callback.
// Walk the environment chain of `thread`, pushing each table onto `state`.
// Returns how many were pushed, innermost first.
int pushEnvironmentChain(lua_State* state, lua_State* thread)
{
    lua_pushthread(thread);
    lua_xmove(thread, state, 1);
    lua_getfenv(state, -1);
    lua_remove(state, -2);

    int count = 0;
    for (int depth = 0; depth < 8 && lua_istable(state, -1); ++depth)
    {
        ++count;
        if (!lua_getmetatable(state, -1))
            break;
        lua_getfield(state, -1, "__index");
        lua_remove(state, -2);
        if (!lua_istable(state, -1))
        {
            lua_pop(state, 1);
            break;
        }
    }
    return count;
}

int lFullEnvNext(lua_State* state)
{
    luaL_checktype(state, 1, LUA_TTABLE);
    lua_settop(state, 2);
    if (lua_next(state, 1))
        return 2;
    lua_pushnil(state);
    return 1;
}

// __index: read straight through the real chain.
int lFullEnvIndex(lua_State* state)
{
    lua_pushvalue(state, lua_upvalueindex(1)); // the thread's own env table
    lua_pushvalue(state, 2);
    lua_gettable(state, -2);
    return 1;
}

// *** A WRITE RETIRES THE IMPORT CACHE. *** Luau resolves a global into a
// constant slot when the code is loaded, and LOP_GETIMPORT keeps serving it
// while the environment is safeenv: `env.print = nil` went unseen until it was
// cleared. Cleared at the first write (owner, 2026-10-12), not when the view
// is handed out or a stop builds context.env: a cleared safeenv also turns the
// guest's FASTCALL builtins into real calls -- a frame each, which a loader
// recursing to the depth limit counts -- and every stop cleared it. Clearing
// is retroactive, so call sites compiled before the write observe it.
void retireImportCache(lua_State* state, int threadEnv, int written)
{
    ++gImportCacheRetirements;
    lua_setsafeenv(state, written, false);
    if (written != threadEnv)
        lua_setsafeenv(state, threadEnv, false);
    lua_setsafeenv(state, LUA_GLOBALSINDEX, false);
}

// __newindex: write to the table that actually owns the name, so assigning nil
// removes it instead of doing nothing. A name nobody owns becomes a new global
// on the thread's own environment.
int lFullEnvNewIndex(lua_State* state)
{
    lua_State* thread = lua_tothread(state, lua_upvalueindex(2));
    if (!thread)
        return 0;

    const int chain = pushEnvironmentChain(state, thread);
    const int first = lua_gettop(state) - chain + 1;
    for (int level = first; level <= first + chain - 1; ++level)
    {
        lua_pushvalue(state, 2);
        lua_rawget(state, level);
        const bool owns = !lua_isnil(state, -1);
        lua_pop(state, 1);
        if (!owns)
            continue;
        const bool readonly = lua_getreadonly(state, level) != 0;
        if (readonly)
            lua_setreadonly(state, level, false);
        lua_pushvalue(state, 2);
        lua_pushvalue(state, 3);
        lua_rawset(state, level);
        if (readonly)
            lua_setreadonly(state, level, true);
        retireImportCache(state, first, level);
        lua_settop(state, first - 1);
        return 0;
    }

    // Nobody owns it: define it on the thread's own environment.
    lua_pushvalue(state, 2);
    lua_pushvalue(state, 3);
    lua_rawset(state, first);
    retireImportCache(state, first, first);
    lua_settop(state, first - 1);
    return 0;
}

// __iter: hand back a flattened snapshot of every name the chain can reach, so
// `for key, value in xdebug.getfenv()` lists the whole environment. Luau's
// pairs() consults neither __iter nor __pairs, so a live view cannot be walked
// with pairs -- see the note in docs/DEBUGGER.md.
int lFullEnvIter(lua_State* state)
{
    lua_State* thread = lua_tothread(state, lua_upvalueindex(2));
    if (!thread)
    {
        lua_pushnil(state);
        return 1;
    }

    const int chain = pushEnvironmentChain(state, thread);
    const int first = lua_gettop(state) - chain + 1;

    lua_newtable(state);
    const int flat = lua_gettop(state);
    for (int level = first + chain - 1; level >= first; --level)
    {
        lua_pushnil(state);
        while (lua_next(state, level) != 0)
        {
            lua_pushvalue(state, -2);
            lua_pushvalue(state, -2);
            lua_rawset(state, flat);
            lua_pop(state, 1);
        }
    }

    lua_pushcfunction(state, &lFullEnvNext, "next");
    lua_pushvalue(state, flat);
    lua_pushnil(state);
    return 3;
}

// Build the full-access environment proxy: reads resolve through the whole
// chain, writes reach the table that OWNS the name, and generalized iteration
// lists everything. `envIndex` is the thread's own environment on the stack and
// `thread` is whose chain to walk.
//
// *** THE PROXY IS THE POINT, NOT A CONVENIENCE. *** This host splits the
// globals across a chain -- the globals table itself is empty and names live in
// the genv/renv tables behind __index -- so a RAW write to the environment
// silently does nothing: rawget finds no `print` to overwrite and the read
// still resolves through the metatable to the owner. Only a proxy whose
// __newindex walks the chain can actually remove or replace a name.
void pushFullEnvProxy(lua_State* state, int envIndex, lua_State* thread)
{
    lua_newtable(state); // the proxy itself stays empty so __newindex always fires
    lua_newtable(state);
    lua_pushvalue(state, envIndex);
    lua_pushthread(thread);
    if (thread != state)
        lua_xmove(thread, state, 1);
    lua_pushcclosure(state, &lFullEnvIndex, "__index", 2);
    lua_setfield(state, -2, "__index");
    lua_pushvalue(state, envIndex);
    lua_pushthread(thread);
    if (thread != state)
        lua_xmove(thread, state, 1);
    lua_pushcclosure(state, &lFullEnvNewIndex, "__newindex", 2);
    lua_setfield(state, -2, "__newindex");
    lua_pushvalue(state, envIndex);
    lua_pushthread(thread);
    if (thread != state)
        lua_xmove(thread, state, 1);
    lua_pushcclosure(state, &lFullEnvIter, "__iter", 2);
    lua_setfield(state, -2, "__iter");
    lua_setmetatable(state, -2);
}

int lScriptEnv(lua_State* state)
{
    // A full-access reference to the debugged environment: reads resolve
    // through the real chain, writes reach the table that owns the name (so
    // assigning nil removes it), and generalized iteration lists everything.
    lua_pushthread(state);
    lua_getfenv(state, -1);
    const int scriptEnv = lua_gettop(state);

    pushFullEnvProxy(state, scriptEnv, state);

    lua_replace(state, scriptEnv);
    lua_settop(state, scriptEnv);

    // *** A WRITE THROUGH THIS VIEW RETIRES THE IMPORT CACHE. *** The
    // __newindex above really does reach the table that owns a name, so
    // `env.print = nil` removes it -- and the guest went on calling print
    // anyway, because Luau had already resolved that global into a constant
    // slot at load time and LOP_GETIMPORT keeps serving it while the
    // environment is safeenv. The same defect as getgenv()/getrenv() had, and
    // the same fix -- made at the first write (retireImportCache), not here:
    // handing out the view alone must not change what the guest runs.
    //
    // Found by REGISTERING A TEST THAT HAD NEVER RUN. tests/debugger_env_runtime
    // asserts `TARGET print-callable=false`; it was tracked, its fixtures were
    // tracked, and no add_test referenced it.
    return 1;
}

} // namespace

// ------------------------------------------------------------------ Debugger

Debugger::Debugger(lua_State* globalState, CompileCallback compile)
    : impl_(std::make_unique<Impl>())
{
    impl_->globalState = globalState;
    impl_->compile = std::move(compile);
    gActive = this;
}

Debugger::~Debugger()
{
    if (gActive == this)
    {
        gActive = nullptr;
        custom_luau_line_spoofing = false;
    }
}

Debugger* Debugger::active()
{
    return gActive;
}

bool Debugger::callbackElevated() const
{
    return impl_->elevated;
}

bool Debugger::hardExitRequested() const
{
    return impl_->hardExit;
}

const std::string& Debugger::hardExitReason() const
{
    return impl_->hardExitReason;
}

void Debugger::setInitialCallbackPath(std::string path)
{
    impl_->initialCallbackPath = std::move(path);
}

// Decode the instruction that raised, so the callback can see WHAT was being
// operated on rather than only the message. `cause` is the object the operation
// was applied to -- the table, the callee, the left operand -- and `parameters`
// is the array of operands that went with it.
void Debugger::Impl::describeFailingInstruction(lua_State* state, int contextIndex)
{
    CallInfo* ci = nullptr;
    Proto* proto = nullptr;
    for (CallInfo* frame = state->ci; frame > state->base_ci; --frame)
    {
        if (!ttisfunction(frame->func))
            continue;
        Closure* closure = clvalue(frame->func);
        if (closure->isC || !closure->l.p)
            continue;
        ci = frame;
        proto = closure->l.p;
        break;
    }
    if (!ci || !proto || !ci->savedpc)
        return;

    // Which instruction savedpc points at depends on how the error was
    // raised: some paths have already advanced past it, some have not. Pick
    // whichever candidate decodes to an operation this can describe.
    const auto describable = [](int op) {
        switch (op)
        {
        case LOP_SETTABLE: case LOP_GETTABLE:
        case LOP_SETTABLEKS: case LOP_GETTABLEKS:
        case LOP_SETTABLEN: case LOP_GETTABLEN:
        case LOP_CALL: case LOP_NAMECALL:
        case LOP_ADD: case LOP_SUB: case LOP_MUL: case LOP_DIV:
        case LOP_MOD: case LOP_POW: case LOP_IDIV:
        // The K forms are what `x + 5` compiles to -- the commonest arithmetic
        // there is. Leaving them out made every constant-operand failure decode
        // as noise, so the walk below skipped past the real instruction.
        case LOP_ADDK: case LOP_SUBK: case LOP_MULK: case LOP_DIVK:
        case LOP_MODK: case LOP_POWK: case LOP_IDIVK:
        case LOP_SUBRK: case LOP_DIVRK:
        case LOP_CONCAT: case LOP_JUMPIFLT: case LOP_JUMPIFLE: case LOP_JUMPIFEQ:
        case LOP_JUMPIFNOTLT: case LOP_JUMPIFNOTLE: case LOP_JUMPIFNOTEQ:
        case LOP_LENGTH: case LOP_MINUS: case LOP_NOT:
            return true;
        default:
            return false;
        }
    };
    const Instruction* pc = ci->savedpc;
    if (!pc || pc <= proto->code)
        return;
    // Two-word instructions (GETTABLEKS and friends carry an aux word) leave
    // savedpc two back, where one step lands on the aux and decodes as noise.
    if (describable(LUAU_INSN_OP(pc[-1])))
        --pc;
    else if (pc - 2 >= proto->code && describable(LUAU_INSN_OP(pc[-2])))
        pc -= 2;
    else if (!describable(LUAU_INSN_OP(*pc)))
        --pc; // nothing decodes; report the conventional one
    const Instruction instruction = *pc;
    const int opcode = LUAU_INSN_OP(instruction);
    const StkId base = ci->base;

    const auto pushRegister = [&](int slot) {
        if (base + slot < ci->top)
            luaC_threadbarrier(state);
        if (base + slot < ci->top)
        {
            setobj(state, state->top, base + slot);
            state->top++;
        }
        else
        {
            lua_pushnil(state);
        }
    };
    const auto pushConstant = [&](int index) {
        if (index >= 0 && index < proto->sizek)
        {
            luaC_threadbarrier(state);
            setobj(state, state->top, &proto->k[index]);
            state->top++;
        }
        else
        {
            lua_pushnil(state);
        }
    };

    const char* operation = nullptr;
    // parameters is built as an array; cause is pushed separately.
    lua_newtable(state);
    const int parameters = lua_gettop(state);
    int written = 0;
    bool haveCause = false;

    switch (opcode)
    {
    case LOP_SETTABLE:
    case LOP_GETTABLE:
        operation = opcode == LOP_SETTABLE ? "settable" : "gettable";
        pushRegister(LUAU_INSN_B(instruction)); // the table
        haveCause = true;
        pushRegister(LUAU_INSN_C(instruction)); // the key
        lua_rawseti(state, parameters, ++written);
        if (opcode == LOP_SETTABLE)
        {
            pushRegister(LUAU_INSN_A(instruction)); // the value
            lua_rawseti(state, parameters, ++written);
        }
        break;
    case LOP_SETTABLEKS:
    case LOP_GETTABLEKS:
        operation = opcode == LOP_SETTABLEKS ? "settable" : "gettable";
        pushRegister(LUAU_INSN_B(instruction));
        haveCause = true;
        pushConstant(static_cast<int>(pc[1]));
        lua_rawseti(state, parameters, ++written);
        if (opcode == LOP_SETTABLEKS)
        {
            pushRegister(LUAU_INSN_A(instruction));
            lua_rawseti(state, parameters, ++written);
        }
        break;
    case LOP_SETTABLEN:
    case LOP_GETTABLEN:
        operation = opcode == LOP_SETTABLEN ? "settable" : "gettable";
        pushRegister(LUAU_INSN_B(instruction));
        haveCause = true;
        lua_pushinteger(state, LUAU_INSN_C(instruction) + 1);
        lua_rawseti(state, parameters, ++written);
        if (opcode == LOP_SETTABLEN)
        {
            pushRegister(LUAU_INSN_A(instruction));
            lua_rawseti(state, parameters, ++written);
        }
        break;
    case LOP_CALL:
    {
        operation = "call";
        const int function = LUAU_INSN_A(instruction);
        pushRegister(function); // the callee
        haveCause = true;
        const int argumentCount = LUAU_INSN_B(instruction) - 1;
        for (int index = 1; index <= argumentCount; ++index)
        {
            pushRegister(function + index);
            lua_rawseti(state, parameters, ++written);
        }
        break;
    }
    case LOP_NAMECALL:
        operation = "namecall";
        pushRegister(LUAU_INSN_B(instruction)); // the object
        haveCause = true;
        pushConstant(static_cast<int>(pc[1]));
        lua_rawseti(state, parameters, ++written);
        break;
    case LOP_ADD: case LOP_SUB: case LOP_MUL: case LOP_DIV:
    case LOP_MOD: case LOP_POW: case LOP_IDIV:
    case LOP_CONCAT:
        operation = "arith";
        pushRegister(LUAU_INSN_B(instruction));
        haveCause = true;
        pushRegister(LUAU_INSN_C(instruction));
        lua_rawseti(state, parameters, ++written);
        break;
    // B is the register, C indexes the constant table -- `{} + 5` reaches here,
    // not LOP_ADD, which is why it used to report no cause and no parameters.
    case LOP_ADDK: case LOP_SUBK: case LOP_MULK: case LOP_DIVK:
    case LOP_MODK: case LOP_POWK: case LOP_IDIVK:
        operation = "arith";
        pushRegister(LUAU_INSN_B(instruction)); // the register operand, on the left
        haveCause = true;
        pushConstant(LUAU_INSN_C(instruction)); // the constant operand
        lua_rawseti(state, parameters, ++written);
        break;
    // Reversed operands: B is the constant and it is on the left, so it is the
    // cause. `5 - t` compiles to this rather than to SUBK.
    case LOP_SUBRK: case LOP_DIVRK:
        operation = "arith";
        pushConstant(LUAU_INSN_B(instruction));
        haveCause = true;
        pushRegister(LUAU_INSN_C(instruction));
        lua_rawseti(state, parameters, ++written);
        break;
    // Comparisons address A and AUX, never B and C. Reading B/C reported
    // whichever unrelated registers happened to sit in those slots.
    case LOP_JUMPIFLT: case LOP_JUMPIFLE: case LOP_JUMPIFEQ:
    case LOP_JUMPIFNOTLT: case LOP_JUMPIFNOTLE: case LOP_JUMPIFNOTEQ:
        operation = "arith";
        pushRegister(LUAU_INSN_A(instruction)); // source register 1
        haveCause = true;
        pushRegister(static_cast<int>(pc[1])); // AUX: source register 2
        lua_rawseti(state, parameters, ++written);
        break;
    case LOP_LENGTH:
    case LOP_MINUS:
    case LOP_NOT:
        operation = "unary";
        pushRegister(LUAU_INSN_B(instruction));
        haveCause = true;
        break;
    default:
        break;
    }

    // Stack is [parameters, cause]: the cause has to come off first, or each
    // field receives the other's value.
    if (haveCause)
        lua_setfield(state, contextIndex, "cause");
    lua_pushinteger(state, written);
    lua_setfield(state, parameters, "n");
    lua_setfield(state, contextIndex, "parameters");
    if (operation)
    {
        lua_pushstring(state, operation);
        lua_setfield(state, contextIndex, "operation");
    }
    lua_pushinteger(state, static_cast<int>(pc - proto->code));
    lua_setfield(state, contextIndex, "pc");
    lua_pushinteger(state, opcode);
    lua_setfield(state, contextIndex, "opcode");
}

void Debugger::onError(lua_State* state, const char* message, bool protectedCall, bool threadEnded)
{
    // Every thread's errors are offered to the monitors, a coroutine's included
    // -- even one that never ran a stepped instruction (its body a C function).
    Session* session = &impl_->sessionFor(state);
    if (!session->enabled || session->inCallback)
        return;
    // *** NOT AN ERROR RAISED UNDER THE HOST. *** (owner, 2026-10-12) One
    // raised by the debugger's or the engine's own code -- a hook body, a
    // handler, a library function either called -- is not the guest's and is
    // not reported (src/luau_patch/CustomLuauHost.h says what is the host's).
    if (custom_luau_hostcontext(state))
        return;

    const std::string captured = message ? message : "";
    // Every connect("monitor","error") registration is offered the failure.
    WatchWalk walk(*session);
    for (Watch& reg : session->registry->watches)
    {
        if (!reg.enabled || reg.kind != Kind::Error)
            continue;
        impl_->fire(state, *session, reg, "error",
            [&](lua_State* target, int context) {
                lua_pushlstring(target, captured.data(), captured.size());
                lua_setfield(target, context, "error");
                // ctx.protected is true for an error a pcall is about to
                // swallow and FALSE for the one that ends the run. A handler
                // that prints a summary keys on the false one; without this
                // there was no way to tell them apart, and the terminal error
                // did not arrive at all.
                lua_pushboolean(target, protectedCall ? 1 : 0);
                lua_setfield(target, context, "protected");
                // The error ended a coroutine: nothing inside it caught it, and
                // its resumer gets (false, error). Not the end of the run.
                if (threadEnded)
                {
                    lua_pushboolean(target, 1);
                    lua_setfield(target, context, "threadended");
                }
                impl_->describeFailingInstruction(target, context);
            });
    }
}

void Debugger::onRunFinished(const char* error)
{
    // Deliberately on the debugger's own state rather than the guest thread
    // that raised. Firing a callback pushes a frame, and doing that on a thread
    // mid-unwind put the debugger's file at the top of the reported backtrace
    // and never ran the callback at all -- the run's reported result must not
    // depend on whether anyone was watching.
    // Fire on the GLOBAL state, not on the thread that ran the guest. When the
    // run ends in an error that thread's status is LUA_ERRRUN and it can no
    // longer be called into -- which is exactly why this fired on a successful
    // run and stayed silent on a failed one, the case it exists for. Each error
    // monitor fires once: the registrations are every thread's (Registry).
    lua_State* const host = impl_->globalState;
    if (!host)
        return;
    const std::string captured = error ? error : "";
    Session& session = impl_->sessionFor(host);
    if (session.enabled && !session.inCallback)
    {
        WatchWalk walk(session);
        for (Watch& reg : session.registry->watches)
        {
        if (!reg.enabled || reg.kind != Kind::Error)
            continue;
        impl_->fire(host, session, reg, "error",
            [&](lua_State* inner, int context) {
                lua_pushlstring(inner, captured.data(), captured.size());
                lua_setfield(inner, context, "error");
                // false: this is the end of the run, not an error a pcall is
                // about to swallow. It is the only way a handler can tell.
                lua_pushboolean(inner, 0);
                lua_setfield(inner, context, "protected");
                lua_pushboolean(inner, captured.empty() ? 1 : 0);
                lua_setfield(inner, context, "ok");
            });
        }
    }
}

// --------------------------------------------------------------- lifecycle

void Debugger::Impl::invokeLifecycle(int callbackRef, const std::function<int(lua_State*)>& pushArguments)
{
    // On the debugger's own state, like onRunFinished: the thread that ended
    // may be dead or mid-unwind and cannot be called into.
    lua_State* const host = globalState;
    if (!host || callbackRef == LUA_NOREF)
        return;
    DebuggerAllocationScope allocation(host);
    const bool wasElevated = elevated;
    ++gDebuggerCallbackDepth;
    elevated = true;
    const int restore = lua_gettop(host);
    debuggerGetRef(host, callbackRef);
    if (lua_isfunction(host, -1))
    {
        const int count = pushArguments(host);
        if (lua_pcall(host, count, 0, 0) != LUA_OK)
            std::fprintf(stderr, "debugger callback error: %s\n", lua_tostring(host, -1));
    }
    lua_settop(host, restore);
    elevated = wasElevated;
    --gDebuggerCallbackDepth;
}

void Debugger::Impl::fireThreadEnd(lua_State* thread, bool ok, const std::string& error)
{
    std::vector<ThreadEndRegistration> due;
    for (auto it = threadEndCallbacks.begin(); it != threadEndCallbacks.end();)
    {
        if (it->thread == thread)
        {
            due.push_back(*it);
            it = threadEndCallbacks.erase(it);
        }
        else
            ++it;
    }
    for (const ThreadEndRegistration& registration : due)
    {
        invokeLifecycle(registration.callbackRef, [&](lua_State* host) {
            lua_pushboolean(host, ok ? 1 : 0);
            if (ok)
                lua_pushnil(host);
            else
                lua_pushlstring(host, error.data(), error.size());
            debuggerGetRef(host, registration.threadRef);
            return 3;
        });
        if (globalState)
        {
            DebuggerAllocationScope allocation(globalState);
            debuggerUnref(globalState, registration.callbackRef);
            debuggerUnref(globalState, registration.threadRef);
        }
    }
}

// A guest coroutine ends inside coroutine.resume, where nothing reports it, so
// its status is checked from the hooks instead.
void Debugger::Impl::pollThreadEnds(lua_State* running)
{
    if (!globalState)
        return;
    std::vector<std::pair<lua_State*, std::pair<bool, std::string>>> ended;
    for (const ThreadEndRegistration& registration : threadEndCallbacks)
    {
        lua_State* thread = registration.thread;
        if (thread == running)
            continue;
        const int status = lua_costatus(globalState, thread);
        if (status != LUA_COFIN && status != LUA_COERR)
            continue;
        const bool ok = status == LUA_COFIN;
        std::string error;
        if (!ok && lua_gettop(thread) > 0 && lua_isstring(thread, -1))
            error = lua_tostring(thread, -1);
        ended.push_back({thread, {ok, std::move(error)}});
    }
    for (const auto& [thread, outcome] : ended)
        fireThreadEnd(thread, outcome.first, outcome.second);
}

void Debugger::Impl::fireFullEnd(bool ok, const std::string& reason)
{
    if (fullEndFired)
        return;
    fullEndFired = true;
    const std::vector<int> callbacks = fullEndCallbacks;
    for (int callbackRef : callbacks)
        invokeLifecycle(callbackRef, [&](lua_State* host) {
            lua_pushboolean(host, ok ? 1 : 0);
            lua_pushlstring(host, reason.data(), reason.size());
            return 2;
        });
}

void Debugger::onThreadFinished(lua_State* thread, bool ok, const char* error)
{
    if (!thread || impl_->threadEndCallbacks.empty())
        return;
    impl_->fireThreadEnd(thread, ok, error ? error : "");
}

void Debugger::onRunComplete(const char* error)
{
    const std::string message = error ? error : "";
    const bool ok = message.empty();
    // Whatever never finished ended with the run.
    while (!impl_->threadEndCallbacks.empty())
    {
        lua_State* thread = impl_->threadEndCallbacks.front().thread;
        impl_->fireThreadEnd(thread, false, ok ? std::string("the run ended before the thread finished") : message);
    }
    impl_->fireFullEnd(ok, message);
}

void Debugger::setCatching(bool enabled)
{
    impl_->catchErrors = enabled;
}

bool Debugger::catching() const
{
    if (impl_->catchErrors)
        return true;
    // A connect("monitor","error") registration turns the error hook on.
    return impl_->anyKind(Kind::Error);
}

void Debugger::breakAtNextLine(lua_State* state, const char* /*label*/)
{
    lua_State* target = state ? state : impl_->globalState;
    Session& session = impl_->sessionFor(target);
    session.stepOnce = true;
    impl_->enableStepping(target, session);
}

bool Debugger::hasCallback() const
{
    if (!impl_->initialCallbackPath.empty() || impl_->setupScriptRef != LUA_NOREF)
        return true;
    for (const Watch& reg : impl_->registry.watches)
        if (reg.callbackRef != LUA_NOREF)
            return true;
    return false;
}

void Debugger::enableSteppingNow()
{
    // Enabling on the global state means every thread created from it inherits
    // single-step, which is what lets a watch cover the first frame of the
    // script instead of engaging at the next interpreter entry.
    Session& session = impl_->sessionFor(impl_->globalState);
    impl_->enableStepping(impl_->globalState, session);
}

bool Debugger::watchingInstances() const
{
    return impl_->anyKind(Kind::Instance);
}

bool Debugger::watchingBuffers() const
{
    return impl_->anyKind(Kind::Buffer);
}

void Debugger::onInstanceAccess(
    lua_State* state,
    const void* instance,
    std::string_view instanceName,
    std::string_view key,
    bool write)
{
    Session* session = &impl_->sessionFor(state);
    if (!session->enabled || session->inCallback)
        return;
    GuestStackGuard stackGuard(state);
    WatchWalk walk(*session);
    for (Watch& watch : session->registry->watches)
    {
        if (!watch.enabled || watch.kind != Kind::Instance)
            continue;
        if (write ? !wantsWrite(watch.access) : !wantsRead(watch.access))
            continue;
        if (watch.pointer && watch.pointer != instance)
            continue;
        if (!watch.pointer && watch.name != instanceName)
            continue;

        const std::string capturedKey(key);
        impl_->fire(state, *session, watch, write ? "write" : "read",
            [&](lua_State* target, int context) {
                lua_pushlstring(target, capturedKey.data(), capturedKey.size());
                lua_setfield(target, context, "key");
            });
    }
}

void Debugger::onBufferAccess(
    lua_State* state,
    const void* buffer,
    std::string_view operation,
    bool write)
{
    Session* session = &impl_->sessionFor(state);
    if (!session->enabled || session->inCallback)
        return;
    GuestStackGuard stackGuard(state);
    WatchWalk walk(*session);
    for (Watch& watch : session->registry->watches)
    {
        if (!watch.enabled || watch.kind != Kind::Buffer)
            continue;
        if (write ? !wantsWrite(watch.access) : !wantsRead(watch.access))
            continue;
        if (watch.pointer && watch.pointer != buffer)
            continue;

        const std::string capturedOperation(operation);
        impl_->fire(state, *session, watch, write ? "write" : "read",
            [&](lua_State* target, int context) {
                lua_pushlstring(target, capturedOperation.data(), capturedOperation.size());
                lua_setfield(target, context, "operation");
            });
    }
}

// A registration handle: an int-boxed userdata carrying the registration id,
// returned by connect() and consumed by disconnect().
constexpr const char* kRegistrationMeta = "CustomLuau.Debugger.Registration";


Access parseAccessWord(const std::string& word)
{
    if (word == "read") return Access::Read;
    if (word == "access" || word == "both" || word == "readwrite") return Access::Both;
    return Access::Write;
}

// Whether the function at `index` belongs to the debugger's own environment.
// Those are disallowed as monitor targets: the debugger is transparent, so
// monitoring its own surface is both meaningless and a mistake.
bool isDebuggerEnvFunction(lua_State* state, Session& session, int index)
{
    if (!lua_isfunction(state, index) || session.registry->callbackEnvRef == LUA_NOREF)
        return false;
    const Closure* cl = static_cast<const Closure*>(lua_topointer(state, index));
    if (!cl || cl->isC)
        return false;
    debuggerGetRef(state, session.registry->callbackEnvRef);
    const bool isDebuggerEnv = static_cast<const void*>(cl->env) == lua_topointer(state, -1);
    lua_pop(state, 1);
    return isDebuggerEnv;
}

// xdebug.connect(kind, callback, ...) -> registration
int lConnect(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    Session* session = sessionOf(state, true);
    if (!impl || !session)
        return 0;
    const std::string kindText = luaL_checkstring(state, 1);
    luaL_checktype(state, 2, LUA_TFUNCTION);

    Watch reg;
    reg.id = session->registry->nextId++;
    lua_pushvalue(state, 2);
    reg.callbackRef = debuggerRef(state, -1);
    lua_pop(state, 1);

    const int top = lua_gettop(state);

    if (kindText == "monitor")
    {
        const std::string sub = luaL_checkstring(state, 3);
        if (sub == "calls")
        {
            reg.kind = Kind::Calls;
            reg.name = "call";
            if (top < 4)
                reg.allCalls = true;
            else
                for (int i = 4; i <= top; ++i)
                {
                    if (!lua_isfunction(state, i))
                        luaL_error(state, "xdebug.connect monitor calls: argument %d is not a function", i);
                    if (isDebuggerEnvFunction(state, *session, i))
                        luaL_error(state, "xdebug.connect monitor calls: debugger-environment functions are disallowed");
                    // The debugger environment's COPY of a library function
                    // (pushIsolatedFunction) stands for the guest's own: the
                    // guest never calls the copy, so naming `rawlen` in a setup
                    // used to register a monitor that could never fire -- and a
                    // test passed vacuously on it.
                    const void* named = lua_topointer(state, i);
                    const auto original = gDebuggerNativeOriginals.find(named);
                    reg.callFunctions.insert(original != gDebuggerNativeOriginals.end() ? original->second : named);
                }
        }
        else if (sub == "globals")
        {
            reg.kind = Kind::GlobalAccess;
            reg.name = "globalaccess";
            const std::string mode = luaL_checkstring(state, 4);
            if (mode == "invalid") reg.globalMode = GlobalMode::Invalid;
            else if (mode == "baseglobals") reg.globalMode = GlobalMode::BaseGlobals;
            else if (mode == "nested") reg.globalMode = GlobalMode::Nested;
            else luaL_error(state, "xdebug.connect monitor globals: mode must be 'invalid', 'baseglobals' or 'nested'");
            for (int i = 5; i <= top; ++i)
                reg.extraGlobals.insert(luaL_checkstring(state, i));
        }
        else if (sub == "error")
        {
            reg.kind = Kind::Error;
            reg.name = "error";
        }
        else
        {
            luaL_error(state, "xdebug.connect monitor: expected 'calls', 'globals' or 'error'");
        }
    }
    else if (kindText == "watch")
    {
        reg.name = luaL_checkstring(state, 3);
        reg.access = parseAccessWord(lua_isstring(state, 4) ? lua_tostring(state, 4) : "write");
        if (lua_isfunction(state, 5))
            reg.targetFunction = lua_topointer(state, 5);
        else if (lua_isnumber(state, 5))
            reg.level = static_cast<int>(lua_tointeger(state, 5));
        // Resolve the name to a concrete target the way the old watch did; a
        // miss is normal for a name the guest has not declared yet and is
        // retried as the program runs.
        reg.kind = Kind::GlobalVar;
        int localIndex = -1;
        const int level = resolveName(state, reg.name, reg.level, &localIndex, 1);
        if (level >= 0)
        {
            // A resolved local is a Variable watch; a resolved table value a
            // Table watch; otherwise it stays a global by name.
            if (localIndex >= 0)
                reg.kind = Kind::Variable;
            else if (lua_type(state, -1) == LUA_TBUFFER)
                reg.kind = Kind::Buffer;
            else if (lua_istable(state, -1))
                reg.kind = Kind::Table;
            bindWatchTarget(state, reg, level, localIndex);
            lua_pop(state, 1);
        }
        else
        {
            reg.pending = true;
            ++session->registry->pendingWatches;
        }
    }
    else if (kindText == "operation")
    {
        reg.kind = Kind::Operation;
        reg.name = luaL_checkstring(state, 3);
        // An unknown operation name is REFUSED rather than accepted and never
        // fired. Silently accepting one is indistinguishable from "that operation
        // never happens in this program", which is a wrong answer that looks like
        // a measurement -- a typo, or a name from another VM's vocabulary, would
        // otherwise read as a finding. connect("monitor", ...) already refuses an
        // unknown sub-kind; this did not.
        //
        // The valid set is derived from opcodeOperationName itself rather than
        // written out again, so adding a mapping cannot leave connect refusing a
        // name the dispatcher now emits.
        {
            static const std::set<std::string> known = [] {
                std::set<std::string> names;
                for (int opcode = 0; opcode < 256; ++opcode)
                    if (const char* name = opcodeOperationName(opcode))
                        names.insert(name);
                // Not opcode names: every conditional jump, and the symbolic
                // ones (see Debugger::Impl::step).
                names.insert("jcc");
                names.insert("symjcc");
                return names;
            }();
            if (known.find(reg.name) == known.end())
            {
                std::string all;
                for (const std::string& name : known)
                    all += (all.empty() ? "" : ", ") + name;
                luaL_error(state, "xdebug.connect operation: unknown operation '%s'; expected one of: %s",
                           reg.name.c_str(), all.c_str());
            }
        }
        reg.operations.insert(reg.name);
        if (lua_isfunction(state, 4))
            reg.targetFunction = lua_topointer(state, 4);
        else if (lua_isnumber(state, 4))
            reg.level = static_cast<int>(lua_tointeger(state, 4));
        // Any further arguments are custom parameters, forwarded to the callback
        // after (context, reason).
        if (top >= 5)
        {
            lua_createtable(state, top - 4, 0);
            for (int i = 5; i <= top; ++i)
            {
                lua_pushvalue(state, i);
                lua_rawseti(state, -2, i - 4);
            }
            reg.paramsRef = debuggerRef(state, -1);
            lua_pop(state, 1);
        }
    }
    else if (kindText == "timer")
    {
        const std::string mode = luaL_checkstring(state, 3);
        if (mode != "clock" && mode != "count")
            luaL_error(state, "xdebug.connect timer: expected 'clock' or 'count'");
        const double amount = luaL_checknumber(state, 4);
        if (!(amount > 0))
            luaL_error(state, "xdebug.connect timer: the %s must be greater than 0",
                mode == "clock" ? "milliseconds" : "instruction count");
        Debugger::Impl::TimerRegistration timer;
        timer.id = impl->nextTimerId++;
        timer.callbackRef = reg.callbackRef;
        timer.clock = mode == "clock";
        timer.amount = amount;
        timer.last = std::chrono::steady_clock::now();
        impl->timers.push_back(timer);
        // Timers are checked from the step hook, so every thread steps.
        impl->enableStepping(state, *session);
        debuggerEnsureStepping(state);

        int* handle = static_cast<int*>(lua_newuserdata(state, sizeof(int)));
        *handle = timer.id;
        luaL_getmetatable(state, kRegistrationMeta);
        lua_setmetatable(state, -2);
        return 1;
    }
    else if (kindText == "execution")
    {
        const std::string sub = luaL_checkstring(state, 3);
        if (sub == "instruction") { reg.kind = Kind::ExecInstruction; reg.name = "instruction"; }
        else if (sub == "line") { reg.kind = Kind::ExecLine; reg.name = "line"; }
        else luaL_error(state, "xdebug.connect execution: expected 'instruction' or 'line'");
    }
    else
    {
        luaL_error(state, "xdebug.connect: unknown kind '%s'", kindText.c_str());
    }

    // Connected from a callback while a walk is open: live once it closes, so
    // the event being dispatched is not offered to it (WatchWalk).
    if (session->registry->walking > 0)
    {
        reg.enabled = false;
        reg.arming = true;
        session->registry->watchesChanged = true;
    }
    session->registry->watches.push_back(reg);
    // A registration is every thread's, so every thread steps for it.
    if (Debugger::Impl::needsStepping(*session))
    {
        impl->enableStepping(state, *session);
        if (!session->registry->guestThreadsArmed)
        {
            session->registry->guestThreadsArmed = true;
            armGuestThreads(state);
        }
    }

    int* handle = static_cast<int*>(lua_newuserdata(state, sizeof(int)));
    *handle = reg.id;
    luaL_getmetatable(state, kRegistrationMeta);
    lua_setmetatable(state, -2);
    return 1;
}

// xdebug.disconnect(registration) -- drop a registration, freeing its callback.
int lDisconnect(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    if (impl)
    {
        // Timers are process-wide: found from any thread.
        void* handle = luaL_checkudata(state, 1, kRegistrationMeta);
        const int timerId = *static_cast<int*>(handle);
        for (auto it = impl->timers.begin(); it != impl->timers.end(); ++it)
        {
            if (it->id != timerId)
                continue;
            if (it->callbackRef != LUA_NOREF)
                debuggerUnref(state, it->callbackRef);
            impl->timers.erase(it);
            lua_pushboolean(state, 1);
            return 1;
        }
    }
    if (!impl)
        return 0;
    // Every registration is in the one registry, so any thread can drop any.
    Registry* registry = &impl->registry;
    void* raw = luaL_checkudata(state, 1, kRegistrationMeta);
    const int id = *static_cast<int*>(raw);
    for (auto it = registry->watches.begin(); it != registry->watches.end(); ++it)
    {
        if (it->id != id || it->dead)
            continue;
        if (it->callbackRef != LUA_NOREF)
            debuggerUnref(state, it->callbackRef);
        it->callbackRef = LUA_NOREF;
        if (it->paramsRef != LUA_NOREF)
            debuggerUnref(state, it->paramsRef);
        it->paramsRef = LUA_NOREF;
        if (it->pending)
            --registry->pendingWatches;
        it->pending = false;
        if (registry->walking == 0)
        {
            registry->watches.erase(it);
        }
        else
        {
            // A walk is open -- quite possibly the one that called this
            // registration's own callback: erased when it closes (WatchWalk).
            it->dead = true;
            it->enabled = false;
            it->arming = false;
            registry->watchesChanged = true;
        }
        lua_pushboolean(state, 1);
        return 1;
    }
    lua_pushboolean(state, 0);
    return 1;
}

// xdebug.useragent("studio"|"player") switches the product token the emulator
// sends; with no argument it just reports the current one. Returns the full
// header value and the mode, so a callback can log what it is about to look
// like on the wire.
//
// It deliberately does NOT touch RunService:IsStudio(), which answers false
// unconditionally. They are separate knobs: a check that reads both will see
// them disagree while this is set to "studio".
int lUserAgent(lua_State* state)
{
    if (!lua_isnoneornil(state, 1))
    {
        const char* mode = luaL_checkstring(state, 1);
        if (std::strcmp(mode, "studio") == 0)
            http::setUserAgentStudio(true);
        else if (std::strcmp(mode, "player") == 0)
            http::setUserAgentStudio(false);
        else
            luaL_error(state, "xdebug.useragent expects \"studio\" or \"player\", got \"%s\"", mode);
    }
    const std::string current = http::userAgent();
    lua_pushlstring(state, current.data(), current.size());
    lua_pushstring(state, http::userAgentIsStudio() ? "studio" : "player");
    return 2;
}

void Debugger::captureIntegratedGlobals(lua_State* thread)
{
    Impl* impl = implForCallbacks();
    if (!impl || !thread)
        return;
    Session& session = impl->sessionFor(thread);
    // Seed it the same way the Lua surface does. sessionFor alone creates an
    // EMPTY session, and creating one here before the setup script had been run
    // on this thread left it with no watches at all -- the monitor then fired
    // for nothing, which looked exactly like the filter rejecting everything.
    impl->seedSession(thread, session);
    // Run the setup script HERE, not on the program's first instruction.
    //
    // onDebugStep does `runInit(...); return;` the first time it sees a session
    // whose setup has not run -- and that return consumes the instruction it
    // was called for. So the program's opening instruction was being spent on
    // debugger setup and never decoded: a script whose first statement read a
    // global never reported it, and one padding statement made it reappear.
    // runInit's own contract says it runs before the guest; this is what makes
    // that true.
    impl->runInit(thread, session);
    // The environment is captured ONCE, from the first script thread, and is
    // every thread's (Registry). A later script thread skips the capture but
    // is still armed below -- returning here instead left it not stepping.
    if (!session.registry->envGlobalNamesCollected)
    {
        session.registry->envGlobalNamesCollected = true;
        session.registry->envTablesCollected = true;

        // EVERY read here is raw. A metatable-driven walk -- or worse, a proxy
        // metatable installed to observe lookups -- is exactly what a program
        // checks for, so the whole capture has to be invisible to it:
        //   * lua_next traverses the table directly and ignores __pairs, which is
        //     itself a mutable global the program may have replaced.
        //   * lua_getmetatable is a raw read and is not stopped by __metatable.
        //   * __index is read with lua_rawget; lua_getfield would run a metamethod
        //     on the metatable, which the program could see.
        const int base = lua_gettop(thread);
        // The program's own environment, not the caller's. Nothing is running on
        // this thread yet -- that is the point of capturing here -- so
        // LUA_GLOBALSINDEX has no frame to answer for and resolves to the wrong
        // table. The chunk about to be resumed is at index 1 and carries the
        // environment it will actually index.
        if (lua_isfunction(thread, 1))
            lua_getfenv(thread, 1);
        else
            lua_pushvalue(thread, LUA_GLOBALSINDEX);
        for (int depth = 0; depth < 8 && lua_istable(thread, -1); ++depth)
        {
            const int level = lua_gettop(thread);
            lua_pushnil(thread);
            while (lua_next(thread, level) != 0)
            {
                // Names: every export, whatever its type -- script, _G and shared
                // as much as print, and every executor function.
                if (lua_type(thread, -2) == LUA_TSTRING)
                    session.registry->envGlobalNames.insert(lua_tostring(thread, -2));
                // Tables: the "nested" mode reports members of these when the
                // program indexes them, including through an alias it made itself.
                if (lua_istable(thread, -1))
                    session.registry->envTables.insert(lua_topointer(thread, -1));
                lua_pop(thread, 1);
            }
            if (!lua_getmetatable(thread, level))
                break;
            lua_pushliteral(thread, "__index");
            lua_rawget(thread, -2);
            lua_remove(thread, -2);
            // A function here resolves names on demand: the reachable set is not
            // enumerable even in principle, and lazily-created globals live behind
            // exactly this. Record it so a miss is treated as "unknown" rather than
            // "the program's".
            if (lua_isfunction(thread, -1))
                session.registry->envChainUnenumerable = true;
        }
        lua_settop(thread, base);
    }

    // Arm stepping for this thread now rather than on its first stop. The
    // hook was being installed a moment too late, so the program's FIRST
    // instruction ran unobserved -- a guest whose opening statement reads a
    // global never reported it, and one padding statement made it reappear.
    if (Impl::needsStepping(session))
        impl->enableStepping(thread, session);

    // Arm this thread unconditionally, and before it runs.
    //
    // luau_execute picks its stepping variant ONCE, from L->singlestep as the
    // call is entered, so a flag set later in the run does nothing until the VM
    // re-enters. The guest thread was entering with it clear and only began
    // stepping partway through -- measured firing first at the fourth
    // instruction, so everything the program touched before that was invisible.
    // enableStepping cannot do this on its own: it latches on a per-SESSION
    // flag while lua_singlestep is per-THREAD, so a session already armed on
    // another thread skips the new one.
    lua_singlestep(thread, 1);
}

// xdebug.setrequestform("roblox"|"executor") switches the shape of every
// --online request. Not a variation on the client's headers: a different set, a
// different order, Host in the middle, several empty values and Connection:
// close. With no argument it reports the current form.
int lSetRequestForm(lua_State* state)
{
    if (!lua_isnoneornil(state, 1))
    {
        const char* form = luaL_checkstring(state, 1);
        if (std::strcmp(form, "roblox") == 0)
            http::setRequestForm(http::RequestForm::Roblox);
        else if (std::strcmp(form, "executor") == 0)
            http::setRequestForm(http::RequestForm::Executor);
        else
            luaL_error(state,
                "xdebug.setrequestform expects \"roblox\" or \"executor\", got \"%s\"", form);
    }
    lua_pushstring(state,
        http::requestForm() == http::RequestForm::Executor ? "executor" : "roblox");
    return 1;
}

namespace
{
// xdebug.line_spoofing([on]) -> whether it was on. While on (the default with
// a debugger attached), the guest reads its source as one line: every line of
// a Lua function is 1 and a chunk named after its own source is named as if
// that source had no newlines (src/luau_patch/CustomLuauHost.h). So a
// formatted copy of a one-line obfuscated script reads its lines as the
// original does. The debugger, its callbacks and the symbolic engine read the
// real lines. With no argument it only reports.
static_assert(kDebuggerMemoryCategory == CUSTOM_LUAU_HOST_MEMCAT, "line spoofing tells the host by its memory category");
int lLineSpoofing(lua_State* state)
{
    const bool was = custom_luau_line_spoofing;
    if (!lua_isnoneornil(state, 1))
    {
        luaL_checktype(state, 1, LUA_TBOOLEAN);
        custom_luau_line_spoofing = lua_toboolean(state, 1) != 0;
    }
    lua_pushboolean(state, was);
    return 1;
}

// xdebug.set_readonly_property(instance, member, value): instance[member]
// reads `value` from now on, read-only or not (Environment::setReadonlyProperty).
int lSetReadonlyProperty(lua_State* state)
{
    return Environment::setReadonlyProperty(state);
}

// xdebug.add_method(method, classname, callback), xdebug.add_property(classname,
// index, value, readonly), xdebug.add_class(classname, instance_properties,
// instance_methods): instance members and classes the host adds
// (Environment::addMethod and the rest).
int lAddMethod(lua_State* state)
{
    return Environment::addMethod(state);
}

int lAddProperty(lua_State* state)
{
    return Environment::addProperty(state);
}

int lAddClass(lua_State* state)
{
    return Environment::addClass(state);
}

// xdebug.interrupt(thread | nil, callback) -> id: once the callback that asked
// has returned, stop that thread -- or, with nil, every thread, the one that
// asked included -- and call callback(context) as a stop of it
// (Debugger::Impl::deliverInterrupts).
// xdebug.fire_signal(signal, ...): fire an RBXScriptSignal (instance.Event,
// button.Activated, ...) as the engine would, its connections called with
// these arguments -- at the Roblox scheduler's next step, once the stop that
// asked has returned (flushFiredSignals), so the engine sees the handlers.
int lFireSignal(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    if (!impl)
        luaL_error(state, "xdebug.fire_signal: the debugger is not running");
    const std::string error = Environment::signalToFire(state, 1);
    if (!error.empty())
        luaL_error(state, "xdebug.fire_signal: %s", error.c_str());
    const int count = lua_gettop(state);
    lua_createtable(state, count, 1);
    lua_pushinteger(state, count);
    lua_rawseti(state, -2, 0);
    for (int i = 1; i <= count; ++i)
    {
        lua_pushvalue(state, i);
        lua_rawseti(state, -2, i);
    }
    impl->pendingFires.push_back(debuggerRef(state, -1));
    lua_pop(state, 1);
    return 0;
}

int lInterrupt(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    if (!impl)
        luaL_error(state, "xdebug.interrupt: the debugger is not running");
    if (!lua_isnoneornil(state, 1) && !lua_isthread(state, 1))
        luaL_error(state, "xdebug.interrupt: expected a thread or nil, got %s", luaL_typename(state, 1));
    if (!lua_isfunction(state, 2))
        luaL_error(state, "xdebug.interrupt: expected a callback function, got %s", luaL_typename(state, 2));
    Debugger::Impl::InterruptRequest request;
    request.id = impl->nextInterruptId++;
    if (lua_isthread(state, 1))
        request.threadRef = debuggerRef(state, 1);
    request.callbackRef = debuggerRef(state, 2);
    impl->pendingInterrupts.push_back(request);
    lua_pushinteger(state, request.id);
    return 1;
}
} // namespace

void Debugger::install()
{
    lua_State* state = impl_->globalState;
    DebuggerAllocationScope allocation(state);
    luaL_newmetatable(state, kRegistrationMeta);
    lua_pushliteral(state, "The metatable is locked");
    lua_setfield(state, -2, "__metatable");
    lua_pop(state, 1);

    lua_createtable(state, 0, 20);

    const auto set = [&](const char* name, lua_CFunction function) {
        lua_pushcfunction(state, function, name);
        lua_setfield(state, -2, name);
    };
    set("connect", &lConnect);
    set("disconnect", &lDisconnect);
    set("end", &lThreadEnd);
    set("onend", &lThreadEnd);
    set("fend", &lFullEnd);
    set("fexit", &lFullExit);
    set("getfenv", &lScriptEnv);
    set("useragent", &lUserAgent);
    set("setrequestform", &lSetRequestForm);
    set("line_spoofing", &lLineSpoofing);
    set("set_readonly_property", &lSetReadonlyProperty);
    set("add_method", &lAddMethod);
    set("add_property", &lAddProperty);
    set("add_class", &lAddClass);
    set("interrupt", &lInterrupt);
    set("fire_signal", &lFireSignal);

    // Into the REGISTRY, never a global. See kDebuggerApiRegistryKey: a guest
    // that can reach `xdebug` can inspect and disarm the thing watching it, and
    // no real client has that global in the first place.
    lua_setfield(state, LUA_REGISTRYINDEX, kDebuggerApiRegistryKey);

    symbolic::install(state);
}

void debuggerEnsureStepping(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    if (!impl || !state)
        return;
    Session& session = impl->sessionFor(state);
    impl->enableStepping(state, session);
    lua_singlestep(state, 1);
    if (impl->globalState && impl->globalState != state)
        lua_singlestep(impl->globalState, 1);
}

// *** THE DEBUGGER'S ALLOCATIONS DO NOT PACE THE GUEST'S GARBAGE COLLECTOR. ***
//
// Hiding the debugger's objects was not enough: allocating them counted toward
// the same GC debt as the guest's, so collections ran earlier with a debugger
// attached -- even an EMPTY setup -- and a script counting its own surviving
// garbage (getgc, getnilinstances, a weak table) saw 119 fewer closures and 3
// fewer nil instances than without one. While debugger code runs, GC steps are
// held off; on leaving, the threshold moves forward by exactly what was
// allocated, so the guest's next step comes after the same amount of ITS OWN
// allocation as in a run with no debugger. Only the outermost debugger scope
// does this (nested scopes would compound it), and a guest-category scope never
// does: that allocation is the guest's and happens in every run.
//
// *** AND THE HOST'S GARBAGE IS FREED BEFORE THE GUEST IS RE-ENTERED. ***
// (owner, 2026-10-11) Left to the guest's collector it waited on the guest's
// allocation: a callback per event piled up its tables (9.9 GB on one Luraph
// run) and a guest allocating nothing never finished a cycle. The outermost
// scope's end runs the host's own collection (src/HostCollector.cpp) when it
// is due, which frees only the host's unreachable objects; the threshold then
// moves by what the host's allocation net of that freeing changed, so the
// guest's next step is exactly as far away as when the host was entered.
DebuggerAllocationScope::DebuggerAllocationScope(lua_State* state, int category)
    : state_(state)
    , previous_(state ? state->activememcat : 0)
{
    if (!state_)
        return;
    lua_setmemcat(state_, category);
    global_State* global = state_->global;
    if (global->mainthread && global->mainthread != state_)
    {
        main_ = global->mainthread;
        previousMain_ = main_->activememcat;
        lua_setmemcat(main_, category);
    }
    if (category == kDebuggerMemoryCategory && global->GCthreshold != SIZE_MAX)
    {
        ownsGcPause_ = true;
        savedThreshold_ = global->GCthreshold;
        bytesAtEntry_ = global->totalbytes;
        global->GCthreshold = SIZE_MAX;
    }
}

DebuggerAllocationScope::~DebuggerAllocationScope()
{
    if (!state_)
        return;
    lua_setmemcat(state_, previous_);
    if (main_)
        lua_setmemcat(main_, previousMain_);
    if (ownsGcPause_)
    {
        global_State* global = state_->global;
        // not while an error unwinds through here: the stack is mid-throw
        if (std::uncaught_exceptions() == 0)
            hostReentry(state_, kDebuggerMemoryCategory);
        const std::int64_t changed = static_cast<std::int64_t>(global->totalbytes) - static_cast<std::int64_t>(bytesAtEntry_);
        const std::int64_t threshold = static_cast<std::int64_t>(savedThreshold_) + changed;
        global->GCthreshold = threshold > 0 ? static_cast<std::size_t>(threshold) : 0;
    }
}

bool debuggerOwnsObject(const void* gcobject, const void* exemptProto) noexcept
{
    if (!gcobject)
        return false;
    const GCObject* object = static_cast<const GCObject*>(gcobject);
    if (object->gch.memcat == kDebuggerMemoryCategory)
        return true;
    // A closure the guest's own allocation made from a debugger prototype: a
    // hook body that builds a function each time it runs. The prototype is the
    // debugger's even though this closure object is not.
    if (object->gch.tt == LUA_TFUNCTION)
    {
        const Closure* closure = gco2cl(const_cast<GCObject*>(object));
        if (!closure->isC && closure->l.p && closure->l.p != exemptProto
            && closure->l.p->memcat == kDebuggerMemoryCategory)
            return true;
    }
    return false;
}

bool debuggerOwnsValue(lua_State* state, int index, const void* exemptProto) noexcept
{
    const TValue* value = luaA_toobject(state, index);
    if (!value || !iscollectable(value))
        return false;
    return debuggerOwnsObject(gcvalue(value), exemptProto);
}

namespace
{
// The private ref store: one table, allocated in the debugger's category,
// hung off the registry under a key no script can construct.
char gPrivateRefsKey;
std::vector<int> gPrivateRefFree;
int gPrivateRefNext = 0;

void pushPrivateRefs(lua_State* state)
{
    lua_pushlightuserdata(state, &gPrivateRefsKey);
    lua_rawget(state, LUA_REGISTRYINDEX);
    if (lua_istable(state, -1))
        return;
    lua_pop(state, 1);
    DebuggerAllocationScope scope(state);
    lua_newtable(state);
    lua_pushlightuserdata(state, &gPrivateRefsKey);
    lua_pushvalue(state, -2);
    lua_rawset(state, LUA_REGISTRYINDEX);
}
} // namespace

int debuggerRef(lua_State* state, int index)
{
    index = lua_absindex(state, index);
    if (lua_isnil(state, index))
        return LUA_REFNIL;
    pushPrivateRefs(state);
    int ref;
    if (!gPrivateRefFree.empty())
    {
        ref = gPrivateRefFree.back();
        gPrivateRefFree.pop_back();
    }
    else
    {
        ref = ++gPrivateRefNext;
    }
    lua_pushvalue(state, index);
    lua_rawseti(state, -2, ref);
    lua_pop(state, 1);
    return ref;
}

int debuggerGetRef(lua_State* state, int ref)
{
    if (ref <= 0)
    {
        lua_pushnil(state);
        return LUA_TNIL;
    }
    pushPrivateRefs(state);
    lua_rawgeti(state, -1, ref);
    lua_remove(state, -2);
    return lua_type(state, -1);
}

void debuggerUnref(lua_State* state, int ref)
{
    if (ref <= 0)
        return;
    pushPrivateRefs(state);
    lua_pushnil(state);
    lua_rawseti(state, -2, ref);
    lua_pop(state, 1);
    gPrivateRefFree.push_back(ref);
}

void debuggerPushApiTable(lua_State* state) noexcept
{
    lua_getfield(state, LUA_REGISTRYINDEX, kDebuggerApiRegistryKey);
}

bool debuggerOwnsNativeFunction(const void* function) noexcept
{
    return function && gDebuggerNativeFunctions.count(function) != 0;
}
// Whether a T0 capture of the integrated environment exists for this thread,
// and whether a given table was part of it. Asked by the --envdump call log,
// which has no access to the debugger's session. The pair is deliberate: a run
// with no capture must keep reporting everything rather than fall silent.
bool debuggerHasIntegratedCapture(lua_State* state) noexcept
{
    Debugger::Impl* impl = activeImpl();
    if (!impl || !state)
        return false;
    Session* session = impl->existingSession(state);
    return session && session->registry->envTablesCollected && !session->registry->envTables.empty();
}

bool debuggerIsIntegratedTable(lua_State* state, const void* table) noexcept
{
    Debugger::Impl* impl = activeImpl();
    if (!impl || !state || !table)
        return false;
    Session* session = impl->existingSession(state);
    return session && session->registry->envTables.count(table) != 0;
}

// Asked by the executor's file routines: a write from the debugger's own code
// goes to a real file, a write from the program under inspection does not.
//
// *** THE DEBUGGER'S CODE IS ITS OWN ON ANY THREAD. *** (2026-10-16) This was
// asked of the thread's debugger session alone, and a guest coroutine has none
// until it is stepped: a hook whose body ran on a coroutine.wrap thread wrote
// its file into the GUEST's in-memory filesystem, where the guest could
// isfile/readfile it and the debugger's own isfile could not -- a way to see
// the debugger. The debugger's code is compiled in its own memory category, so
// the nearest Lua frame's prototype answers on any thread.
bool debuggerEnvIsCalling(lua_State* state) noexcept
{
    Debugger::Impl* impl = activeImpl();
    if (!impl || !state)
        return false;
    for (CallInfo* frame = state->ci; frame > state->base_ci; --frame)
    {
        if (!ttisfunction(frame->func))
            continue;
        const Closure* closure = clvalue(frame->func);
        if (closure->isC)
            continue; // a C closure says nothing about whose code called it
        if (closure->l.p->memcat == kDebuggerMemoryCategory)
            return true;
        break;
    }
    Session* session = impl->existingSession(state);
    return session && nearestLuaCallerIsDebuggerEnv(state, *session);
}

// Forwarded unconditionally by the capture's own step hook. Which of the two
// installs debugstep first depends on flags and thread creation order, so the
// capture calls this rather than chaining to whatever it happened to replace.
void debuggerForwardDebugStep(lua_State* state, lua_Debug* ar)
{
    if (Debugger::active())
        Debugger::Impl::onDebugStep(state, ar);
}

// A symbolic engine's callback is a stop like any other: the same context, on
// the thread that ran the instruction, through fire() -- only its arguments
// are the engine's (a level's data; for a jcc callback, none).
bool debuggerCallSymbolic(lua_State* state, const SymbolicCall& call)
{
    Debugger::Impl* impl = activeImpl();
    if (!impl || !state || call.callbackRef == LUA_NOREF || (symbolic::speculating() && !call.duringProbe))
        return false;
    Session* session = impl->existingSession(state);
    if (!session && call.sessionThread)
        session = impl->existingSession(call.sessionThread);
    // fire() refuses a stop nested this deep; what it would have handed over
    // waits for the next one
    if (!session || session->inCallback || session->fireDepth >= 4)
        return false;
    Watch watch;
    watch.id = call.level;
    watch.kind = Kind::Symbolic;
    watch.callbackRef = call.callbackRef;
    watch.name = "L" + std::to_string(call.level);
    const std::function<int(lua_State*)> none = [](lua_State*) { return 0; };
    impl->fire(state, *session, watch, call.event, call.decorate, call.pushArguments ? call.pushArguments : none,
        call.readResult, call.duringProbe, call.readResults);
    // *** ON A PATH, THE CALLBACK'S GARBAGE IS FREED HERE. *** (owner,
    // 2026-10-14) A path runs inside the step's debugger scope, so no scope of
    // its own ends -- where the host's collection runs otherwise -- until the
    // path does: a callback asked at every write to the VIP piled up its
    // context and arguments (~13 KB a call) until the path died of
    // pathmemory. The engine's snapshots are roots (symbolic::markPathRoots).
    if (call.duringProbe && symbolic::speculating())
        hostReentry(state, kDebuggerMemoryCategory);
    return true;
}

} // namespace roblox
