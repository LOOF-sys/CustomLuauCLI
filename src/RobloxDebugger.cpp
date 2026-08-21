#include "RobloxDebugger.hpp"
#include "RobloxEnvironment.hpp"
#include "VmCapture.hpp"

#include "lua.h"
#include "lualib.h"

#include "lobject.h"
#include "ldebug.h"
#include "lgc.h"
#include "lstate.h"

#include "Luau/Bytecode.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace roblox
{

// Non-zero while a debugger callback is running. The environment log excludes
// the debugger: its calls, table reads and missing globals are the debugger
// inspecting the program, not the program touching its environment.
namespace
{
int gDebuggerCallbackDepth = 0;
}

bool debuggerInCallback() noexcept
{
    return gDebuggerCallbackDepth > 0;
}

// Make the debugger stop at the next line. Used by --env-log's break flag, so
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

enum class Kind
{
    Init,     // the one-off setup call on a thread's first instruction
    Line,     // execution breakpoint
    Step,     // fire on every line
    Table,
    Variable,
    Buffer,
    Instance,
    Global,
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
    case Kind::Init: return "init";
    case Kind::Line: return "line";
    case Kind::Step: return "step";
    case Kind::Table: return "table";
    case Kind::Variable: return "variable";
    case Kind::Buffer: return "buffer";
    case Kind::Instance: return "instance";
    case Kind::Global: return "global";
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
    // it stays meaningful as the stack grows and shrinks.
    int frameDepth = -1;
    int localIndex = -1;
    bool hasLast = false;
    TValue last{};

    // The name did not exist yet when the watch was created -- the usual case
    // for a breakpoint armed from the init call, which runs before the script
    // has declared anything. Resolution is retried as the program runs.
    bool pending = false;
};

// One debugger per thread. A watch armed on one coroutine does not fire on
// another: they are separate executions, and sharing a breakpoint set between
// them would report stops the caller never asked for.
struct Session
{
    std::vector<Watch> watches;
    int nextId = 1;
    bool enabled = true;

    // The callback and the environment it runs in. The environment persists
    // between stops on purpose, so a callback can keep its own state.
    int callbackRef = LUA_NOREF;
    // Set by callback(path); swapped in at the next stop.
    int pendingCallbackRef = LUA_NOREF;
    int callbackEnvRef = LUA_NOREF;

    // Handed to resume()/step(); becomes the next stop's `report`.
    int reportRef = LUA_NOREF;
    int pendingReportRef = LUA_NOREF;

    bool inCallback = false;
    bool steppingEnabled = false;
    bool stepOnce = false;
    // Set when the stop was raised by an environment-log channel rather
    // than by plain stepping, so a callback can tell them apart and knows
    // which member triggered it.
    std::string envAccessName;
    bool exitRequested = false;
    std::string exitMessage;

    // Line watches fire once per line, not once per instruction on that line.
    int lastLine = -1;
    Proto* lastProto = nullptr;
    Watch stepOnceWatch;
    // The setup call has already run on this thread.
    bool initialised = false;
    Watch initWatch;
    // How many watches are still waiting for their name to appear, and a
    // counter so the retry does not run a name search on every instruction.
    int pendingWatches = 0;
    int resolveLastLine = -1;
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

    // Per-thread state. A thread that never touches the debugger never gets an
    // entry, which is also what keeps the step callback cheap for it.
    std::unordered_map<lua_State*, Session> sessions;

    // Every callback ever loaded, kept referenced for the life of the process
    // and deliberately never released. A callback's prototypes can still be
    // reachable from a hook it installed, and a callback that swaps itself out
    // is usually still on the stack doing so.
    std::vector<int> retainedCallbacks;

    // The callback named on the command line. Every new session starts with it.
    std::string initialCallbackPath;

    bool elevated = false;
    void (*previousDebugStep)(lua_State*, lua_Debug*) = nullptr;
    void (*previousInterrupt)(lua_State*, int) = nullptr;

    // Set by fexit(). Unlike exit(), which unwinds one thread, this has to
    // reach every thread that is still willing to run.
    bool hardExit = false;
    std::string hardExitReason;

    static void onInterrupt(lua_State* state, int gc);
    void chainInterrupt(lua_State* state);

    Session& sessionFor(lua_State* state) { return sessions[state]; }

    Session* existingSession(lua_State* state)
    {
        const auto found = sessions.find(state);
        return found == sessions.end() ? nullptr : &found->second;
    }

    [[nodiscard]] bool anyKind(Kind kind) const
    {
        for (const auto& [thread, session] : sessions)
        {
            (void)thread;
            for (const Watch& watch : session.watches)
                if (watch.enabled && watch.kind == kind)
                    return true;
        }
        return false;
    }

    static bool needsStepping(const Session& session)
    {
        for (const Watch& watch : session.watches)
        {
            if (!watch.enabled)
                continue;
            switch (watch.kind)
            {
            case Kind::Init:
                break;
            case Kind::Line:
            case Kind::Step:
            case Kind::Table:
            case Kind::Variable:
            case Kind::Global:
                return true;
            // Buffers and Instances are reported by their own interception
            // points and need no instruction decoding.
            case Kind::Buffer:
            case Kind::Instance:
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
    void runInit(lua_State* state, Session& session);
    void fire(lua_State* state, Session& session, Watch& watch, const char* event,
        const std::function<void(lua_State*, int)>& decorate);

    // Compile `source` into a callback closure for `session`, retained forever.
    bool loadCallback(lua_State* state, Session& session, std::string_view source,
        const char* chunkName, bool pending, std::string& error);
    void ensureCallbackEnv(lua_State* state, Session& session);
    void seedSession(lua_State* state, Session& session);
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

// `value` is deliberately not a raw key on any of these tables: Lua only calls
// __newindex for a key that is absent, so storing it raw would make every
// write-through silently do nothing. It lives under __value and is served by
// this __index instead.
int lValueProxyIndex(lua_State* state)
{
    const char* key = lua_tostring(state, 2);
    if (key && std::strcmp(key, "value") == 0)
    {
        lua_getfield(state, 1, "__value");
        return 1;
    }
    lua_pushnil(state);
    return 1;
}

// The frame a record came from, as an absolute depth. A relative level would go
// stale the moment the callback pushes its own frames.
int recordCoordinates(lua_State* state, int recordIndex, int* level, int* index)
{
    lua_getfield(state, recordIndex, "depth");
    const int depth = static_cast<int>(lua_tointeger(state, -1));
    lua_pop(state, 1);
    lua_getfield(state, recordIndex, "index");
    *index = static_cast<int>(lua_tointeger(state, -1));
    lua_pop(state, 1);

    const int current = static_cast<int>(state->ci - state->base_ci);
    *level = current - depth;
    return *index > 0 && *level >= 0;
}

int lLocalRecordNewIndex(lua_State* state)
{
    const char* key = lua_tostring(state, 2);
    if (key && std::strcmp(key, "value") == 0)
    {
        int level = 0;
        int index = 0;
        if (recordCoordinates(state, 1, &level, &index))
        {
            lua_pushvalue(state, 3);
            lua_setlocal(state, level, index); // pops the value it stores
        }
    }
    if (key && std::strcmp(key, "value") == 0)
        lua_pushliteral(state, "__value");
    else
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
        int level = 0;
        int index = 0;
        if (recordCoordinates(state, 1, &level, &index))
        {
            lua_Debug info{};
            if (lua_getinfo(state, level, "f", &info) != 0)
            {
                const int functionIndex = lua_gettop(state);
                lua_pushvalue(state, 3);
                lua_setupvalue(state, functionIndex, index);
                lua_remove(state, functionIndex);
            }
        }
    }
    if (key && std::strcmp(key, "value") == 0)
        lua_pushliteral(state, "__value");
    else
        lua_pushvalue(state, 2);
    lua_pushvalue(state, 3);
    lua_rawset(state, 1);
    return 0;
}

int lRegisterRecordNewIndex(lua_State* state)
{
    const char* key = lua_tostring(state, 2);
    if (key && std::strcmp(key, "value") == 0)
    {
        int level = 0;
        int index = 0;
        if (recordCoordinates(state, 1, &level, &index) && state->ci - level >= state->base_ci)
        {
            CallInfo* ci = state->ci - level;
            const int count = static_cast<int>(ci->top - ci->base);
            if (index >= 1 && index <= count)
            {
                // The stack is a GC root, so writing a register needs no barrier.
                setobj(state, ci->base + (index - 1), state->base + 2);
            }
        }
    }
    if (key && std::strcmp(key, "value") == 0)
        lua_pushliteral(state, "__value");
    else
        lua_pushvalue(state, 2);
    lua_pushvalue(state, 3);
    lua_rawset(state, 1);
    return 0;
}

// Assigning `context.value` during a write stop rewrites the value the pending
// store is about to commit. The register belongs to the interrupted frame, which
// is still live below the callback's own frames, so it is reached through the
// recorded depth rather than the current base.
int lContextNewIndex(lua_State* state)
{
    const char* key = lua_tostring(state, 2);
    if (key && std::strcmp(key, "value") == 0)
    {
        lua_getfield(state, 1, "__valueregister");
        const bool haveRegister = lua_isnumber(state, -1);
        const int slot = haveRegister ? static_cast<int>(lua_tointeger(state, -1)) : -1;
        lua_pop(state, 1);

        lua_getfield(state, 1, "depth");
        const int depth = static_cast<int>(lua_tointeger(state, -1));
        lua_pop(state, 1);

        if (haveRegister && slot >= 0 && depth > 0 && state->base_ci + depth <= state->ci)
        {
            CallInfo* ci = state->base_ci + depth;
            if (ci->base + slot < ci->top)
                setobj(state, ci->base + slot, state->base + 2);
        }
        lua_pushliteral(state, "__value");
        lua_pushvalue(state, 3);
        lua_rawset(state, 1);
        return 0;
    }
    lua_pushvalue(state, 2);
    lua_pushvalue(state, 3);
    lua_rawset(state, 1);
    return 0;
}

void pushRecordMetatable(lua_State* state, const char* key, lua_CFunction newIndex)
{
    lua_getfield(state, LUA_REGISTRYINDEX, key);
    if (lua_istable(state, -1))
        return;
    lua_pop(state, 1);
    lua_createtable(state, 0, 2);
    lua_pushcfunction(state, newIndex, key);
    lua_setfield(state, -2, "__newindex");
    lua_pushcfunction(state, &lValueProxyIndex, "value.__index");
    lua_setfield(state, -2, "__index");
    lua_pushvalue(state, -1);
    lua_setfield(state, LUA_REGISTRYINDEX, key);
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

// Named locals of one frame. Assigning a record's `value` writes the local.
void pushLocals(lua_State* state, int level)
{
    lua_newtable(state);
    int written = 0;
    for (int index = 1; index <= 255; ++index)
    {
        const char* name = lua_getlocal(state, level, index);
        if (!name)
            break;
        lua_createtable(state, 0, 5);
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
        pushRecordMetatable(state, kLocalRecordMeta, &lLocalRecordNewIndex);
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
    pushLocals(state, level);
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

void pushUpvalues(lua_State* state, int level)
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
        lua_pushvalue(state, -2);
        lua_setfield(state, -2, "__value");
        pushRecordMetatable(state, kUpvalueRecordMeta, &lUpvalueRecordNewIndex);
        lua_setmetatable(state, -2);
        lua_remove(state, -2);
        lua_rawseti(state, -3, ++written);
    }
    lua_remove(state, functionIndex);
}

void pushRegisters(lua_State* state, int level)
{
    lua_newtable(state);
    if (level < 0 || state->ci - level < state->base_ci)
        return;
    CallInfo* ci = state->ci - level;
    const int count = static_cast<int>(ci->top - ci->base);
    for (int index = 0; index < count; ++index)
    {
        lua_createtable(state, 0, 4);
        lua_pushinteger(state, index + 1);
        lua_setfield(state, -2, "index");
        lua_pushinteger(state, level);
        lua_setfield(state, -2, "level");
        lua_pushinteger(state, static_cast<int>(state->ci - state->base_ci) - level);
        lua_setfield(state, -2, "depth");
        lua_checkstack(state, 1);
        setobj2s(state, state->top, ci->base + index);
        state->top++;
        lua_setfield(state, -2, "__value");
        pushRecordMetatable(state, kRegisterRecordMeta, &lRegisterRecordNewIndex);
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
        lua_unref(state, session->pendingReportRef);
        session->pendingReportRef = LUA_NOREF;
    }
    if (!lua_isnoneornil(state, 1))
    {
        lua_pushvalue(state, 1);
        session->pendingReportRef = lua_ref(state, -1);
        lua_pop(state, 1);
    }
    session->stepOnce = false;
    return 0;
}

int lStepControl(lua_State* state)
{
    lResume(state);
    Debugger::Impl* impl = activeImpl();
    Session* session = impl ? impl->existingSession(state) : nullptr;
    if (session)
    {
        session->stepOnce = true;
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

    // Every other thread is stopped by the interrupt and step hooks; this one is
    // already here, so unwind it directly once the callback returns.
    if (Session* session = impl->existingSession(state))
    {
        session->exitMessage = impl->hardExitReason;
        session->exitRequested = true;
    }
    return 0;
}

// callback(path) -- swap in a different callback script for the next stop. The
// one being replaced is retained, never freed: this call usually happens from
// inside the callback it is replacing.
int lSwapCallback(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    Session* session = impl ? impl->existingSession(state) : nullptr;
    if (!session)
        return 0;

    const char* path = luaL_checkstring(state, 1);
    std::ifstream file(path, std::ios::binary);
    if (!file)
        luaL_error(state, "debugger callback file not found: %s", path);
    std::ostringstream contents;
    contents << file.rdbuf();
    const std::string source = contents.str();

    std::string error;
    const std::string chunkName = std::string("=") + path;
    if (!impl->loadCallback(state, *session, source, chunkName.c_str(), true, error))
        luaL_error(state, "%s", error.c_str());
    lua_pushboolean(state, 1);
    return 1;
}
} // namespace

// ------------------------------------------------------------ callback setup

void Debugger::Impl::ensureCallbackEnv(lua_State* state, Session& session)
{
    if (session.callbackEnvRef != LUA_NOREF)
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

    lua_newtable(state);
    lua_pushvalue(state, base);
    lua_setfield(state, -2, "__index");
    lua_setmetatable(state, -3);
    lua_pop(state, 1); // the base table; the metatable holds it now

    // Control flow, defined only here alongside `context` and `report`.
    lua_pushcfunction(state, &lResume, "resume");
    lua_setfield(state, -2, "resume");
    lua_pushcfunction(state, &lStepControl, "step");
    lua_setfield(state, -2, "step");
    lua_pushcfunction(state, &lExit, "exit");
    lua_setfield(state, -2, "exit");
    lua_pushcfunction(state, &lFullExit, "fexit");
    lua_setfield(state, -2, "fexit");
    lua_pushcfunction(state, &lSwapCallback, "callback");
    lua_setfield(state, -2, "callback");

    session.callbackEnvRef = lua_ref(state, -1);
    lua_pop(state, 1);
}

bool Debugger::Impl::loadCallback(lua_State* state, Session& session, std::string_view source,
    const char* chunkName, bool pending, std::string& error)
{
    ensureCallbackEnv(state, session);

    const std::string bytecode = compile(source);
    if (luau_load(state, chunkName, bytecode.data(), bytecode.size(), 0) != LUA_OK)
    {
        const char* message = lua_tostring(state, -1);
        error = message ? message : "debugger callback failed to compile";
        lua_pop(state, 1);
        return false;
    }

    lua_getref(state, session.callbackEnvRef);
    lua_setfenv(state, -2);

    const int reference = lua_ref(state, -1);
    lua_pop(state, 1);

    // Retained for the life of the process. Prototypes belonging to a callback
    // can still be referenced by hooks it installed, and the common case for a
    // swap is a callback replacing itself while it is still running.
    retainedCallbacks.push_back(reference);

    if (pending)
        session.pendingCallbackRef = reference;
    else
        session.callbackRef = reference;
    return true;
}

void Debugger::Impl::seedSession(lua_State* state, Session& session)
{
    if (initialCallbackPath.empty() || session.callbackRef != LUA_NOREF)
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
        std::fprintf(stderr, "debugger: %s\n", error.c_str());
        initialCallbackPath.clear();
    }
}

// ------------------------------------------------------------------- stopping

void Debugger::Impl::fire(lua_State* state, Session& session, Watch& watch, const char* event,
    const std::function<void(lua_State*, int)>& decorate)
{
    if (session.inCallback)
        return;

    // A swap requested by the previous stop takes effect now.
    if (session.pendingCallbackRef != LUA_NOREF)
    {
        session.callbackRef = session.pendingCallbackRef;
        session.pendingCallbackRef = LUA_NOREF;
    }
    if (session.callbackRef == LUA_NOREF)
        return;

    ++watch.hits;
    session.inCallback = true;
    ++gDebuggerCallbackDepth;
    elevated = true;

    const int restore = lua_gettop(state);

    lua_getref(state, session.callbackEnvRef);
    const int envIndex = lua_gettop(state);

    if (session.reportRef != LUA_NOREF)
        lua_getref(state, session.reportRef);
    else
        lua_pushnil(state);
    lua_setfield(state, envIndex, "report");

    lua_createtable(state, 0, 24);
    const int context = lua_gettop(state);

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
    lua_pushthread(state);
    lua_setfield(state, context, "thread");

    // Everything below describes the stopped Lua frame. For an instance or
    // buffer stop that is not level 0 -- the accessor's C frame is -- so the
    // whole context is built from sourceLevel instead.
    pushFrames(state, sourceLevel);
    lua_setfield(state, context, "frames");
    pushLocals(state, sourceLevel);
    lua_setfield(state, context, "locals");
    pushUpvalues(state, sourceLevel);
    lua_setfield(state, context, "upvalues");
    pushRegisters(state, sourceLevel);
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
    lua_pushcclosure(state, &lContextGetLocals, "context.getlocals", 1);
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

    if (decorate)
        decorate(state, context);

    pushRecordMetatable(state, kContextMeta, &lContextNewIndex);
    lua_setmetatable(state, context);

    lua_pushvalue(state, context);
    lua_setfield(state, envIndex, "context");

    lua_getref(state, session.callbackRef);
    if (lua_isfunction(state, -1))
    {
        if (lua_pcall(state, 0, 0, 0) != LUA_OK)
        {
            std::fprintf(stderr, "debugger callback error: %s\n", lua_tostring(state, -1));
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
            lua_unref(state, session.reportRef);
        session.reportRef = session.pendingReportRef;
        session.pendingReportRef = LUA_NOREF;
    }

    lua_settop(state, restore);
    elevated = false;
    session.inCallback = false;
    --gDebuggerCallbackDepth;

    if (session.exitRequested)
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

void Debugger::Impl::step(lua_State* state, Session& session)
{
    if (!session.enabled || session.inCallback)
        return;

    // Watches armed before their target existed -- the normal case for anything
    // armed from the init call. A name search is far too expensive to run on
    // every instruction, but a local only comes into scope at a new line, so
    // retrying when the line changes is both cheap and timely.
    if (session.pendingWatches > 0)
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
    if (session.pendingWatches > 0)
    {
        for (Watch& watch : session.watches)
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
            --session.pendingWatches;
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
    if (!pc || pc <= proto->code)
        return;
    --pc;
    const Instruction instruction = *pc;
    const int opcode = LUAU_INSN_OP(instruction);

    const bool anyLine = [&] {
        for (const Watch& watch : session.watches)
            if (watch.enabled && (watch.kind == Kind::Line || watch.kind == Kind::Step))
                return true;
        return false;
    }();

    // A stop raised by an environment-log channel fires on the next
    // instruction, not the next line change. Waiting for a line change is
    // right for step(), which means "the next source line", but wrong here:
    // the access already happened, and an obfuscated chunk is routinely a
    // single line for its whole body -- the line never changes, so the stop
    // could never be delivered on exactly the targets this exists for.
    if (session.stepOnce && !session.envAccessName.empty())
    {
        session.stepOnce = false;
        session.stepOnceWatch.kind = Kind::Step;
        session.stepOnceWatch.name = session.envAccessName;
        session.envAccessName.clear();
        session.lastLine = trueLine(proto, pc);
        session.lastProto = proto;
        fire(state, session, session.stepOnceWatch, "envlog", {});
        return;
    }

    // --- line stepping and execution breakpoints -------------------------
    if (anyLine || session.stepOnce)
    {
        // Read the line straight out of the prototype's line table. Going
        // through lua_getinfo here means filling a whole lua_Debug for every
        // instruction executed, which roughly doubles the cost of having any
        // line breakpoint armed.
        const int line = trueLine(proto, pc);
        if (line != session.lastLine || proto != session.lastProto)
        {
            session.lastLine = line;
            session.lastProto = proto;

            if (session.stepOnce)
            {
                session.stepOnce = false;
                session.stepOnceWatch.kind = Kind::Step;
                if (!session.envAccessName.empty())
                {
                    session.stepOnceWatch.name = session.envAccessName;
                    session.envAccessName.clear();
                    fire(state, session, session.stepOnceWatch, "envlog", {});
                }
                else
                {
                    session.stepOnceWatch.name = "step";
                    fire(state, session, session.stepOnceWatch, "step", {});
                }
            }

            for (Watch& watch : session.watches)
            {
                if (!watch.enabled)
                    continue;
                if (watch.kind == Kind::Step)
                {
                    fire(state, session, watch, "step", {});
                    continue;
                }
                if (watch.kind != Kind::Line || watch.line != line)
                    continue;
                if (!watch.source.empty())
                {
                    lua_Debug info{};
                    if (lua_getinfo(state, 0, "s", &info) != 0 && info.short_src
                        && std::string(info.short_src).find(watch.source) == std::string::npos)
                        continue;
                }
                fire(state, session, watch, "execute", {});
            }
        }
    }

    // --- variable writes, by value change --------------------------------
    // Change detection rather than opcode matching: a local is written by many
    // different instructions, and a call result lands in one with no store
    // instruction at all.
    for (Watch& watch : session.watches)
    {
        if (!watch.enabled || watch.kind != Kind::Variable || !wantsWrite(watch.access))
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
    for (const Watch& watch : session.watches)
        if (watch.enabled && (watch.kind == Kind::Table || watch.kind == Kind::Global))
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

    for (Watch& watch : session.watches)
    {
        if (!watch.enabled)
            continue;
        if (isWrite && !wantsWrite(watch.access))
            continue;
        if (isRead && !wantsRead(watch.access))
            continue;

        if (watch.kind == Kind::Global && isGlobal)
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

        // Copy the values out before firing: building `context` pushes enough
        // to reallocate the stack, and these point into it.
        const std::string capturedKey = key;
        TValue capturedValue{};
        const bool haveValue = newValue != nullptr;
        if (haveValue)
            capturedValue = *newValue;
        TValue capturedTarget{};
        const bool haveTarget = tableSlot != nullptr;
        if (haveTarget)
            capturedTarget = *tableSlot;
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

void Debugger::Impl::onDebugStep(lua_State* state, lua_Debug* ar)
{
    Debugger* debugger = gActive;
    Impl* impl = debugger ? debugger->implForCallbacks() : nullptr;
    if (impl && impl->previousDebugStep)
        impl->previousDebugStep(state, ar);
    if (!impl)
        return;

    if (impl->hardExit && !impl->elevated)
        luaL_error(state, "%s", impl->hardExitReason.c_str());

    Session* session = impl->existingSession(state);
    if (!session)
    {
        // First instruction this thread executes under stepping. If a script
        // was named on the command line, run it once here so it can arm its own
        // breakpoints -- that is what makes the setup a Lua problem instead of
        // a command-line one, and it has to happen on this thread because a
        // session belongs to the thread that armed it.
        if (impl->initialCallbackPath.empty())
            return;
        Session& fresh = impl->sessionFor(state);
        impl->seedSession(state, fresh);
        impl->runInit(state, fresh);
        return;
    }
    if (!session->initialised && !impl->initialCallbackPath.empty())
    {
        impl->runInit(state, *session);
        return;
    }
    impl->step(state, *session);
}

// The one-off setup call. `context.event` is "init" and none of the stop fields
// are set, so a script can tell it apart and arm breakpoints instead of
// reporting one.
void Debugger::Impl::runInit(lua_State* state, Session& session)
{
    if (session.initialised || session.inCallback)
        return;
    session.initialised = true;
    if (session.callbackRef == LUA_NOREF)
        return;
    session.initWatch.kind = Kind::Init;
    session.initWatch.name = "init";
    fire(state, session, session.initWatch, "init", {});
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

int lSetCallback(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    Session* session = sessionOf(state, true);
    if (!impl || !session)
        return 0;

    if (lua_isnoneornil(state, 1))
    {
        // The old callback stays retained; only this session stops using it.
        session->callbackRef = LUA_NOREF;
        return 0;
    }

    if (lua_isfunction(state, 1))
    {
        impl->ensureCallbackEnv(state, *session);
        lua_pushvalue(state, 1);
        lua_getref(state, session->callbackEnvRef);
        lua_setfenv(state, -2);
        const int reference = lua_ref(state, -1);
        lua_pop(state, 1);
        impl->retainedCallbacks.push_back(reference);
        session->callbackRef = reference;
        return 0;
    }

    std::size_t length = 0;
    const char* source = luaL_checklstring(state, 1, &length);
    std::string error;
    if (!impl->loadCallback(state, *session, std::string_view(source, length),
            "=debugger-callback", false, error))
        luaL_error(state, "%s", error.c_str());
    return 0;
}

int lBreakpoint(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    Session* session = sessionOf(state, true);
    if (!impl || !session)
        return 0;
    luaL_checktype(state, 1, LUA_TTABLE);

    Watch watch;
    watch.id = session->nextId++;
    watch.kind = Kind::Line;
    watch.line = integerField(state, 1, "line", -1);
    watch.source = stringField(state, 1, "source");
    watch.name = watch.source.empty()
        ? ("line " + std::to_string(watch.line))
        : (watch.source + ":" + std::to_string(watch.line));
    if (watch.line < 0)
        luaL_error(state, "debugger.breakpoint requires a line");

    session->watches.push_back(watch);
    impl->enableStepping(state, *session);
    lua_pushinteger(state, watch.id);
    return 1;
}

int lStep(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    Session* session = sessionOf(state, true);
    if (!impl || !session)
        return 0;

    const bool wanted = lua_isnoneornil(state, 1) ? true : lua_toboolean(state, 1) != 0;
    for (auto iterator = session->watches.begin(); iterator != session->watches.end();)
        iterator = iterator->kind == Kind::Step ? session->watches.erase(iterator) : iterator + 1;

    if (!wanted)
        return 0;

    Watch watch;
    watch.id = session->nextId++;
    watch.kind = Kind::Step;
    watch.name = "step";
    session->watches.push_back(watch);
    impl->enableStepping(state, *session);
    lua_pushinteger(state, watch.id);
    return 1;
}

int lWatch(lua_State* state)
{
    Debugger::Impl* impl = activeImpl();
    Session* session = sessionOf(state, true);
    if (!impl || !session)
        return 0;
    luaL_checktype(state, 1, LUA_TTABLE);

    const std::string kindText = stringField(state, 1, "kind");
    Watch watch;
    watch.id = session->nextId++;
    watch.access = parseAccess(state, 1, "access");
    watch.name = stringField(state, 1, "name");
    watch.level = integerField(state, 1, "level", -1);

    if (watch.name.empty())
        luaL_error(state, "debugger.watch requires a name");

    if (kindText == "table") watch.kind = Kind::Table;
    else if (kindText == "variable") watch.kind = Kind::Variable;
    else if (kindText == "buffer") watch.kind = Kind::Buffer;
    else if (kindText == "instance") watch.kind = Kind::Instance;
    else if (kindText == "global") watch.kind = Kind::Global;
    else luaL_error(state, "debugger.watch kind must be table, variable, buffer, instance or global");

    if (watch.kind != Kind::Global)
    {
        // A watch armed from the init call names something the script has not
        // declared yet, so a miss here is normal rather than an error. The name
        // is retried as the program runs; xdebug.list() reports which watches
        // are still waiting.
        int localIndex = -1;
        const int level = resolveName(state, watch.name, watch.level,
            watch.kind == Kind::Variable ? &localIndex : nullptr, 1);
        const bool resolved = level >= 0
            && (watch.kind != Kind::Variable || localIndex >= 0);
        if (resolved)
        {
            bindWatchTarget(state, watch, level, localIndex);
            lua_pop(state, 1);
        }
        else
        {
            if (level >= 0)
                lua_pop(state, 1);
            watch.pending = true;
            ++session->pendingWatches;
        }
    }

    session->watches.push_back(watch);
    if (Debugger::Impl::needsStepping(*session))
        impl->enableStepping(state, *session);
    lua_pushinteger(state, watch.id);
    return 1;
}

// Kind name -> enum, shared by addbreak and removebreak.
bool parseKind(const std::string& text, Kind& out)
{
    if (text == "table") out = Kind::Table;
    else if (text == "variable" || text == "local") out = Kind::Variable;
    else if (text == "buffer") out = Kind::Buffer;
    else if (text == "instance") out = Kind::Instance;
    else if (text == "global") out = Kind::Global;
    else if (text == "line" || text == "execute") out = Kind::Line;
    else if (text == "step") out = Kind::Step;
    else return false;
    return true;
}

// xdebug.addbreak(type, spec) -- one entry point for every breakpoint kind.
// `spec` carries whatever that kind needs: {line=, source=} for "line",
// {name=, access=, level=} for the data kinds, nothing for "step".
int lAddBreak(lua_State* state)
{
    const std::string typeText = luaL_checkstring(state, 1);
    Kind kind = Kind::Table;
    if (!parseKind(typeText, kind))
        luaL_error(state, "xdebug.addbreak: unknown breakpoint type '%s'", typeText.c_str());

    // Everything below reuses the specific constructors, so there is one
    // implementation of each kind rather than two that can drift.
    if (lua_isnoneornil(state, 2))
        lua_newtable(state);
    else
        luaL_checktype(state, 2, LUA_TTABLE);
    lua_settop(state, 2);

    if (kind == Kind::Step)
    {
        lua_pushboolean(state, 1);
        lua_replace(state, 1);
        lua_settop(state, 1);
        return lStep(state);
    }
    if (kind == Kind::Line)
    {
        lua_replace(state, 1);
        lua_settop(state, 1);
        return lBreakpoint(state);
    }

    // The data kinds go through watch, which reads `kind` from the spec.
    lua_pushlstring(state, typeText.data(), typeText.size());
    lua_setfield(state, 2, "kind");
    lua_replace(state, 1);
    lua_settop(state, 1);
    return lWatch(state);
}

// xdebug.removebreak(type, spec) -- drop every breakpoint of `type` that
// matches what `spec` names: a line for "line", a name for the data kinds. An
// empty spec removes every breakpoint of that type. Returns how many went.
int lRemoveBreak(lua_State* state)
{
    Session* session = sessionOf(state, false);
    const std::string typeText = luaL_checkstring(state, 1);
    Kind kind = Kind::Table;
    if (!parseKind(typeText, kind))
        luaL_error(state, "xdebug.removebreak: unknown breakpoint type '%s'", typeText.c_str());

    const bool haveSpec = lua_istable(state, 2);
    const std::string name = haveSpec ? stringField(state, 2, "name") : std::string{};
    const std::string source = haveSpec ? stringField(state, 2, "source") : std::string{};
    const int line = haveSpec ? integerField(state, 2, "line", -1) : -1;
    const int level = haveSpec ? integerField(state, 2, "level", -1) : -1;

    int removed = 0;
    if (session)
    {
        for (auto iterator = session->watches.begin(); iterator != session->watches.end();)
        {
            bool match = iterator->kind == kind;
            if (match && kind == Kind::Line)
            {
                if (line >= 0 && iterator->line != line)
                    match = false;
                if (!source.empty() && iterator->source != source)
                    match = false;
            }
            else if (match)
            {
                if (!name.empty() && iterator->name != name)
                    match = false;
                if (level >= 0 && iterator->level != level)
                    match = false;
            }

            if (match)
            {
                iterator = session->watches.erase(iterator);
                ++removed;
            }
            else
            {
                ++iterator;
            }
        }
    }
    lua_pushinteger(state, removed);
    return 1;
}

// Bind a watch to the value on top of the stack. Pops nothing.
void bindWatchTarget(lua_State* state, Watch& watch, int level, int localIndex)
{
    if (watch.kind == Kind::Variable)
    {
        watch.localIndex = localIndex;
        watch.frameDepth = static_cast<int>(state->ci - state->base_ci) - level;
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

int lRemove(lua_State* state)
{
    Session* session = sessionOf(state, false);
    const int id = luaL_checkinteger(state, 1);
    if (session)
    {
        for (auto iterator = session->watches.begin(); iterator != session->watches.end(); ++iterator)
        {
            if (iterator->id == id)
            {
                session->watches.erase(iterator);
                lua_pushboolean(state, 1);
                return 1;
            }
        }
    }
    lua_pushboolean(state, 0);
    return 1;
}

int lClear(lua_State* state)
{
    if (Session* session = sessionOf(state, false))
        session->watches.clear();
    return 0;
}

// xdebug.envlog(channel, on, mode)
//   channel 1 = C-function calls, 2 = globals that resolved to nil,
//           3 = reads of environment table members
//   on      true/false, or "all" to apply to every channel at once
//   mode    "file"   write to log.txt only
//           "debug"  interrupt the debugger only, nothing written
//           "xdebug" both
// Omitting the mode means "debug".
int lEnvLog(lua_State* state)
{
    const int channel = static_cast<int>(luaL_checkinteger(state, 1));
    if (channel < 1 || channel > 3)
        luaL_error(state, "xdebug.envlog: channel must be 1, 2 or 3");

    bool enabled = false;
    bool everyChannel = false;
    if (lua_isboolean(state, 2))
    {
        enabled = lua_toboolean(state, 2) != 0;
    }
    else
    {
        const char* text = luaL_checkstring(state, 2);
        if (std::strcmp(text, "all") == 0)
        {
            enabled = true;
            everyChannel = true;
        }
        else
        {
            luaL_error(state, "xdebug.envlog: expected a boolean or 'all'");
        }
    }

    // Omitting the mode means "debug": interrupt the debugger, write
    // nothing.
    bool toFile = false;
    bool brk = true;
    if (!lua_isnoneornil(state, 3))
    {
        const char* mode = luaL_checkstring(state, 3);
        if (std::strcmp(mode, "file") == 0)
        {
            toFile = true;
            brk = false;
        }
        else if (std::strcmp(mode, "debug") == 0)
        {
            toFile = false;
            brk = true;
        }
        else if (std::strcmp(mode, "xdebug") == 0)
        {
            toFile = true;
            brk = true;
        }
        else
        {
            luaL_error(state, "xdebug.envlog: mode must be 'file', 'debug' or 'xdebug'");
        }
    }

    bool applied = false;
    if (everyChannel)
    {
        for (int each = 1; each <= 3; ++each)
            applied = vmCaptureConfigureEnvLog(state, each, true, 0, brk, toFile) || applied;
    }
    else
    {
        applied = vmCaptureConfigureEnvLog(state, channel, enabled, 0, brk, toFile);
    }
    // The capture accepting the configuration does not mean a stop can actually
    // be raised: a break-requesting mode needs a live debugger. Reporting only
    // "configured" made an arm that could never stop look successful.
    lua_pushboolean(state, applied ? 1 : 0);
    Debugger* activeDebugger = Debugger::active();
    if (applied && brk && (!activeDebugger || !activeDebugger->hasCallback()))
    {
        lua_pushliteral(state, "configured, but no debugger callback is set to break into");
        return 2;
    }
    return 1;
}

int lList(lua_State* state)
{
    Session* session = sessionOf(state, false);
    lua_newtable(state);
    if (!session)
        return 1;
    int written = 0;
    for (const Watch& watch : session->watches)
    {
        lua_createtable(state, 0, 8);
        lua_pushinteger(state, watch.id); lua_setfield(state, -2, "id");
        lua_pushstring(state, kindName(watch.kind)); lua_setfield(state, -2, "kind");
        lua_pushlstring(state, watch.name.data(), watch.name.size()); lua_setfield(state, -2, "name");
        lua_pushinteger(state, watch.level); lua_setfield(state, -2, "level");
        lua_pushinteger(state, watch.line); lua_setfield(state, -2, "line");
        lua_pushinteger(state, watch.hits); lua_setfield(state, -2, "hits");
        lua_pushboolean(state, watch.enabled); lua_setfield(state, -2, "enabled");
        lua_pushboolean(state, watch.pending); lua_setfield(state, -2, "pending");
        lua_pushstring(state,
            watch.access == Access::Read ? "read" : watch.access == Access::Both ? "both" : "write");
        lua_setfield(state, -2, "access");
        lua_rawseti(state, -2, ++written);
    }
    return 1;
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
        lua_settop(state, first - 1);
        return 0;
    }

    // Nobody owns it: define it on the thread's own environment.
    lua_pushvalue(state, 2);
    lua_pushvalue(state, 3);
    lua_rawset(state, first);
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

int lScriptEnv(lua_State* state)
{
    // A full-access reference to the debugged environment: reads resolve
    // through the real chain, writes reach the table that owns the name (so
    // assigning nil removes it), and generalized iteration lists everything.
    lua_pushthread(state);
    lua_getfenv(state, -1);
    const int scriptEnv = lua_gettop(state);

    lua_newtable(state); // the proxy itself stays empty so __newindex always fires
    lua_newtable(state);
    lua_pushvalue(state, scriptEnv);
    lua_pushthread(state);
    lua_pushcclosure(state, &lFullEnvIndex, "__index", 2);
    lua_setfield(state, -2, "__index");
    lua_pushvalue(state, scriptEnv);
    lua_pushthread(state);
    lua_pushcclosure(state, &lFullEnvNewIndex, "__newindex", 2);
    lua_setfield(state, -2, "__newindex");
    lua_pushvalue(state, scriptEnv);
    lua_pushthread(state);
    lua_pushcclosure(state, &lFullEnvIter, "__iter", 2);
    lua_setfield(state, -2, "__iter");
    lua_setmetatable(state, -2);

    lua_replace(state, scriptEnv);
    lua_settop(state, scriptEnv);
    return 1;
}

int lEnable(lua_State* state)
{
    if (Session* session = sessionOf(state, true))
        session->enabled = lua_isnoneornil(state, 1) ? true : lua_toboolean(state, 1) != 0;
    return 0;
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
        gActive = nullptr;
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

void Debugger::breakAtNextLine(lua_State* state, const char* label)
{
    // Sessions are per thread, so this has to arm the thread that is
    // actually running -- arming the global state's session stops nothing.
    lua_State* target = state ? state : impl_->globalState;
    Session& session = impl_->sessionFor(target);
    session.stepOnce = true;
    if (label && label[0])
        session.envAccessName = label;
    impl_->enableStepping(target, session);
}

bool Debugger::hasCallback() const
{
    if (!impl_->initialCallbackPath.empty())
        return true;
    for (const auto& entry : impl_->sessions)
        if (entry.second.callbackRef != LUA_NOREF)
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
    Session* session = impl_->existingSession(state);
    if (!session || !session->enabled || session->inCallback)
        return;
    for (Watch& watch : session->watches)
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
    Session* session = impl_->existingSession(state);
    if (!session || !session->enabled || session->inCallback)
        return;
    for (Watch& watch : session->watches)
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

void Debugger::install()
{
    lua_State* state = impl_->globalState;
    lua_createtable(state, 0, 20);

    const auto set = [&](const char* name, lua_CFunction function) {
        lua_pushcfunction(state, function, name);
        lua_setfield(state, -2, name);
    };
    set("addbreak", &lAddBreak);
    set("removebreak", &lRemoveBreak);
    set("setcallback", &lSetCallback);
    set("breakpoint", &lBreakpoint);
    set("watch", &lWatch);
    set("step", &lStep);
    set("remove", &lRemove);
    set("clear", &lClear);
    set("list", &lList);
    set("enable", &lEnable);
    set("getfenv", &lScriptEnv);
    set("envlog", &lEnvLog);

    lua_setglobal(state, "xdebug");
}
// Forwarded unconditionally by the capture's own step hook. Which of the two
// installs debugstep first depends on flags and thread creation order, so the
// capture calls this rather than chaining to whatever it happened to replace.
void debuggerForwardDebugStep(lua_State* state, lua_Debug* ar)
{
    if (Debugger::active())
        Debugger::Impl::onDebugStep(state, ar);
}

} // namespace roblox
