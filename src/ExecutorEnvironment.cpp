#include "ExecutorEnvironment.hpp"
#include "CustomLuauHost.h"
#include "HttpClient.hpp"
#include "VmCapture.hpp"
#include "RobloxDebugger.hpp"
#include "RobloxEnvironment.hpp"
#include "SymbolicEngine.hpp"

#include "lua.h"
#include "lualib.h"

#include "ldo.h"
#include "lfunc.h"
#include "lgc.h"
#include "lmem.h"
#include "lobject.h"
#include "lstate.h"
#include "lstring.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <filesystem>
#include <fstream>
#include <deque>
#include <unordered_set>
#include <utility>
#include <vector>

namespace roblox
{
// Defined in RobloxDebugger.cpp.
bool debuggerInCallback() noexcept;
bool debuggerEnvIsCalling(lua_State* state) noexcept;
// Pushes the xdebug table. It lives in the registry rather than in the guest's
// globals, so this is the only way to reach it from outside the debugger.
void debuggerPushApiTable(lua_State* state) noexcept;
// Whether this native belongs to the debugger environment; secure_call refuses
// to environment-switch one, having nowhere to switch it to.
bool debuggerOwnsNativeFunction(const void* function) noexcept;

namespace
{
template<typename... Args>
[[noreturn]] int raiseLuaError(lua_State* state, const char* format, Args&&... args)
{
    // Report before throwing: --envdump wants errors a pcall will swallow, and
    // once luaL_error unwinds there is nothing left to look at.
    if (vmCaptureWantsEnvironmentErrors())
    {
        char formatted[512];
        std::snprintf(formatted, sizeof(formatted), format, std::forward<Args>(args)...);
        vmCaptureNoteEnvironmentError(state, formatted);
    }
    luaL_error(state, format, std::forward<Args>(args)...);
}

std::vector<std::string_view> splitPath(std::string_view path)
{
    std::vector<std::string_view> parts;
    while (!path.empty())
    {
        const std::size_t separator = path.find('.');
        parts.push_back(path.substr(0, separator));
        if (separator == std::string_view::npos)
            break;
        path.remove_prefix(separator + 1);
    }
    return parts;
}

constexpr const char* kWorkspaceRoot = "workspace";

// The trampoline newcclosure installs to make a Lua function look native.
// Published so a call log can exclude it: wrapping a Lua function is the only
// way a script can manufacture a C closure, so it is the only exclusion such a
// log needs. Set when the executor surface is installed.
const void* gForwardClosureFunction = nullptr;
// The C hook trampoline and the registry key of its hook table, for
// executorHookedByHost (outside the Impl, whose members it cannot name).
lua_CFunction gCHookTrampolineFunction = nullptr;
const char* gHookTableKeyName = nullptr;

// Set from --no-sandbox. Lifts the ./workspace confinement for the file
// routines; see useRealFiles() below for who can reach them at all.
std::atomic<bool> gWorkspaceUnconfined{false};

// Set when the executor surface was taken out of the guest's tables and handed
// to the debugger environment alone -- the --roblox --debugger case. There the
// guest cannot name writefile at all, so every call is the operator's own.
std::atomic<bool> gDebuggerOwnsFileSurface{false};

// Whether a file call works on real files rather than the in-memory ones.
//
// It used to be `debuggerInCallback()` alone, which asks "are we inside an
// xdebug callback right now". That is the wrong question. A hook the debugger
// script installs -- hookfunction(loadstring, ...) -- runs during GUEST
// execution, so the answer was false and the write went silently to the virtual
// filesystem: readfile could read it straight back, nothing reached the disk,
// and no error was raised. Files written from the debugger script's top level
// were not even visible to its own hooks, which reported "virtual file does not
// exist" for a file that did exist.
//
// What matters is whose code is calling, not where the interpreter happens to
// be. When the executor surface belongs to the debugger alone, only the
// operator can call these, hooks included.
// Two environments, two answers:
//
//   the debugger's own code   -- setup script, and any hook it installed --
//                                always writes real files. It is the operator.
//   the program under study    -- virtual filesystem, unless --no-sandbox says
//                                the executor environment may touch the disk.
//
// Either way the write stays inside ./workspace until --no-sandbox lifts that
// too, so "can write at all" and "can write anywhere" stay separate questions.
bool useRealFiles(lua_State* state) noexcept
{
    return debuggerInCallback() || debuggerEnvIsCalling(state) || gDebuggerOwnsFileSurface.load()
        || gWorkspaceUnconfined.load();
}

std::optional<std::string> virtualPath(lua_State* state, int index)
{
    std::size_t length = 0;
    const char* raw = luaL_checklstring(state, index, &length);
    std::string path(raw, length);
    std::replace(path.begin(), path.end(), '\\', '/');
    while (path.starts_with("./"))
        path.erase(0, 2);
    while (!path.empty() && path.back() == '/')
        path.pop_back();
    if (path.empty() || path.front() == '/' || path.find(':') != std::string::npos)
        return std::nullopt;

    std::size_t offset = 0;
    while (offset <= path.size())
    {
        const std::size_t end = path.find('/', offset);
        const std::string_view part(path.data() + offset,
            (end == std::string::npos ? path.size() : end) - offset);
        if (part.empty() || part == "..")
            return std::nullopt;
        if (end == std::string::npos)
            break;
        offset = end + 1;
    }
    return path;
}

// Inside a debugger callback the file routines work on real files instead of
// the virtual ones, rooted at ./workspace. The path is normalised by the same
// rules, so an absolute path, a drive letter or a `..` is still refused and
// nothing can be written outside the folder. The folder is created on demand.
std::optional<std::filesystem::path> workspaceFile(lua_State* state, int index)
{
    // "" and "." name the workspace root itself, which the virtual-path rules
    // reject as an empty path. Listing the root is a reasonable thing to ask.
    std::size_t rawLength = 0;
    const char* raw = luaL_optlstring(state, index, "", &rawLength);
    const std::string_view text(raw, rawLength);
    std::error_code rootError;
    std::filesystem::create_directories(kWorkspaceRoot, rootError);
    if (text.empty() || text == "." || text == "./" || text == "/")
        return std::filesystem::path(kWorkspaceRoot);

    if (gWorkspaceUnconfined.load())
    {
        // An absolute path is taken as given; a relative one still lands under
        // ./workspace, so scripts that work today keep working.
        const std::filesystem::path direct(text);
        std::error_code error;
        if (direct.is_absolute())
        {
            std::filesystem::create_directories(direct.parent_path(), error);
            return direct;
        }
        std::filesystem::create_directories(kWorkspaceRoot, error);
        return std::filesystem::path(kWorkspaceRoot) / direct;
    }

    const auto relative = virtualPath(state, index);
    if (!relative)
        return std::nullopt;
    std::error_code error;
    std::filesystem::create_directories(kWorkspaceRoot, error);
    return std::filesystem::path(kWorkspaceRoot) / *relative;
}

// `workspace` is relative, so it resolves against the process's working
// directory. A refusal that does not say which directory sends people looking
// for a file that was written somewhere else entirely.
std::string workspaceRootDescription()
{
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(kWorkspaceRoot, error);
    return error ? std::string(kWorkspaceRoot) : absolute.string();
}

// Said once, the first time a write lands in memory instead of on disk. The
// virtual filesystem is a deliberate and tested property of --executor, but a
// write that reports success and leaves nothing behind is indistinguishable
// from a broken tool, which is how it has been read more than once.
void noteVirtualWrite(const char* routine)
{
    static std::atomic<bool> said{false};
    if (said.exchange(true))
        return;
    std::fprintf(stderr,
        "note: %s wrote to the in-memory executor filesystem, not to disk, "
        "so nothing is left behind when the run ends.\n"
        "      Pass --no-sandbox to write real files; relative paths land in %s.\n",
        routine, workspaceRootDescription().c_str());
    std::fflush(stderr);
}

bool workspaceWrite(const std::filesystem::path& path, std::string_view bytes, bool append)
{
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    std::ofstream out(path,
        std::ios::binary | (append ? std::ios::app : std::ios::trunc));
    if (!out)
        return false;
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(out);
}


std::string parentPath(std::string_view path)
{
    const std::size_t separator = path.rfind('/');
    return separator == std::string_view::npos ? std::string{} : std::string(path.substr(0, separator));
}

constexpr char kBase64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64Encode(std::string_view input)
{
    std::string output;
    output.reserve(((input.size() + 2) / 3) * 4);
    for (std::size_t offset = 0; offset < input.size(); offset += 3)
    {
        const std::uint32_t a = static_cast<unsigned char>(input[offset]);
        const std::uint32_t b = offset + 1 < input.size()
            ? static_cast<unsigned char>(input[offset + 1]) : 0;
        const std::uint32_t c = offset + 2 < input.size()
            ? static_cast<unsigned char>(input[offset + 2]) : 0;
        const std::uint32_t value = (a << 16u) | (b << 8u) | c;
        output.push_back(kBase64Alphabet[(value >> 18u) & 63u]);
        output.push_back(kBase64Alphabet[(value >> 12u) & 63u]);
        output.push_back(offset + 1 < input.size() ? kBase64Alphabet[(value >> 6u) & 63u] : '=');
        output.push_back(offset + 2 < input.size() ? kBase64Alphabet[value & 63u] : '=');
    }
    return output;
}

int base64Value(unsigned char ch)
{
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

std::optional<std::string> base64Decode(std::string_view input)
{
    std::string compact;
    compact.reserve(input.size());
    for (unsigned char ch : input)
        if (!std::isspace(ch)) compact.push_back(static_cast<char>(ch));
    if (compact.size() % 4 != 0)
        return std::nullopt;

    std::string output;
    output.reserve((compact.size() / 4) * 3);
    for (std::size_t offset = 0; offset < compact.size(); offset += 4)
    {
        const int a = base64Value(static_cast<unsigned char>(compact[offset]));
        const int b = base64Value(static_cast<unsigned char>(compact[offset + 1]));
        const int c = compact[offset + 2] == '=' ? 0 :
            base64Value(static_cast<unsigned char>(compact[offset + 2]));
        const int d = compact[offset + 3] == '=' ? 0 :
            base64Value(static_cast<unsigned char>(compact[offset + 3]));
        if (a < 0 || b < 0 || c < 0 || d < 0 ||
            (compact[offset + 2] == '=' && compact[offset + 3] != '='))
            return std::nullopt;
        const std::uint32_t value = (static_cast<std::uint32_t>(a) << 18u) |
            (static_cast<std::uint32_t>(b) << 12u) |
            (static_cast<std::uint32_t>(c) << 6u) | static_cast<std::uint32_t>(d);
        output.push_back(static_cast<char>((value >> 16u) & 0xffu));
        if (compact[offset + 2] != '=') output.push_back(static_cast<char>((value >> 8u) & 0xffu));
        if (compact[offset + 3] != '=') output.push_back(static_cast<char>(value & 0xffu));
    }
    return output;
}

std::uint64_t stableHash(std::string_view text, std::string_view salt = {})
{
    std::uint64_t value = 1469598103934665603ull;
    for (unsigned char ch : salt)
    {
        value ^= ch;
        value *= 1099511628211ull;
    }
    for (unsigned char ch : text)
    {
        value ^= ch;
        value *= 1099511628211ull;
    }
    return value;
}

Closure* luaClosure(lua_State* state, int index)
{
    if (!lua_isfunction(state, index))
        return nullptr;
    return reinterpret_cast<Closure*>(const_cast<void*>(lua_topointer(state, index)));
}

Proto* luaProto(lua_State* state, int index)
{
    Closure* closure = luaClosure(state, index);
    return closure && !closure->isC ? closure->l.p : nullptr;
}

void pushTValue(lua_State* state, const TValue* value)
{
    lua_checkstack(state, 1);
    setobj2s(state, state->top, value);
    ++state->top;
}

void pushProtoClosure(lua_State* state, Proto* proto)
{
    if (!proto)
    {
        lua_pushnil(state);
        return;
    }
    luaC_checkGC(state);
    luaC_threadbarrier(state);
    lua_checkstack(state, 1);
    Closure* closure = luaF_newLclosure(state, proto->nups, state->gt, proto);
    for (int index = 0; index < proto->nups; ++index)
        setnilvalue(&closure->l.uprefs[index]);
    setclvalue(state, state->top, closure);
    ++state->top;
}
} // namespace

// The VM's single-step callback carries no user pointer of its own --
// lua_Callbacks::userdata already belongs to LuauRuntime -- so the environment
// that installed a debug hook is reached through this. One executor environment
// exists per process.
struct ExecutorEnvironmentImplTag;

struct ExecutorEnvironment::Impl
{
    lua_State* globalState = nullptr;
    // Hooked closure -> hook function, and the shared zero-upvalue proto every
    // hooked Lua closure is pointed at.
    static constexpr const char* kHookTableKey = "__customluau_hook_table";
    // The executor half, parked where the debugger can find it even when
    // the guest environment does not chain through it.
    static constexpr const char* kGenvKey = "__customluau_executor_genv";
    // Members the executor added to existing tables (debug.getproto, crypt.*).
    // They live inside tables the guest shares, so hiding the executor from the
    // guest means taking these back out again, not just rerouting the globals.
    static constexpr const char* kTableMembersKey = "__customluau_executor_members";
    struct TableAddition { std::string parent; std::string leaf; int originalRef = LUA_NOREF; };
    std::vector<TableAddition> tableAdditions;
    bool sandbox = true;
    bool exposeToGuest = true;
    // Set of hook closures, so a stack walk can recognise a hook frame.
    static constexpr const char* kHookFuncSetKey = "__customluau_hook_funcs";
    // A hooked Lua closure's own dispatch environment -> the environment it
    // had, weak-keyed (see pushHookEnvironment).
    static constexpr const char* kHookEnvKey = "__customluau_hook_envs";
    // original closure -> the target hooked over it (concealed hooks only).
    static constexpr const char* kOriginalTargetsKey = "CustomLuau.Executor.HookOriginals";
    int trampolineRef = LUA_NOREF;
    // The same trampoline in the host's private ref store: what hookfunction
    // uses (the registry slot above is the guest's to edit through
    // debug.getregistry), and what keeps trampolineProto alive.
    int trampolinePrivateRef = LUA_NOREF;
    // The private environment hooked Lua closures run their trampoline in.
    int hookEnvRef = LUA_NOREF;
    // The stock getfenv/setfenv the stealth versions delegate to.
    int realGetfenvRef = LUA_NOREF;
    int realSetfenvRef = LUA_NOREF;
    Proto* trampolineProto = nullptr;
    // The real debug.info / debug.traceback, captured before they are replaced
    // by the stealth versions that hide hook machinery frames.
    int realDebugInfoRef = LUA_NOREF;
    int realTracebackRef = LUA_NOREF;
    // The stock C implementations, invoked IN the stealth function's own frame
    // rather than through a nested call -- see lStealthGetfenv.
    lua_CFunction realDebugInfoFn = nullptr;
    lua_CFunction realGetfenvFn = nullptr;
    lua_CFunction realSetfenvFn = nullptr;
    lua_CFunction realErrorFn = nullptr;
    lua_CFunction realAssertFn = nullptr;
    CompileCallback compile;
    // Virtual files live in RAM for the life of the process, so each one is
    // capped. A script that writes without bound would otherwise grow the
    // host until it is killed, and a killed host loses every artefact the
    // run was producing.
    static constexpr std::size_t kMaxVirtualFileBytes = 2u * 1024u * 1024u;
    std::unordered_map<std::string, std::string> files;
    std::unordered_set<std::string> folders{std::string{}};
    std::unordered_set<const void*> invalidatedCacheEntries;
    std::mt19937_64 random{0x435553544f4d4c55ull};
    int robloxEnvironmentRef = LUA_NOREF;
    // lua_pushcclosure keeps the debug-name pointer rather than copying the
    // string, so every name handed to it has to outlive the closure. A deque
    // is used because its elements keep their addresses as it grows.
    std::deque<std::string> debugNames;
    // The two halves of the default environment. getgenv() owns everything the
    // executor added; getrenv() owns everything that was there before it. The
    // globals table itself is emptied and resolves through both, so a write to
    // either table changes what the running script sees.
    int genvRef = LUA_NOREF;
    // The executor's own _G. Separate from the Roblox one, which stays
    // reachable as getrenv()._G.
    int execGlobalsRef = LUA_NOREF;
    int renvRef = LUA_NOREF;
    int threadIdentity = 2;
    double fpsCap = 0.0;
    std::string clipboard;
    std::string teleportQueue;
    // debug.setproto and anything else that can leave the VM invalid.
    bool unsafe = false;

    // What hookfunction replaced, so restorefunction can put it back. The
    // original is kept as the clone hookfunction already builds -- for a Lua
    // target the hook overwrites the prototype and nils the upvalues, so
    // without this the original is reachable only through a return value the
    // caller is free to discard.
    struct HookRecord
    {
        int originalRef = LUA_NOREF;
        // Hooked from inside a debugger callback. Only the debugger may undo it.
        bool byDebugger = false;
        // Installed with xdebug.hookfunc: debug queries answer for the original,
        // so the hook cannot be found by asking about the function.
        bool concealed = false;
        // False for a record a CLONE inherited. The clone borrows the hooking
        // record's originalRef rather than minting its own, so only the owner
        // may unref it -- see inheritHookEntry.
        bool ownsOriginal = true;
        // originalRef lives in the debugger's private ref store, not the
        // registry: a debugger-level hook must not move the guest's ref slots.
        bool privateRef = false;
        // *** HOOKS STACK. *** When a function that is already hooked is hooked
        // again, the record it had is kept here with a ref to the hook that was
        // dispatching, so restoring the newer hook puts the older one back.
        // Without it a guest hooking a function the debugger had hooked
        // replaced the debugger's record outright, its `original` was a bare
        // trampoline clone that dispatched to nothing ("hook dispatch found no
        // hook"), and restorefunction then removed the debugger's hook too.
        std::shared_ptr<HookRecord> below;
        int belowHookRef = LUA_NOREF;
        // Which closure this record is for, by IDENTITY: hookTargetsRef's
        // weak table maps the serial to it. See liveRecord.
        int serial = 0;
    };

    static void pushHookOriginal(lua_State* state, const HookRecord& record)
    {
        if (record.privateRef)
            debuggerGetRef(state, record.originalRef);
        else
            lua_getref(state, record.originalRef);
    }

    static void releaseHookOriginal(lua_State* state, const HookRecord& record)
    {
        if (record.privateRef)
            debuggerUnref(state, record.originalRef);
        else
            lua_unref(state, record.originalRef);
    }
    std::unordered_map<const void*, HookRecord> hookRecords;

    // A cooperative mutex for debugger threads that need ordered turns. Every
    // thread here runs on one OS thread, so this orders coroutines rather than
    // guarding memory.
    lua_State* lockOwner = nullptr;
    // Set only while xdebug.hookfunc is delegating to hookfunction.
    bool concealHook = false;

    // Frames hidden by an in-progress secure_call, as inclusive CallInfo offsets
    // from base_ci. The frames stay physically on the stack -- so the call
    // returns normally -- and only the stealth walkers skip them, exactly like a
    // hook's frames. A stack (vector) because secure_calls nest.
    std::vector<std::pair<std::ptrdiff_t, std::ptrdiff_t>> hiddenFrameRanges;

    // Whether the frame at physical level `phys` (from state->ci) is inside an
    // active secure_call range. Offsets from base_ci are stable across the
    // stack/CallInfo reallocation a nested call may trigger, since the frames are
    // never removed. Disabled for the debugger, which sees the true stack.
    [[nodiscard]] bool isHiddenFrameLevel(lua_State* state, int phys) const
    {
        if (phys < 0 || hiddenFrameRanges.empty() || atDebuggerLevel())
            return false;
        const CallInfo* ci = state->ci - phys;
        if (ci < state->base_ci)
            return false;
        const std::ptrdiff_t offset = ci - state->base_ci;
        for (const auto& range : hiddenFrameRanges)
            if (offset >= range.first && offset <= range.second)
                return true;
        return false;
    }

    // *** A HOOK RECORD IS FOR ONE CLOSURE, NOT ONE ADDRESS. *** (security,
    // 2026-10-19) hookRecords is keyed by the target's address, and the hook
    // table that keeps a target reachable has weak keys -- so a hooked closure
    // the guest dropped was collected while its record lived on, and the next
    // closure the allocator put at that address WAS that record's target:
    // restorefunction on it wrote the dead closure's prototype into it. Same
    // size class, more upvalues in the prototype than slots in the closure
    // (32 + 16n bytes: 15 and 16 upvalues share the 288-byte class), so the
    // guest read and wrote an upvalue past the closure's own -- memory the
    // collector never scans. Measured before the fix. Each record now names
    // its closure in a weak table only the host can reach; a record whose
    // closure is gone is released, wherever it is met.
    int hookTargetsRef = LUA_NOREF;
    int nextHookSerial = 0;

    void pushHookTargets(lua_State* state)
    {
        if (hookTargetsRef == LUA_NOREF)
        {
            DebuggerAllocationScope allocation(state);
            lua_newtable(state);
            lua_newtable(state);
            lua_pushliteral(state, "v");
            lua_setfield(state, -2, "__mode");
            lua_setmetatable(state, -2);
            hookTargetsRef = debuggerRef(state, -1);
            lua_pop(state, 1);
        }
        debuggerGetRef(state, hookTargetsRef);
    }

    // Names the closure at `index` as `record`'s target.
    void rememberHookTarget(lua_State* state, HookRecord& record, int index)
    {
        index = lua_absindex(state, index);
        record.serial = ++nextHookSerial;
        pushHookTargets(state);
        lua_pushvalue(state, index);
        lua_rawseti(state, -2, record.serial);
        lua_pop(state, 1);
    }

    // Whether `record` is for the very closure at `index` (and it is alive).
    bool hookTargetIs(lua_State* state, const HookRecord& record, int index)
    {
        if (record.serial == 0)
            return false;
        index = lua_absindex(state, index);
        pushHookTargets(state);
        lua_rawgeti(state, -1, record.serial);
        const bool same = lua_rawequal(state, -1, index) != 0;
        lua_pop(state, 2);
        return same;
    }

    bool hookTargetAlive(lua_State* state, const HookRecord& record)
    {
        if (record.serial == 0)
            return false;
        pushHookTargets(state);
        lua_rawgeti(state, -1, record.serial);
        const bool alive = !lua_isnil(state, -1);
        lua_pop(state, 2);
        return alive;
    }

    // Release what a record holds: its original (and every clone record
    // borrowing that ref -- they would otherwise read a slot handed to
    // something else), the hook beneath, and that one's record in turn.
    // A record's own original, released -- and every clone record borrowing
    // the same ref dropped with it, before the slot can be handed out again.
    void releaseOwnedOriginal(lua_State* state, HookRecord& record)
    {
        if (!record.ownsOriginal || record.originalRef == LUA_NOREF)
            return;
        const int ref = record.originalRef;
        const bool privateRef = record.privateRef;
        releaseHookOriginal(state, record);
        record.originalRef = LUA_NOREF;
        for (auto it = hookRecords.begin(); it != hookRecords.end();)
        {
            if (&it->second != &record && !it->second.ownsOriginal && it->second.originalRef == ref
                && it->second.privateRef == privateRef)
                it = hookRecords.erase(it);
            else
                ++it;
        }
    }

    void releaseHookRecord(lua_State* state, HookRecord& record)
    {
        releaseOwnedOriginal(state, record);
        record.originalRef = LUA_NOREF;
        if (record.belowHookRef != LUA_NOREF)
        {
            if (record.privateRef)
                debuggerUnref(state, record.belowHookRef);
            else
                lua_unref(state, record.belowHookRef);
            record.belowHookRef = LUA_NOREF;
        }
        if (record.below)
        {
            releaseHookRecord(state, *record.below);
            record.below.reset();
        }
        if (record.serial != 0)
        {
            pushHookTargets(state);
            lua_pushnil(state);
            lua_rawseti(state, -2, record.serial);
            lua_pop(state, 1);
            record.serial = 0;
        }
    }

    // The record for the closure at `index`, or end(): a record left behind
    // by a collected closure at the same address is released and dropped.
    std::unordered_map<const void*, HookRecord>::iterator liveRecord(lua_State* state, int index)
    {
        if (!lua_isfunction(state, index))
            return hookRecords.end();
        const auto found = hookRecords.find(lua_topointer(state, index));
        if (found == hookRecords.end())
            return found;
        if (hookTargetIs(state, found->second, index))
            return found;
        HookRecord stale = std::move(found->second);
        hookRecords.erase(found);
        releaseHookRecord(state, stale);
        return hookRecords.end();
    }

    // Every record whose closure has been collected, released.
    void purgeStaleHookRecords(lua_State* state)
    {
        std::vector<const void*> dead;
        for (const auto& [key, record] : hookRecords)
            if (!hookTargetAlive(state, record))
                dead.push_back(key);
        for (const void* key : dead)
        {
            const auto found = hookRecords.find(key);
            if (found == hookRecords.end())
                continue; // dropped as a borrower of an earlier one
            HookRecord stale = std::move(found->second);
            hookRecords.erase(found);
            releaseHookRecord(state, stale);
        }
    }

    [[nodiscard]] HookRecord* hookRecordFor(lua_State* state, int index)
    {
        const auto found = liveRecord(state, index);
        return found == hookRecords.end() ? nullptr : &found->second;
    }

    // True while a debugger callback is on the stack.
    [[nodiscard]] static bool atDebuggerLevel()
    {
        const Debugger* debugger = Debugger::active();
        return debugger && debugger->callbackElevated();
    }

    // The function debug queries should answer about: the original when the
    // hook was installed with xdebug.hookfunc, otherwise the function itself.
    // Leaves the resolved function on the stack and returns its index.
    [[nodiscard]] int resolveConcealed(lua_State* state, int index)
    {
        // A debugger callback is the operator, not the program: it sees the real
        // state, so a concealed hook is not resolved to its original for it. The
        // guest -- the program being deobfuscated -- gets the concealed view, so
        // it cannot tell the function was hooked.
        if (atDebuggerLevel())
            return lua_absindex(state, index);
        HookRecord* record = hookRecordFor(state, index);
        if (!record || !record->concealed || record->originalRef == LUA_NOREF)
            return lua_absindex(state, index);
        pushHookOriginal(state, *record);
        // A borrowed ref outlives its owner if the original was restored while
        // a clone of it is still alive. Concealment then simply stops, rather
        // than handing a non-function to luaProto.
        if (!lua_isfunction(state, -1))
        {
            lua_pop(state, 1);
            return lua_absindex(state, index);
        }
        return lua_gettop(state);
    }
    // Start stepping before the script runs; see --debugger.
    bool stepFromStart = false;
    std::unique_ptr<Debugger> debugger;

    // A debugger callback runs at maximum privilege: it exists to inspect and
    // rewrite a running program, so gating it against that would be pointless.
    [[nodiscard]] bool unsafeAllowed() const
    {
        return unsafe || (debugger && debugger->callbackElevated());
    }

    // debug.sethook state. Luau has no Lua 5.1 hook, so this rides on the VM's
    // single-step callback; see onDebugStep.
    int hookRef = LUA_NOREF;
    std::string hookMask;
    int hookCount = 0;
    int stepsSinceHook = 0;
    int lastLine = -1;
    int lastDepth = 0;
    // Guards against a hook that re-enters the VM triggering itself.
    bool inHook = false;
    // Only restore single-step if this hook is what switched it on.
    bool enabledSingleStep = false;
    void (*previousDebugStep)(lua_State*, lua_Debug*) = nullptr;
    // Set when a hook is installed; read by the static step callback.
    static Impl* gHookOwner;

    Impl(lua_State* state, CompileCallback compiler, bool unsafeEnabled, bool stepFromStartEnabled)
        : globalState(state)
        , compile(std::move(compiler))
        , unsafe(unsafeEnabled)
        , stepFromStart(stepFromStartEnabled)
    {
    }

    ~Impl()
    {
        owners().erase(globalState->global);
        if (robloxEnvironmentRef != LUA_NOREF)
            lua_unref(globalState, robloxEnvironmentRef);
        if (genvRef != LUA_NOREF)
            lua_unref(globalState, genvRef);
        if (execGlobalsRef != LUA_NOREF)
            lua_unref(globalState, execGlobalsRef);
        if (renvRef != LUA_NOREF)
            lua_unref(globalState, renvRef);
    }

    // The impl pointer used to ride on every executor closure as upvalue 1,
    // which left each of them with one upvalue where a genuine Luau builtin
    // has none -- a difference a script can measure without calling anything,
    // and one that showed on debug.info and debug.traceback, which are stock
    // functions the executor replaces.
    //
    // *** NOT IN THE REGISTRY EITHER. *** (security, 2026-10-19) It then lived
    // under a registry key -- but debug.getregistry() writes the guest's edits
    // back into the real registry, and debug.getupvalue on a Roblox-environment
    // closure hands the guest that environment's own Impl pointer as a light
    // userdata. Storing one under the key made every executor function treat
    // one C++ type as another. The pointer now lives on the host's side only,
    // keyed by the Lua state it belongs to: nothing a script can touch.
    static std::unordered_map<const global_State*, Impl*>& owners()
    {
        static std::unordered_map<const global_State*, Impl*> map;
        return map;
    }

    static Impl* owner(lua_State* state)
    {
        const auto found = owners().find(state->global);
        return found == owners().end() ? nullptr : found->second;
    }

    void pushClosure(lua_State* state, lua_CFunction function, const char* debugName)
    {
        lua_pushcclosure(state, function, debugName, 0);
    }

    int ensureParentTable(lua_State* state, const std::vector<std::string_view>& parts)
    {
        lua_getglobal(state, std::string(parts.front()).c_str());
        if (!lua_istable(state, -1))
        {
            lua_pop(state, 1);
            lua_newtable(state);
            lua_pushvalue(state, -1);
            lua_setglobal(state, std::string(parts.front()).c_str());
        }
        for (std::size_t index = 1; index + 1 < parts.size(); ++index)
        {
            const std::string name(parts[index]);
            lua_getfield(state, -1, name.c_str());
            if (!lua_istable(state, -1))
            {
                lua_pop(state, 1);
                lua_newtable(state);
                lua_pushvalue(state, -1);
                lua_setfield(state, -3, name.c_str());
            }
            lua_remove(state, -2);
        }
        return lua_gettop(state);
    }

    // Buffers have no metatable, so a buffer watch has no interception point in
    // the VM. Every buffer write in Luau goes through the buffer library --
    // there is no `b[0] = x` syntax -- so wrapping that library is complete
    // coverage rather than a partial hack.
    // *** IN PLACE, WITH NO UPVALUES. *** The watch used to REPLACE every buffer
    // function with a new C closure carrying four upvalues (owner, write flag,
    // the original, the name). That was visible in every run, debugger or not:
    // debug.getupvalues(buffer.readu8) answered 4 where a client answers 0,
    // getinfo reported nups=4, and the original closures sat in getgc.
    //
    // Now the original closure object is kept and only its C entry point is
    // swapped, to an instantiation of lBufferWatch<Slot> that reports the access
    // and tail-calls the original in the same frame -- same object, same
    // name, same upvalue count, same arity, same argument errors. Each slot is
    // its own function, so a clone (whose entry point is copied) still knows
    // which function it is without a lookup.
    struct BufferWatchSlot
    {
        lua_CFunction original = nullptr;
        bool write = false;
        const char* name = "";
    };
    static constexpr int kBufferWatchSlots = 22;
    static inline BufferWatchSlot bufferWatchSlots[kBufferWatchSlots];
    static inline Impl* bufferWatchOwner = nullptr;

    template <int Slot>
    static int lBufferWatch(lua_State* state)
    {
        const BufferWatchSlot& slot = bufferWatchSlots[Slot];
        Impl* self = bufferWatchOwner;
        if (self && self->debugger && self->debugger->watchingBuffers())
        {
            std::size_t length = 0;
            if (const void* target = lua_tobuffer(state, 1, &length))
                self->debugger->onBufferAccess(state, target, slot.name, slot.write);
        }
        return slot.original(state);
    }

    template <std::size_t... Index>
    static constexpr std::array<lua_CFunction, sizeof...(Index)> makeBufferWatchEntries(
        std::index_sequence<Index...>)
    {
        return {&lBufferWatch<static_cast<int>(Index)>...};
    }
    static inline const std::array<lua_CFunction, kBufferWatchSlots> bufferWatchEntries =
        makeBufferWatchEntries(std::make_index_sequence<kBufferWatchSlots>{});

    void installBufferWatchers()
    {
        lua_State* state = globalState;
        lua_getglobal(state, "buffer");
        if (!lua_istable(state, -1))
        {
            lua_pop(state, 1);
            return;
        }
        bufferWatchOwner = this;

        static constexpr const char* writers[] = {
            "writei8", "writeu8", "writei16", "writeu16", "writei32", "writeu32",
            "writef32", "writef64", "writestring", "writebits", "fill", "copy",
        };
        static constexpr const char* readers[] = {
            "readi8", "readu8", "readi16", "readu16", "readi32", "readu32",
            "readf32", "readf64", "readstring", "readbits",
        };

        int slot = 0;
        const auto watch = [&](const char* name, bool write) {
            lua_getfield(state, -1, name);
            Closure* closure = lua_iscfunction(state, -1)
                ? const_cast<Closure*>(static_cast<const Closure*>(lua_topointer(state, -1)))
                : nullptr;
            const bool alreadyWatched = closure
                && std::find(bufferWatchEntries.begin(), bufferWatchEntries.end(), closure->c.f)
                    != bufferWatchEntries.end();
            if (closure && closure->isC && !alreadyWatched && slot < kBufferWatchSlots)
            {
                bufferWatchSlots[slot] = BufferWatchSlot{closure->c.f, write, name};
                closure->c.f = bufferWatchEntries[slot];
                ++slot;
            }
            lua_pop(state, 1);
        };

        for (const char* name : writers)
            watch(name, true);
        for (const char* name : readers)
            watch(name, false);

        lua_pop(state, 1);
    }

    const char* internName(std::string_view text)
    {
        debugNames.emplace_back(text);
        return debugNames.back().c_str();
    }

    // The debug-introspection wrappers that conceal hooks, restricted to the
    // members a real Roblox client actually has.
    //
    // Only `info` and `traceback` qualify. The rest of the introspection surface
    // -- getproto, getconstants, getlocals and friends -- does not exist on
    // Roblox, so keeping it in the guest to conceal hooks would itself be the
    // giveaway: the guest could count `debug` or test `debug.getproto` and know
    // a debugger was attached. There is nothing to conceal from a function the
    // guest cannot reach, and these stay in the debugger environment, where the
    // operator still sees the truth.
    static bool keepInGuest(const std::string& parentPath, const std::string& leaf)
    {
        if (parentPath != "debug")
            return false;
        static const std::unordered_set<std::string> concealing = {
            "info", "traceback",
        };
        return concealing.count(leaf) != 0;
    }

    void setFunction(std::string_view path, lua_CFunction function, bool replace = false)
    {
        const std::vector<std::string_view> parts = splitPath(path);
        if (parts.size() == 1)
        {
            lua_getglobal(globalState, std::string(parts[0]).c_str());
            const bool missing = lua_isnil(globalState, -1);
            lua_pop(globalState, 1);
            if (!replace && !missing)
                return;
            // The debug name is what luaL_check* prints and what debug.info(f, "n")
            // returns, so it must be the function's real name. One shared
            // placeholder leaked "executor.compat" into both.
            const std::string name(parts[0]);
            pushClosure(globalState, function, internName(name));
            lua_setglobal(globalState, name.c_str());
            return;
        }

        const int parent = ensureParentTable(globalState, parts);
        const std::string leaf(parts.back());
        lua_getfield(globalState, parent, leaf.c_str());
        const bool missing = lua_isnil(globalState, -1);
        lua_pop(globalState, 1);
        if (replace || missing)
        {
            std::string parentPath;
            for (std::size_t part = 0; part + 1 < parts.size(); ++part)
            {
                if (!parentPath.empty())
                    parentPath += (char)46;
                parentPath += std::string(parts[part]);
            }
            // A replaced member (debug.info) has to be put back, not removed:
            // it is a stock function the guest is supposed to keep.
            int originalRef = LUA_NOREF;
            if (!missing)
            {
                lua_getfield(globalState, parent, leaf.c_str());
                originalRef = lua_ref(globalState, -1);
                lua_pop(globalState, 1);
            }
            tableAdditions.push_back(TableAddition{parentPath, leaf, originalRef});
            pushClosure(globalState, function, internName(leaf));
            lua_setfield(globalState, parent, leaf.c_str());
        }
        lua_pop(globalState, 1);
    }

    void createRobloxEnvironment()
    {
        lua_State* state = globalState;
        lua_newtable(state);
        const int environment = lua_gettop(state);
        lua_getglobal(state, "require");
        lua_setfield(state, environment, "require");
        lua_pushvalue(state, environment);
        lua_setfield(state, environment, "_G");
        robloxEnvironmentRef = lua_ref(state, environment);
        lua_pop(state, 1);
    }

    // The trampoline is compiled once. Its body reads no upvalues -- the
    // dispatcher is fetched through the closure's environment -- so it can be
    // grafted onto a target with any number of upvalue slots, including none.
    void createHookMachinery()
    {
        lua_State* state = globalState;
        // Hook machinery is the debugger's: the tables, the dispatcher, the
        // trampoline. Allocated in its memory category so getgc and the
        // registry view never show them -- see kDebuggerMemoryCategory.
        DebuggerAllocationScope allocation(state);

        // The table lives in the registry under a fixed key rather than behind
        // an upvalue. When a C target is hooked its `c.f` is swapped but its
        // upvalues stay the target's own, so a trampoline that reached for
        // `lua_upvalueindex(1)` read a foreign value and dereferenced it.
        // *** WEAK KEYS. *** This table maps a hooked closure to its hook, and it
        // was the only thing referencing a CLONE of a hooked function, so every
        // such clone was immortal -- a guest that re-clones a hooked library set
        // grew the registry without bound (measured: 10 MB over 50k clones, against
        // 0.3 MB for the same churn on an unhooked function). A closure nothing
        // else holds can never be called again, so its entry is dead weight; weak
        // keys let the pair go together. An entry whose closure the guest still
        // holds is unaffected, which is every hook that matters.
        lua_newtable(state);
        lua_newtable(state);
        lua_pushstring(state, "k");
        lua_setfield(state, -2, "__mode");
        lua_setmetatable(state, -2);
        lua_setfield(state, LUA_REGISTRYINDEX, kHookTableKey);

        // *** NOT A GLOBAL. *** The dispatcher used to be installed as a global
        // named __hook_dispatch, so it sat in getfenv()/getgenv() in EVERY run --
        // a name no client or executor has. It lives in a private table instead,
        // and a hooked Lua closure is pointed at that table: the trampoline's
        // GETGLOBAL resolves there and nowhere else. getfenv/setfenv answer for
        // the original's environment, so the swap is not observable.
        lua_newtable(state);
        pushClosure(state, &lHookDispatch, "__hook_dispatch");
        lua_setfield(state, -2, "__hook_dispatch");
        hookEnvRef = lua_ref(state, -1);
        lua_pop(state, 1);

        static const char kTrampoline[] =
            "return function(...) return __hook_dispatch(...) end";
        const std::string bytecode = compile(std::string_view(kTrampoline));
        if (!bytecode.empty()
            && luau_load(state, "@hooktrampoline", bytecode.data(), bytecode.size(), 0) == LUA_OK)
        {
            if (lua_pcall(state, 0, 1, 0) == LUA_OK && lua_isfunction(state, -1))
            {
                const Closure* cl = static_cast<const Closure*>(lua_topointer(state, -1));
                if (cl && !cl->isC)
                    trampolineProto = cl->l.p;
                trampolineRef = lua_ref(state, -1);
                trampolinePrivateRef = debuggerRef(state, -1);
            }
            lua_pop(state, 1);
        }

        lua_newtable(state);
        lua_setfield(state, LUA_REGISTRYINDEX, kHookFuncSetKey);

        lua_newtable(state);
        lua_newtable(state);
        lua_pushstring(state, "k");
        lua_setfield(state, -2, "__mode");
        lua_setmetatable(state, -2);
        lua_setfield(state, LUA_REGISTRYINDEX, kHookEnvKey);

        // original -> hooked target, for concealed hooks. A hooked Lua
        // function's body runs in the CLONE that holds it, so a frame walk
        // found the clone where a client would find the function itself:
        // debug.info(1, "f") == target was false inside it. Weak both ways.
        lua_newtable(state);
        lua_newtable(state);
        lua_pushstring(state, "kv");
        lua_setfield(state, -2, "__mode");
        lua_setmetatable(state, -2);
        lua_setfield(state, LUA_REGISTRYINDEX, kOriginalTargetsKey);

        // Capture the real debug.info / debug.traceback so the stealth versions
        // can delegate at a remapped level, then replace them. Both stay C
        // closures, so iscclosure(debug.info) is still true.
        lua_getglobal(state, "debug");
        if (lua_istable(state, -1))
        {
            lua_getfield(state, -1, "info");
            realDebugInfoFn = lua_tocfunction(state, -1);
            realDebugInfoRef = lua_ref(state, -1);
            lua_pop(state, 1);
            lua_getfield(state, -1, "traceback");
            realTracebackRef = lua_ref(state, -1);
            lua_pop(state, 1);
        }
        lua_pop(state, 1);

        // Each of these stands for the guest's own function and calls it in
        // its own frame: the frame is the guest's in Luau's call limits
        // (src/luau_patch/CustomLuauHost.h), though the closure is the
        // debugger's.
        for (const lua_CFunction f : {&lStealthDebugInfo, &lStealthTraceback, &lStealthGetfenv, &lStealthSetfenv,
                 &lStealthError, &lStealthAssert})
            custom_luau_markguestfacing(f);
        // ...and the C hook trampoline is the host's, in whatever closure.
        custom_luau_markhostfunction(&lCHookTrampoline);
        gCHookTrampolineFunction = &lCHookTrampoline;
        gHookTableKeyName = kHookTableKey;
        setFunction("debug.info", &lStealthDebugInfo, true);
        setFunction("debug.getinfo", &lStealthDebugInfo, true);
        setFunction("debug.traceback", &lStealthTraceback, true);

        lua_getglobal(state, "getfenv");
        if (lua_iscfunction(state, -1))
        {
            realGetfenvFn = lua_tocfunction(state, -1);
            realGetfenvRef = lua_ref(state, -1);
        }
        lua_pop(state, 1);
        lua_getglobal(state, "setfenv");
        if (lua_iscfunction(state, -1))
        {
            realSetfenvFn = lua_tocfunction(state, -1);
            realSetfenvRef = lua_ref(state, -1);
        }
        lua_pop(state, 1);
        if (realGetfenvRef != LUA_NOREF)
            setFunction("getfenv", &lStealthGetfenv, true);
        if (realSetfenvRef != LUA_NOREF)
            setFunction("setfenv", &lStealthSetfenv, true);

        // error and assert prefix the position of the frame a level names. A
        // concealed hook forwarding to them put the hook body there -- the
        // DEBUGGER's chunk name and line, in a message the guest reads (see
        // lStealthError).
        lua_getglobal(state, "error");
        if (lua_iscfunction(state, -1))
            realErrorFn = lua_tocfunction(state, -1);
        lua_pop(state, 1);
        lua_getglobal(state, "assert");
        if (lua_iscfunction(state, -1))
            realAssertFn = lua_tocfunction(state, -1);
        lua_pop(state, 1);
        if (realErrorFn)
            setFunction("error", &lStealthError, true);
        if (realAssertFn)
            setFunction("assert", &lStealthAssert, true);
    }

    // True when the function at `index` is hook machinery: the shared
    // trampoline proto a hooked Lua target now runs, the C dispatcher, or a
    // registered hook closure. These frames are what a stack walk must hide.
    static bool isMachineryFunction(lua_State* state, Impl* self, int index)
    {
        // The debugger sees the true stack, hook and gadget frames included; only
        // the guest's own introspection has them hidden.
        if (atDebuggerLevel())
            return false;
        if (!lua_isfunction(state, index))
            return false;
        const Closure* cl = static_cast<const Closure*>(lua_topointer(state, index));
        if (!cl)
            return false;
        if (cl->isC)
        {
            // secure_call is the stealth gadget, so it is machinery like the hook
            // dispatcher: its own [C] frame never shows in the guest's stack.
            if (cl->c.f == &lHookDispatch || cl->c.f == &lCHookTrampoline || cl->c.f == &lSecureCall)
                return true;
        }
        else if (self->trampolineProto && cl->l.p == self->trampolineProto)
        {
            return true;
        }
        const int abs = lua_absindex(state, index);
        lua_getfield(state, LUA_REGISTRYINDEX, kHookFuncSetKey);
        lua_pushvalue(state, abs);
        lua_rawget(state, -2);
        const bool isHook = lua_toboolean(state, -1) != 0;
        lua_pop(state, 2);
        return isHook;
    }

    // Physical stack level (relative to the stealth function's caller) for
    // the Nth visible frame, skipping machinery. -1 past the stack bottom.
    static int visibleToPhysical(lua_State* state, Impl* self, int visible)
    {
        if (visible <= 0)
            return visible;
        int seen = 0;
        lua_Debug ar;
        for (int phys = 1;; ++phys)
        {
            if (!lua_getinfo(state, phys, "f", &ar))
                return -1;
            const bool machinery = isMachineryFunction(state, self, -1);
            lua_pop(state, 1);
            if (!machinery && !self->isHiddenFrameLevel(state, phys) && ++seen == visible)
                return phys;
        }
    }

    // Debugger code -- a hook body, a callback -- is the operator, and gets
    // stock answers about its own frames. Only guest code gets the view with
    // the machinery removed.
    static bool callerIsDebugger(lua_State* state, Impl* self)
    {
        lua_Debug ar;
        if (!lua_getinfo(state, 1, "f", &ar))
            return false;
        const bool owned = debuggerOwnsValue(state, -1, self ? self->trampolineProto : nullptr);
        lua_pop(state, 1);
        return owned;
    }

    // Whether the function that called the running C function is debugger
    // CODE: a Lua function whose prototype the debugger compiled (a hook body,
    // a callback), or a C closure the debugger made. Not callerIsDebugger's
    // question: the reference hookfunction hands back is a closure the debugger
    // allocated, but the code it runs is the guest's, and the guest asking
    // debug.info from inside it must keep the guest's view of the stack.
    static bool callerRunsDebuggerCode(lua_State* state, Impl* self)
    {
        lua_Debug ar;
        if (!lua_getinfo(state, 1, "f", &ar))
            return false;
        bool debuggerCode = false;
        if (const Closure* cl = static_cast<const Closure*>(lua_topointer(state, -1)))
        {
            if (cl->isC)
                debuggerCode = cl->memcat == kDebuggerMemoryCategory;
            else
                debuggerCode = cl->l.p && cl->l.p != self->trampolineProto && cl->l.p->memcat == kDebuggerMemoryCategory;
        }
        lua_pop(state, 1);
        return debuggerCode;
    }

    // *** A HOOK PASSING THE CALL ON IS THE GUEST'S CALL. *** A concealed hook
    // whose body calls the original it was handed -- `return orig(...)` -- is
    // forwarding the guest's own call, so the original answers as if the guest
    // had made it: level 1 is the guest function that called the hooked one,
    // not the hook body. A hook body is debugger code, so it got the operator's
    // stack instead: a concealed hook on getfenv handed every guest getfenv()
    // the DEBUGGER's environment, and one on debug.info named the hook body as
    // the guest's own frame. True when the running C function is the original
    // of a concealed hook and the function that called it is a hook closure.
    static bool forwardedByHook(lua_State* state)
    {
        if (atDebuggerLevel())
            return false;
        lua_Debug ar;
        if (!lua_getinfo(state, 0, "f", &ar))
            return false;
        bool original = false;
        lua_getfield(state, LUA_REGISTRYINDEX, kOriginalTargetsKey);
        if (lua_istable(state, -1))
        {
            lua_pushvalue(state, -2);
            lua_rawget(state, -2);
            original = lua_isfunction(state, -1);
            lua_pop(state, 1);
        }
        lua_pop(state, 2);
        if (!original || !lua_getinfo(state, 1, "f", &ar))
            return false;
        bool fromHook = false;
        lua_getfield(state, LUA_REGISTRYINDEX, kHookFuncSetKey);
        if (lua_istable(state, -1))
        {
            lua_pushvalue(state, -2);
            lua_rawget(state, -2);
            fromHook = lua_toboolean(state, -1) != 0;
            lua_pop(state, 1);
        }
        lua_pop(state, 2);
        return fromHook;
    }

    // Replace the function at `index` with the hooked target it is the hidden
    // original of, if any. A hooked function's body runs in its CLONE, so a
    // frame walk otherwise hands the guest an object it has never seen.
    static void showHookTarget(lua_State* state, int index)
    {
        if (atDebuggerLevel() || !lua_isfunction(state, index))
            return;
        index = lua_absindex(state, index);
        lua_getfield(state, LUA_REGISTRYINDEX, kOriginalTargetsKey);
        if (lua_istable(state, -1))
        {
            lua_pushvalue(state, index);
            lua_rawget(state, -2);
            if (lua_isfunction(state, -1))
                lua_replace(state, index);
            else
                lua_pop(state, 1);
        }
        lua_pop(state, 1);
    }

    // A numeric level the guest gave, as the physical level it means once hook
    // and secure_call frames are skipped. Past the last visible frame there is
    // no answer to give, so the stock function is handed a level it rejects
    // exactly as it rejects any level past the stack.
    static int guestLevelToPhysical(lua_State* state, Impl* self, int visible)
    {
        if (visible < 1)
            return visible;
        const int phys = visibleToPhysical(state, self, visible);
        return phys < 0 ? (1 << 30) : phys;
    }

    // The plumbing between a hooked function's caller and its hook: the C
    // dispatcher, the C trampoline a hooked C function now runs, and the
    // trampoline prototype a hooked Lua function now runs.
    static bool isHookPlumbing(lua_State* state, Impl* self, int index)
    {
        if (!lua_isfunction(state, index))
            return false;
        const Closure* cl = static_cast<const Closure*>(lua_topointer(state, index));
        if (!cl)
            return false;
        if (cl->isC)
            return cl->c.f == &lHookDispatch || cl->c.f == &lCHookTrampoline;
        return self->trampolineProto && cl->l.p == self->trampolineProto;
    }

    // *** A HOOK BODY COUNTS LEVELS AS AN EXECUTOR'S HOOK DOES. *** Debugger
    // code asking debug.info(level) about its own stack is the operator: its
    // own frame is level 1 and the function that called the hooked one is
    // level 2 -- the pattern `debug.info(2, "f")` inside a hook relies on.
    // Only the hook plumbing in between is skipped. It used to get the
    // guest's view, with its own frame hidden too, so level 2 was the
    // caller's CALLER and the routine it meant to reach was never hooked.
    static int operatorLevelToPhysical(lua_State* state, Impl* self, int visible)
    {
        if (visible < 1)
            return visible;
        int seen = 0;
        lua_Debug ar;
        for (int phys = 1;; ++phys)
        {
            if (!lua_getinfo(state, phys, "f", &ar))
                return 1 << 30;
            const bool plumbing = isHookPlumbing(state, self, -1);
            lua_pop(state, 1);
            if (!plumbing && ++seen == visible)
                return phys;
        }
    }

    // getfenv/setfenv as a client answers them with the debugger attached.
    //
    // *** A HOOKED LUA FUNCTION ANSWERS FOR ITS ORIGINAL'S ENVIRONMENT. *** A hooked
    // closure runs a trampoline in a private dispatch environment; getfenv on it
    // returned that table, and setfenv changed the trampoline's lookup instead of
    // the body's globals. A numeric level counts only frames the guest can see,
    // as debug.info does: getfenv(2) from a function a hook body called would
    // otherwise return the HOOK BODY's environment -- the debugger's own.
    //
    // *** NO NESTED CALL. *** The stock C function is invoked directly, in this
    // frame, after the arguments are rewritten in place. Calling it through
    // lua_pcall cost one extra CallInfo, and a Luraph build recurses to the
    // engine's depth limit and calls getfenv() at the bottom: stock fits, the
    // wrapper raised "stack overflow", and the build took another branch. In
    // this frame the stock function is, as far as the VM can tell, the callee:
    // same depth, same level numbering, same error text and position.
    static int lStealthGetfenv(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self || !self->realGetfenvFn)
            return 0;
        const bool stealth = forwardedByHook(state) || (!atDebuggerLevel() && !callerIsDebugger(state, self));
        if (stealth && lua_isfunction(state, 1))
        {
            const int argc = lua_gettop(state);
            HookRecord* record = self->hookRecordFor(state, 1);
            if (record && record->originalRef != LUA_NOREF)
            {
                pushHookOriginal(state, *record);
                if (lua_isfunction(state, -1))
                    lua_replace(state, 1);
                lua_settop(state, argc);
            }
        }
        else if (stealth && (lua_isnoneornil(state, 1) || lua_isnumber(state, 1)))
        {
            const int visible = lua_isnoneornil(state, 1) ? 1 : static_cast<int>(lua_tointeger(state, 1));
            const int phys = guestLevelToPhysical(state, self, visible);
            if (phys != visible)
            {
                if (lua_gettop(state) < 1)
                    lua_settop(state, 1);
                lua_pushinteger(state, phys);
                lua_replace(state, 1);
            }
        }
        const int results = self->realGetfenvFn(state);
        if (stealth && results == 1)
            showOriginalEnvironment(state, -1);
        return results;
    }

    static int lStealthSetfenv(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self || !self->realSetfenvFn)
            return 0;
        const bool stealth = forwardedByHook(state) || (!atDebuggerLevel() && !callerIsDebugger(state, self));
        if (stealth && lua_isfunction(state, 1))
        {
            HookRecord* record = self->hookRecordFor(state, 1);
            if (record && record->originalRef != LUA_NOREF)
            {
                const int argc = lua_gettop(state);
                pushHookOriginal(state, *record);
                if (lua_isfunction(state, -1))
                {
                    // Applied to the hidden original; the TARGET is what the
                    // caller passed and what setfenv hands back.
                    lua_pushvalue(state, 1);       // the target, above the args
                    lua_insert(state, argc + 1);
                    lua_replace(state, 1);         // the original takes its slot
                    const int results = self->realSetfenvFn(state);
                    if (results == 1)
                    {
                        lua_pushvalue(state, argc + 1);
                        lua_replace(state, -2);
                    }
                    return results;
                }
                lua_settop(state, argc);
            }
        }
        else if (stealth && lua_isnumber(state, 1))
        {
            const int visible = static_cast<int>(lua_tointeger(state, 1));
            const int phys = guestLevelToPhysical(state, self, visible);
            if (phys != visible)
            {
                lua_pushinteger(state, phys);
                lua_replace(state, 1);
            }
        }
        return self->realSetfenvFn(state);
    }

    // error/assert exactly as stock, unless a concealed hook is forwarding the
    // guest's call (forwardedByHook). Then the position they prefix names the
    // guest's frame, as it does unhooked: through a hook it named the hook
    // body, so the guest read "setup.luau:4: boom" -- the debugger's chunk and
    // line -- and a build that parses the line out of its own errors took the
    // tamper path. In this frame, like lStealthGetfenv.
    static int lStealthError(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self || !self->realErrorFn)
            return 0;
        if ((lua_isnoneornil(state, 2) || lua_isnumber(state, 2)) && forwardedByHook(state))
        {
            const int visible = lua_isnoneornil(state, 2) ? 1 : static_cast<int>(lua_tointeger(state, 2));
            if (visible > 0)
            {
                if (lua_gettop(state) < 2)
                    lua_settop(state, 2);
                lua_pushinteger(state, guestLevelToPhysical(state, self, visible));
                lua_replace(state, 2);
            }
        }
        return self->realErrorFn(state);
    }

    // Stock assert raises with luaL_error, whose position is always the
    // caller's (level 1), so a forwarded failure is raised here with the
    // guest's position and stock's message. Anything else -- a pass, a
    // message stock would reject -- is stock's.
    static int lStealthAssert(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self || !self->realAssertFn)
            return 0;
        if (lua_gettop(state) >= 1 && !lua_toboolean(state, 1)
            && (lua_isnoneornil(state, 2) || lua_isstring(state, 2)) && forwardedByHook(state))
        {
            const char* message = luaL_optstring(state, 2, "assertion failed!");
            luaL_where(state, guestLevelToPhysical(state, self, 1));
            lua_pushstring(state, message);
            lua_concat(state, 2);
            lua_error(state);
        }
        return self->realAssertFn(state);
    }

    // debug.info / debug.getinfo with hook frames removed. A numeric level is
    // remapped to skip machinery; the function form passes straight through.
    // When CUSTOM_LUAU_LOG_DEBUGINFO names a file, every debug.info call is
    // appended to it as `args -> results`. C-side, so it is invisible to the
    // guest (a Lua wrapper here would itself be detected).
    static void logDebugInfo(lua_State* state, int firstResult)
    {
        static const char* path = std::getenv("CUSTOM_LUAU_LOG_DEBUGINFO");
        if (!path)
            return;
        std::string line;
        const int argc = firstResult - 1;  // realFn sits at firstResult
        line += "call(";
        for (int i = 1; i < firstResult; ++i)
        {
            if (i > 1)
                line += ", ";
            const int tp = lua_type(state, i);
            if (tp == LUA_TNUMBER)
                line += std::to_string(lua_tointeger(state, i));
            else if (tp == LUA_TSTRING)
                line += std::string("\"") + lua_tostring(state, i) + "\"";
            else if (tp == LUA_TFUNCTION)
                line += lua_iscfunction(state, i) ? "cfunc" : "lfunc";
            else
                line += luaL_typename(state, i);
        }
        line += ") -> ";
        const int top = lua_gettop(state);
        for (int i = firstResult + 1; i <= top; ++i)
        {
            if (i > firstResult + 1)
                line += ", ";
            const int tp = lua_type(state, i);
            if (tp == LUA_TNUMBER || tp == LUA_TSTRING)
                line += lua_tostring(state, i) ? lua_tostring(state, i) : "?";
            else if (tp == LUA_TBOOLEAN)
                line += lua_toboolean(state, i) ? "true" : "false";
            else if (tp == LUA_TFUNCTION)
                line += lua_iscfunction(state, i) ? "cfunc" : "lfunc";
            else
                line += luaL_typename(state, i);
        }
        line += "\n";
        std::FILE* f = std::fopen(path, "ab");
        if (f)
        {
            std::fwrite(line.data(), 1, line.size(), f);
            std::fclose(f);
        }
    }

    // Diagnostic override: CUSTOM_LUAU_DINFO=n<i>/s<i>/blank changes the
    // debug.info result to test whether the guest depends on it. Fields after
    // realFn are the return values. "all" replaces every string result with
    // "X" and every number with 999.
    static void maybeCorruptDebugInfo(lua_State* state, int firstResult)
    {
        static const char* mode = std::getenv("CUSTOM_LUAU_DINFO");
        if (!mode)
            return;
        const int top = lua_gettop(state);
        for (int i = firstResult + 1; i <= top; ++i)
        {
            const int tp = lua_type(state, i);
            if (std::strcmp(mode, "all") == 0)
            {
                if (tp == LUA_TSTRING) { lua_pushstring(state, "X"); lua_replace(state, i); }
                else if (tp == LUA_TNUMBER) { lua_pushnumber(state, 999); lua_replace(state, i); }
                else if (tp == LUA_TBOOLEAN) { lua_pushboolean(state, !lua_toboolean(state, i)); lua_replace(state, i); }
            }
        }
    }

    // *** NO NESTED CALL *** -- the same reason as lStealthGetfenv. The stock
    // debug.info used to be invoked through lua_pcall, one CallInfo deeper than
    // a client's, so at the engine's depth limit it overflowed where stock does
    // not; under --roblox this wrapper exists only with --debugger attached,
    // which made that a debugger tell as well as an environment one.
    static int lStealthDebugInfo(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self || !self->realDebugInfoFn)
            return 0;
        const int argc = lua_gettop(state);

        if (lua_isnumber(state, 1))
        {
            const int visible = static_cast<int>(lua_tointeger(state, 1));
            const int phys = !atDebuggerLevel() && callerRunsDebuggerCode(state, self) && !forwardedByHook(state)
                ? operatorLevelToPhysical(state, self, visible)
                : guestLevelToPhysical(state, self, visible);
            if (phys != visible)
            {
                lua_pushinteger(state, phys);
                lua_replace(state, 1);
            }
            const int results = self->realDebugInfoFn(state);
            const int top = lua_gettop(state);
            for (int result = top - results + 1; result <= top; ++result)
                showHookTarget(state, result);
            logDebugInfo(state, top - results);
            maybeCorruptDebugInfo(state, top - results);
            return results;
        }

        // Function form: a concealed hook answers for the function it replaced.
        // Without this the guest reads the trampoline's own source and line back
        // out of debug.info -- the whole hook, visible in one call, through the
        // one introspection function a real Roblox client actually has.
        if (lua_isfunction(state, 1))
        {
            const int resolved = self->resolveConcealed(state, 1);
            if (resolved != 1)
            {
                lua_pushvalue(state, resolved);
                lua_replace(state, 1);
            }
            lua_settop(state, argc);
        }
        const int results = self->realDebugInfoFn(state);
        logDebugInfo(state, lua_gettop(state) - results);
        maybeCorruptDebugInfo(state, lua_gettop(state) - results);
        return results;
    }

    // debug.traceback rebuilt frame by frame, skipping machinery, so the
    // text a guest scans for anomalies matches an unhooked stack.
    static int lStealthTraceback(lua_State* state)
    {
        Impl* self = owner(state);
        const char* message = luaL_optstring(state, 1, nullptr);
        const int level = luaL_optinteger(state, 2, 1);
        luaL_argcheck(state, level >= 0, 2, "level can't be negative");

        // Byte-identical to luaL_traceback except that frames belonging to hook
        // machinery are dropped. The format is copied rather than approximated:
        // a header, an indent, or a C frame the original skips are all
        // differences a script can compare against stock Luau.
        std::string out;
        if (message)
        {
            out += message;
            out += '\n';
        }

        // A concealed hook forwarding the guest's call: the level is the
        // guest's, counted from the function that called the hooked one.
        const int start = forwardedByHook(state) ? guestLevelToPhysical(state, self, level) : level;
        lua_Debug ar;
        for (int phys = start; lua_getinfo(state, phys, "fnsl", &ar); ++phys)
        {
            const bool machinery = isMachineryFunction(state, self, -1);
            lua_pop(state, 1);
            if (machinery || self->isHiddenFrameLevel(state, phys))
                continue;
            if (ar.what && std::strcmp(ar.what, "C") == 0)
                continue;

            if (ar.source)
                out += ar.short_src;
            if (ar.currentline > 0)
            {
                out += ':';
                out += std::to_string(ar.currentline);
            }
            if (ar.name)
            {
                out += " function ";
                out += ar.name;
            }
            out += '\n';
        }
        lua_pushlstring(state, out.data(), out.size());
        return 1;
    }
    // Names the globals table held before the executor touched it. Everything
    // added after this point is the executor's half of the environment.
    std::unordered_set<std::string> globalNames() const
    {
        std::unordered_set<std::string> names;
        lua_State* state = globalState;
        lua_pushnil(state);
        while (lua_next(state, LUA_GLOBALSINDEX) != 0)
        {
            if (lua_type(state, -2) == LUA_TSTRING)
                names.emplace(lua_tostring(state, -2));
            lua_pop(state, 1);
        }
        return names;
    }

    // Anything registered as a global after the split -- game and workspace are
    // set once the executor half is already built -- belongs to the Roblox side,
    // so it is routed there instead of landing raw in the emptied globals table
    // where neither getgenv() nor getrenv() would list it.
    static int lGlobalNewIndex(lua_State* state)
    {
        lua_pushvalue(state, 2);
        lua_pushvalue(state, 3);
        lua_rawset(state, lua_upvalueindex(1)); // renv
        return 0;
    }

    // Move the globals into the two environment tables and leave the globals
    // table itself empty behind an __index that consults them. Scripts keep
    // reading globals exactly as before -- a per-thread environment already
    // reaches the globals through __index, so one more hop changes nothing --
    // but now every name has an owner a script can enumerate and edit.
    void splitEnvironment(const std::unordered_set<std::string>& baseNames)
    {
        lua_State* state = globalState;

        std::vector<std::string> keys;
        lua_pushnil(state);
        while (lua_next(state, LUA_GLOBALSINDEX) != 0)
        {
            if (lua_type(state, -2) == LUA_TSTRING)
                keys.emplace_back(lua_tostring(state, -2));
            lua_pop(state, 1);
        }

        lua_newtable(state);
        const int genv = lua_gettop(state);
        lua_newtable(state);
        const int renv = lua_gettop(state);

        for (const std::string& key : keys)
        {
            lua_getglobal(state, key.c_str());
            lua_setfield(state, baseNames.count(key) ? renv : genv, key.c_str());
            lua_pushnil(state);
            lua_setglobal(state, key.c_str());
        }

        // A chain of plain tables rather than an __index function: the debugger's
        // environment snapshot and the --envdump collector both walk __index by
        // following it when it is a table, and a C function would make the whole
        // environment invisible to them.
        lua_newtable(state);
        lua_pushvalue(state, renv);
        lua_setfield(state, -2, "__index");
        lua_setmetatable(state, genv);

        lua_newtable(state);
        // With the executor hidden from the guest, globals resolve straight to
        // the Roblox half; the executor names stay reachable only through the
        // debugger environment.
        lua_pushvalue(state, exposeToGuest ? genv : renv);
        lua_setfield(state, -2, "__index");
        lua_pushvalue(state, renv);
        lua_pushcclosure(state, &lGlobalNewIndex, "environment.newindex", 1);
        lua_setfield(state, -2, "__newindex");
        lua_setmetatable(state, LUA_GLOBALSINDEX);

        // The executor's _G lives in its own half. A script reads it as a plain
        // global; the Roblox one is reached through getrenv()._G.
        lua_newtable(state);
        execGlobalsRef = lua_ref(state, -1);
        lua_setfield(state, genv, "_G");

        // Roblox ships its environment tables read-only. luaL_sandbox normally
        // does that by walking the globals table, but the split leaves that
        // table empty, so both halves are frozen here instead. _G and shared
        // stay writable -- they exist to be written to -- and setreadonly can
        // lift any of these, including xdebug.
        const auto freezeTables = [&](int table) {
            lua_pushnil(state);
            while (lua_next(state, table) != 0)
            {
                if (lua_istable(state, -1))
                {
                    const char* key = lua_type(state, -2) == LUA_TSTRING
                        ? lua_tostring(state, -2)
                        : nullptr;
                    const bool writable = key &&
                        (std::strcmp(key, "_G") == 0 || std::strcmp(key, "shared") == 0);
                    if (!writable)
                        lua_setreadonly(state, -1, true);
                }
                lua_pop(state, 1);
            }
        };
        if (sandbox)
        {
            freezeTables(genv);
            freezeTables(renv);
        }

        lua_pushvalue(state, genv);
        lua_setfield(state, LUA_REGISTRYINDEX, kGenvKey);

        // Take the executor members back out of the tables the guest shares, and
        // park them where the debugger environment can pick them up.
        if (!exposeToGuest)
        {
            lua_newtable(state);
            const int members = lua_gettop(state);
            for (const auto& [parentPath, leaf, originalRef] : tableAdditions)
            {
                // The concealing debug library stays in the guest even under
                // --roblox: its whole purpose is to hide the tooling's hooks from
                // the program being deobfuscated, so removing it from the guest
                // would defeat it. These wrappers behave exactly like stock Luau
                // for a debugger callback (isMachineryFunction / resolveConcealed
                // both no-op at debugger level), so the operator still sees truth.
                if (keepInGuest(parentPath, leaf))
                    continue;
                lua_getfield(state, renv, parentPath.c_str());
                if (!lua_istable(state, -1))
                {
                    lua_pop(state, 1);
                    continue;
                }
                const int parent = lua_gettop(state);
                lua_getfield(state, parent, leaf.c_str());
                if (lua_isnil(state, -1))
                {
                    lua_pop(state, 2);
                    continue;
                }
                // bucket for this table, created on first use
                lua_getfield(state, members, parentPath.c_str());
                if (!lua_istable(state, -1))
                {
                    lua_pop(state, 1);
                    lua_newtable(state);
                    lua_pushvalue(state, -1);
                    lua_setfield(state, members, parentPath.c_str());
                }
                lua_pushvalue(state, -2);
                lua_setfield(state, -2, leaf.c_str());
                lua_pop(state, 2); // bucket, value

                const bool wasReadonly = lua_getreadonly(state, parent) != 0;
                if (wasReadonly)
                    lua_setreadonly(state, parent, false);
                if (originalRef != LUA_NOREF)
                    lua_getref(state, originalRef);
                else
                    lua_pushnil(state);
                lua_setfield(state, parent, leaf.c_str());
                if (wasReadonly)
                    lua_setreadonly(state, parent, true);
                lua_pop(state, 1); // parent
            }
            lua_setfield(state, LUA_REGISTRYINDEX, kTableMembersKey);
        }

        renvRef = lua_ref(state, renv);
        genvRef = lua_ref(state, genv);
        lua_settop(state, 0);
    }

    // *** HANDING OUT AN ENVIRONMENT TABLE RETIRES THE IMPORT CACHE. ***
    // Luau resolves a global like `print` ONCE, at load time, into a constant
    // slot (lvmload.cpp: `if (L->gt->safeenv)`), and LOP_GETIMPORT then serves
    // that constant forever (lvmexecute.cpp: `if (!ttisnil(kv) && cl->env->safeenv)`).
    // NOTHING in Luau clears safeenv on an ordinary table write, so a script
    // that patched a global through these tables changed the environment and
    // every already-compiled call site kept calling the original:
    //
    //     getrenv().print = f
    //     print("x")        --> the ORIGINAL print, silently
    //     getfenv().print   --> f          (the write DID land)
    //
    // A write that succeeds, reads back correctly, and does not take effect is
    // the worst failure this host can have -- there is nothing for a script to
    // detect and nothing for it to report.
    //
    // luaB_getfenv and luaB_setfenv have exactly this problem and solve it the
    // same way: hand back the table, then `lua_setsafeenv(L, -1, false)`. These
    // two are the same kind of primitive, so they take the same precaution.
    // Clearing it is retroactive -- the runtime check fails and GETIMPORT falls
    // back to the full metatable walk -- so call sites compiled BEFORE the call
    // observe the patch too.
    //
    // The flag that matters is the one on the table imports resolved against
    // (L->gt), not on the half being returned, so the globals table is cleared
    // as well as the returned table.
    static void retireImportCache(lua_State* state)
    {
        lua_setsafeenv(state, LUA_GLOBALSINDEX, false);
        lua_setsafeenv(state, -1, false);
    }

    static int lGetGenvTable(lua_State* state)
    {
        lua_getref(state, owner(state)->genvRef);
        retireImportCache(state);
        return 1;
    }

    void pushExecutorGlobals(lua_State* state)
    {
        if (execGlobalsRef == LUA_NOREF)
            lua_pushnil(state);
        else
            lua_getref(state, execGlobalsRef);
    }

    void publishToRenv(const char* name, int reference)
    {
        if (renvRef == LUA_NOREF || reference == LUA_NOREF)
            return;
        lua_State* state = globalState;
        lua_getref(state, renvRef);
        lua_getref(state, reference);
        lua_setfield(state, -2, name);
        lua_pop(state, 1);
    }

    void install()
    {
        // Published before any closure is pushed: owner() reads it from here
        // (host-side only; see owners()).
        owners()[globalState->global] = this;

        const std::unordered_set<std::string> baseNames = globalNames();
        createRobloxEnvironment();
        createHookMachinery();

        setFunction("cache.invalidate", &lCacheInvalidate);
        setFunction("cache.iscached", &lCacheIsCached);
        setFunction("cache.replace", &lNoop);
        setFunction("checkcaller", &lReturnTrue);
        setFunction("clonefunction", &lCloneFunction, true);
        setFunction("getcallingscript", &lGetCallingScript);
        setFunction("getscriptclosure", &lGetScriptClosure);
        setFunction("getscriptfunction", &lGetScriptClosure);
        setFunction("hookfunction", &lHookFunction);
        setFunction("replaceclosure", &lHookFunction);
        setFunction("restorefunction", &lRestoreFunction);
        setFunction("restoreclosure", &lRestoreFunction);
        setFunction("iscclosure", &lIsCClosure);
        setFunction("islclosure", &lIsLClosure);
        setFunction("isexecutorclosure", &lIsExecutorClosure);
        setFunction("checkclosure", &lIsExecutorClosure);
        setFunction("isourclosure", &lIsExecutorClosure);
        setFunction("newcclosure", &lNewCClosure);
        gForwardClosureFunction = reinterpret_cast<const void*>(&lForwardClosure);
        setFunction("getrenv", &lGetRenv, true);
        setFunction("getgenv", &lGetGenvTable, true);

        for (std::string_view name : {
            "rconsoleclear", "consoleclear", "rconsolecreate", "consolecreate",
            "rconsoledestroy", "consoledestroy", "rconsoleinput", "consoleinput",
            "rconsoleprint", "consoleprint", "rconsolesettitle", "rconsolename",
            "consolesettitle"
        })
            setFunction(name, name.find("input") != std::string_view::npos ? &lReturnEmptyString : &lNoop);

        for (std::string_view name : {
            "crypt.base64encode", "crypt.base64.encode", "crypt.base64_encode",
            "base64.encode", "base64_encode"
        }) setFunction(name, &lBase64Encode);
        for (std::string_view name : {
            "crypt.base64decode", "crypt.base64.decode", "crypt.base64_decode",
            "base64.decode", "base64_decode"
        }) setFunction(name, &lBase64Decode);
        setFunction("crypt.encrypt", &lEncrypt);
        setFunction("crypt.decrypt", &lDecrypt);
        setFunction("crypt.generatebytes", &lGenerateBytes);
        setFunction("crypt.generatekey", &lGenerateKey);
        setFunction("crypt.hash", &lHash);

        setFunction("debug.getconstant", &lDebugGetConstant);
        setFunction("debug.getconstants", &lDebugGetConstants);
        setFunction("debug.getinfo", &lDebugGetInfo, true);
        setFunction("debug.getproto", &lDebugGetProto);
        setFunction("debug.getprotos", &lDebugGetProtos);
        setFunction("debug.getstack", &lDebugGetStack);
        setFunction("debug.getupvalue", &lDebugGetUpvalue);
        setFunction("debug.getupvalues", &lDebugGetUpvalues);
        if (debugger)
        {
            debugger->install();
            // The executor half of xdebug is the debugger's too.
            DebuggerAllocationScope debuggerAllocation(globalState);

            // The executor-side half of the debugger surface. It lives on the
            // same `xdebug` table the debugger just created, because from a
            // script's point of view there is one debugger API, not two.
            //
            // Fetched from the REGISTRY, not from a global: the table is
            // deliberately absent from the guest's environment, so a
            // lua_getglobal here would find nothing and silently install this
            // half of the API onto a fresh nil.
            roblox::debuggerPushApiTable(globalState);
            if (lua_istable(globalState, -1))
            {
                const int table = lua_gettop(globalState);
                const auto set = [&](const char* name, lua_CFunction function) {
                    pushClosure(globalState, function, name);
                    lua_setfield(globalState, table, name);
                };
                set("hookfunc", &lHookFunctionConcealed);
                set("restorefunc", &lRestoreFunction);
                set("ishooked", &lIsHooked);
                set("isdbghooked", &lIsDebuggerHooked);
                set("lock", &lLock);
                set("unlock", &lUnlock);
                set("islocked", &lIsLocked);
                // secure_call belongs to the debugger API, not the guest: a hook
                // created in a debugger callback inherits this environment, so it
                // reaches xdebug.secure_call while running stealthed against the
                // guest. The guest never sees it.
                set("secure_call", &lSecureCall);
                // Object identity is a DEBUGGER capability, not a guest one. It
                // used to be three guest-visible entry points -- debug.addressof,
                // debug.getaddress and a bare global getaddress -- none of which
                // Roblox has, so each was a surface a script could fingerprint us
                // by. Now it is xdebug.getaddress and it exists only when a
                // debugger is attached.
                set("getaddress", &lAddressOf);
            }
            lua_pop(globalState, 1);

            installBufferWatchers();
            if (stepFromStart)
                debugger->enableSteppingNow();
        }

        setFunction("debug.getlocal", &lDebugGetLocal);
        setFunction("debug.setlocal", &lDebugSetLocal);
        setFunction("debug.getlocals", &lDebugGetLocals);
        setFunction("debug.gethook", &lDebugGetHook);
        setFunction("debug.sethook", &lDebugSetHook, true);
        setFunction("debug.getregistry", &lDebugGetRegistry);
        // Always present so a script gets a clear error instead of a nil call;
        // the routine itself refuses to run without --unsafe.
        setFunction("debug.setproto", &lDebugSetProto);
        setFunction("debug.setconstant", &lDebugSetConstant);
        setFunction("debug.setstack", &lDebugSetStack);
        setFunction("debug.setupvalue", &lDebugSetUpvalue);

        setFunction("readfile", &lReadFile);
        setFunction("listfiles", &lListFiles);
        setFunction("writefile", &lWriteFile);
        setFunction("makefolder", &lMakeFolder);
        setFunction("appendfile", &lAppendFile);
        setFunction("isfile", &lIsFile);
        setFunction("isfolder", &lIsFolder);
        setFunction("delfolder", &lDeleteFolder);
        setFunction("delfile", &lDeleteFile);
        setFunction("loadfile", &lLoadFile);
        setFunction("dofile", &lDoFile);

        setFunction("isrbxactive", &lReturnFalse);
        setFunction("isgameactive", &lReturnFalse);
        for (std::string_view name : {
            "mouse1click", "mouse1press", "mouse1release", "mouse2click",
            "mouse2press", "mouse2release", "mousemoveabs", "mousemoverel", "mousescroll"
        }) setFunction(name, &lNoop);

        setFunction("getcallbackvalue", &lGetCallbackValue);
        setFunction("getconnections", &lGetConnections);
        setFunction("getcustomasset", &lGetCustomAsset);
        setFunction("gethiddenproperty", &lGetHiddenProperty);
        setFunction("sethiddenproperty", &lSetHiddenProperty);
        setFunction("isscriptable", &lIsScriptable);
        setFunction("setscriptable", &lSetScriptable);
        setFunction("setrbxclipboard", &lSetClipboard);

        setFunction("getrawmetatable", &lGetRawMetatable);
        setFunction("hookmetamethod", &lHookMetamethod);
        setFunction("getnamecallmethod", &lGetNamecallMethod);
        setFunction("setnamecallmethod", &lSetNamecallMethod);
        setFunction("isreadonly", &lIsReadonly);
        setFunction("setrawmetatable", &lSetRawMetatable);
        setFunction("setreadonly", &lSetReadonly);

        setFunction("lz4compress", &lIdentityString);
        setFunction("lz4decompress", &lIdentityString);
        setFunction("messagebox", &lReturnZero);
        setFunction("queue_on_teleport", &lQueueOnTeleport);
        setFunction("queueonteleport", &lQueueOnTeleport);
        setFunction("request", &lRequest);
        setFunction("http.request", &lRequest);
        setFunction("http_request", &lRequest);
        setFunction("setclipboard", &lSetClipboard);
        setFunction("toclipboard", &lSetClipboard);
        setFunction("setfpscap", &lSetFpsCap);

        setFunction("getgc", &lGetGc);
        setFunction("getloadedmodules", &lGetLoadedModules);
        setFunction("getrunningscripts", &lGetScripts);
        setFunction("getscripts", &lGetScripts);
        setFunction("getsenv", &lGetScriptEnvironment);
        setFunction("getthreadidentity", &lGetThreadIdentity);
        setFunction("getidentity", &lGetThreadIdentity);
        setFunction("getthreadcontext", &lGetThreadIdentity);
        setFunction("setthreadidentity", &lSetThreadIdentity);
        setFunction("setidentity", &lSetThreadIdentity);
        setFunction("setthreadcontext", &lSetThreadIdentity);

        installDrawing();
        setFunction("isrenderobj", &lIsRenderObject);
        setFunction("getrenderproperty", &lGetRenderProperty);
        setFunction("setrenderproperty", &lSetRenderProperty);
        setFunction("cleardrawcache", &lNoop);
        installWebSocket();

        // Last: everything the executor adds has to be registered before the
        // environment can be partitioned into its two halves.
        splitEnvironment(baseNames);
    }

    void installDrawing()
    {
        lua_State* state = globalState;
        lua_newtable(state);
        pushClosure(state, &lDrawingNew, "Drawing.new");
        lua_setfield(state, -2, "new");
        lua_newtable(state);
        lua_pushinteger(state, 0); lua_setfield(state, -2, "UI");
        lua_pushinteger(state, 1); lua_setfield(state, -2, "System");
        lua_pushinteger(state, 2); lua_setfield(state, -2, "Plex");
        lua_pushinteger(state, 3); lua_setfield(state, -2, "Monospace");
        lua_setfield(state, -2, "Fonts");
        lua_setglobal(state, "Drawing");
    }

    void installWebSocket()
    {
        lua_State* state = globalState;
        lua_newtable(state);
        pushClosure(state, &lWebSocketConnect, "WebSocket.connect");
        lua_setfield(state, -2, "connect");
        lua_setglobal(state, "WebSocket");
    }

    static int lNoop(lua_State*) { return 0; }
    static int lReturnTrue(lua_State* state) { lua_pushboolean(state, 1); return 1; }
    static int lReturnFalse(lua_State* state) { lua_pushboolean(state, 0); return 1; }
    static int lReturnZero(lua_State* state) { lua_pushinteger(state, 0); return 1; }
    static int lReturnEmptyString(lua_State* state) { lua_pushliteral(state, ""); return 1; }

    static int lCacheInvalidate(lua_State* state)
    {
        owner(state)->invalidatedCacheEntries.insert(lua_topointer(state, 1));
        return 0;
    }

    static int lCacheIsCached(lua_State* state)
    {
        lua_pushboolean(state,
            !owner(state)->invalidatedCacheEntries.contains(lua_topointer(state, 1)));
        return 1;
    }

    // *** A CLONE OF A HOOKED FUNCTION MUST STILL DISPATCH TO THAT HOOK. ***
    //
    // clonefunction copies a closure's innards, and for a hooked function those
    // innards ARE the trampoline: `c.f` for a C target, the swapped proto for a
    // Lua one. But the hook is found by looking the RUNNING CLOSURE up in the
    // hook table, and the clone is a new object that was never a key there, so
    // calling it raised
    //     hook dispatch found no hook
    // for both kinds of target. Obfuscators clone their whole library set, and
    // routinely do it after something has been hooked, so this fired on real
    // samples -- where it surfaced as loadstring itself appearing to be broken,
    // pointing the blame at the host rather than at the clone.
    //
    // The clone gets its OWN ref to the same original, not a copy of the ref
    // index: restorefunction on either one would otherwise unref the other's
    // original and leave it dangling.
    static void inheritHookEntry(lua_State* state, int sourceIndex)
    {
        Impl* self = owner(state);
        const int source = lua_absindex(state, sourceIndex);
        // The clone is on top of the stack, and is left there.
        lua_getfield(state, LUA_REGISTRYINDEX, kHookTableKey);
        if (!lua_istable(state, -1))
        {
            lua_pop(state, 1);
            return;
        }
        lua_pushvalue(state, source);
        lua_gettable(state, -2);
        if (lua_isfunction(state, -1))
        {
            lua_pushvalue(state, -3);   // the clone
            lua_pushvalue(state, -2);   // the hook it inherits
            lua_settable(state, -4);    // hookTable[clone] = hook
        }
        lua_pop(state, 2);              // the hook (or nil) and the table

        if (!self)
            return;
        const auto found = self->liveRecord(state, source);
        if (found == self->hookRecords.end())
            return;
        // *** SHARE the owner's ref; do not mint one per clone. *** Minting
        // cost a registry slot and a map entry on EVERY clone of a hooked
        // function, and nothing ever released them: measured at ~200 bytes a
        // clone, 10 MB over 50k clones, against 0.3 MB for the same churn on an
        // unhooked function. Obfuscators re-clone their library set, so this is
        // a live path, not a hypothetical one.
        // Only a CONCEALED hook needs the record carried across. Its whole job
        // is to make debug queries answer for the original, and a clone that
        // skipped it would report "hooktrampoline" and hand the guest a tell.
        //
        // A plain guest hookfunction needs nothing here: the hook TABLE entry
        // above is what dispatches, and the guest installed that hook itself, so
        // there is nothing to hide from it -- restorefunction(clone) found no
        // record before this fix either. Skipping it keeps the map from growing
        // on the common path, where a clone-heavy guest would otherwise add an
        // entry per clone that nothing ever removes.
        if (!found->second.concealed)
            return;
        HookRecord record = found->second;
        record.ownsOriginal = false;
        // The stack beneath belongs to the record being borrowed from; a clone
        // unwinding it would release refs it never owned.
        record.below.reset();
        record.belowHookRef = LUA_NOREF;
        // A record a collected closure left at the clone's address goes first.
        (void)self->liveRecord(state, -1);
        self->rememberHookTarget(state, record, -1);
        self->hookRecords[lua_topointer(state, -1)] = record;
    }

    static int lCloneFunction(lua_State* state)
    {
        if (!lua_isfunction(state, 1))
            return raiseLuaError(state, "clonefunction expects a function");
        if (lua_iscfunction(state, 1))
        {
            // *** A C FUNCTION GETS A REAL CLONE TOO. ***
            //
            // This used to be `lua_pushvalue`, handing back the SAME object, so
            // `clonefunction(print) == print` was true. Three things wrong with
            // that: it fails the distinctness property every executor is tested
            // on (`clone ~= original`), it means hooking the "clone" also hooks
            // the original -- no isolation at all, because there is only one
            // object -- and the identity itself is a one-line tell.
            //
            // lua_clonefunction cannot be used: it api_check's isLfunction and
            // a C closure would be an API violation. So the C half is built the
            // same way it builds the Lua half -- a new closure carrying the
            // same innards.
            //
            // *** THE lua_CFunction POINTER IS DELIBERATELY SHARED. *** `c.f`
            // is what --envdump's naming falls back to when a closure is not in
            // envClosures by identity, so a clone that kept its own `c.f` would
            // start logging as "?" instead of "print". Copying the pointer is
            // what keeps a cloned call attributable, and it is also what makes
            // the clone actually behave like the original. `cont` and
            // `debugname` come along for the same reason.
            Closure* source = luaClosure(state, 1);
            if (!source || !source->isC)
                return raiseLuaError(state, "clonefunction expects a function");
            // Same preamble the Lua-closure path above uses: the allocation can
            // trigger a collection, and the new object has to survive it.
            luaC_checkGC(state);
            luaC_threadbarrier(state);
            lua_checkstack(state, 1);
            Closure* clone = luaF_newCclosure(state, source->nupvalues, source->env);
            clone->c.f = source->c.f;
            clone->c.cont = source->c.cont;
            clone->c.debugname = source->c.debugname;
            for (int index = 0; index < source->nupvalues; ++index)
                setobj2n(state, &clone->c.upvals[index], &source->c.upvals[index]);
            setclvalue(state, state->top, clone);
            ++state->top;
            inheritHookEntry(state, 1);
            return 1;
        }
        lua_clonefunction(state, 1);
        // lua_clonefunction gives the clone the CALLER's globals, not the
        // source's environment: a function given a custom env by setfenv lost
        // it on cloning, and a hooked one lost its dispatch table.
        lua_getfenv(state, 1);
        lua_setfenv(state, -2);
        inheritHookEntry(state, 1);
        return 1;
    }

    static int lGetCallingScript(lua_State* state)
    {
        lua_getglobal(state, "script");
        return 1;
    }

    static int lGetScriptClosure(lua_State* state)
    {
        Impl* self = owner(state);
        luaL_checkany(state, 1);
        lua_getfield(state, 1, "Source");
        if (!lua_isstring(state, -1))
        {
            lua_pop(state, 1);
            lua_pushnil(state);
            lua_pushliteral(state, "script has no readable Source");
            return 2;
        }
        std::size_t length = 0;
        const char* source = lua_tolstring(state, -1, &length);
        std::string bytecode;
        try
        {
            bytecode = self->compile(std::string_view(source, length));
        }
        catch (const std::exception& exception)
        {
            lua_pop(state, 1);
            lua_pushnil(state);
            lua_pushstring(state, exception.what());
            return 2;
        }
        lua_pop(state, 1);
        if (luau_load(state, "=getscriptclosure", bytecode.data(), bytecode.size(), 0) != LUA_OK)
        {
            lua_pushnil(state);
            lua_insert(state, -2);
            return 2;
        }
        return 1;
    }

    // hookfunction replaces the target closure in place, so every existing
    // reference to it runs the hook, and returns a copy that still runs the
    // original -- the contract UNC checks:
    //
    //     local ref = hookfunction(test, function() return false end)
    //     test() == false   ref() == true   test ~= ref
    //
    // The proto pointer is what gets replaced. Copying the hook's own proto into
    // the target is not enough on its own: a hook that captures anything (the
    // usual `local old; old = hookfunction(f, function(...) return old(...) end)`)
    // has more upvalues than the target has slots, and a Luau Closure allocates
    // its upvalue array inline, so it cannot grow. Instead the target is pointed
    // at one shared trampoline proto that takes no upvalues and asks the
    // dispatcher which hook belongs to the closure now running. `nupvalues` is
    // left alone -- the GC frees by that count, so lowering it would under-free.
    static bool threadVisitor(void* context, lua_Page*, GCObject* gco)
    {
        auto* threads = static_cast<std::pair<global_State*, std::vector<lua_State*>>*>(context);
        if (gco->gch.tt == LUA_TTHREAD && !isdead(threads->first, gco))
            threads->second.push_back(gco2th(gco));
        return false;
    }

    // *** A HOOKED LUA FUNCTION MAY BE RUNNING. *** Hooking swaps the closure's
    // prototype for the trampoline's and empties its upvalues, but a frame of
    // it that is live -- the caller a hook found with debug.info(2, "f"), or
    // one suspended in a coroutine -- resumes from its saved pc, which is an
    // index into the OLD code, against the closure's NEW prototype: it ran the
    // trampoline's constants and the dispatch table as its environment, and
    // raised "attempt to call missing method '__hook_dispatch' of table". Each
    // live frame is pointed at the reference instead, which holds the original
    // body with the very same upvalues, so it carries on exactly as it was;
    // only calls made from now on reach the hook.
    static void redirectLiveFrames(lua_State* state, const Closure* target, Closure* reference)
    {
        std::pair<global_State*, std::vector<lua_State*>> threads{state->global, {}};
        // The walk must not allocate on the Lua heap (see lGetGc).
        const size_t savedThreshold = state->global->GCthreshold;
        state->global->GCthreshold = SIZE_MAX;
        luaM_visitgco(state, &threads, &threadVisitor);
        state->global->GCthreshold = savedThreshold;
        for (lua_State* thread : threads.second)
        {
            bool touched = false;
            for (CallInfo* ci = thread->ci; ci >= thread->base_ci; --ci)
            {
                if (!ci->func || !ttisfunction(ci->func) || clvalue(ci->func) != target)
                    continue;
                if (!touched)
                {
                    luaC_threadbarrier(thread);
                    touched = true;
                }
                setclvalue(thread, ci->func, reference);
            }
        }
    }

    // *** EACH HOOKED LUA CLOSURE GETS ITS OWN DISPATCH ENVIRONMENT. *** The
    // trampoline finds __hook_dispatch through its closure's environment. That
    // was one shared table holding nothing else, and a live frame of the
    // hooked closure -- which keeps the closure itself as its cached `cl` until
    // the C call it is in returns -- then read and wrote its globals there:
    // print was nil. This table has __hook_dispatch and falls through, for
    // reads and writes alike, to the environment the closure had. getfenv
    // answers with that environment (see lStealthGetfenv).
    void pushHookEnvironment(lua_State* state, int index)
    {
        index = lua_absindex(state, index);
        lua_getfenv(state, index);
        if (isHookEnvironment(state, -1))
            return; // hooked again: it already has one
        DebuggerAllocationScope allocation(state);
        const int original = lua_gettop(state);
        lua_createtable(state, 0, 1);
        lua_getref(state, hookEnvRef);
        lua_getfield(state, -1, "__hook_dispatch");
        lua_setfield(state, -3, "__hook_dispatch");
        lua_pop(state, 1);
        lua_createtable(state, 0, 3);
        lua_pushvalue(state, original);
        lua_setfield(state, -2, "__index");
        lua_pushvalue(state, original);
        lua_setfield(state, -2, "__newindex");
        lua_pushliteral(state, "The metatable is locked");
        lua_setfield(state, -2, "__metatable");
        lua_setmetatable(state, -2);
        lua_getfield(state, LUA_REGISTRYINDEX, kHookEnvKey);
        lua_pushvalue(state, -2);
        lua_pushvalue(state, original);
        lua_rawset(state, -3);
        lua_pop(state, 1);
        lua_remove(state, original);
    }

    static bool isHookEnvironment(lua_State* state, int index)
    {
        if (!lua_istable(state, index))
            return false;
        index = lua_absindex(state, index);
        lua_getfield(state, LUA_REGISTRYINDEX, kHookEnvKey);
        lua_pushvalue(state, index);
        lua_rawget(state, -2);
        const bool found = !lua_isnil(state, -1);
        lua_pop(state, 2);
        return found;
    }

    // A dispatch environment at `index` is replaced by the one it falls
    // through to.
    static void showOriginalEnvironment(lua_State* state, int index)
    {
        if (!lua_istable(state, index))
            return;
        index = lua_absindex(state, index);
        lua_getfield(state, LUA_REGISTRYINDEX, kHookEnvKey);
        lua_pushvalue(state, index);
        lua_rawget(state, -2);
        if (lua_istable(state, -1))
            lua_replace(state, index);
        else
            lua_pop(state, 1);
        lua_pop(state, 1);
    }

    static int lHookFunction(lua_State* state)
    {
        if (!lua_isfunction(state, 1) || !lua_isfunction(state, 2))
            return raiseLuaError(state, "hookfunction expects two functions");

        Impl* self = owner(state);
        if (!self)
            return raiseLuaError(state, "hookfunction is unavailable");
        Closure* target = const_cast<Closure*>(
            static_cast<const Closure*>(lua_topointer(state, 1)));
        if (!target)
            return raiseLuaError(state, "hookfunction could not read the target");
        // Records of collected closures go now (they would otherwise only go
        // when something meets them), and one at the target's own address
        // that is not the target's goes before anything reads it.
        self->purgeStaleHookRecords(state);
        (void)self->liveRecord(state, 1);

        // The reference handed back must be a distinct object that still runs
        // the original body.
        if (target->isC)
        {
            // A genuine clone: same C function pointer, same upvalues, taken
            // *before* the target is overwritten. Capturing the target closure
            // itself would make the returned "original" call the hook, because
            // it is the very object about to be swapped -- that recursed until
            // the stack gave out.
            //
            // *** AND THE SAME CONTINUATION. *** (security, 2026-10-19) A frame
            // of the target suspended in a yield -- a coroutine inside a pcall
            // when pcall is hooked -- resumes through its closure's c.cont, and
            // hooking cleared the target's: resuming called a null pointer.
            // Live frames are moved onto this reference below (as a Lua
            // target's are), so the reference must carry the continuation they
            // will resume through. The target keeps none: its trampoline frames
            // must not be yieldable, or a yield in the hook would resume
            // through the ORIGINAL's continuation on the trampoline's frame.
            const lua_CFunction original = target->c.f;
            const lua_Continuation originalCont = target->c.cont;
            const int upvalues = target->nupvalues;
            for (int i = 1; i <= upvalues; ++i)
            {
                if (!lua_getupvalue(state, 1, i))
                {
                    lua_pushnil(state);
                }
            }
            lua_pushcclosurek(state, original, target->c.debugname, upvalues, originalCont);
        }
        else
        {
            lua_clonefunction(state, 1);
            // Keep the source's environment -- see lCloneFunction. For a target
            // already hooked that is the dispatch table, which is what lets the
            // reference reach the hook beneath.
            lua_getfenv(state, 1);
            lua_setfenv(state, -2);
        }
        const int refIndex = lua_gettop(state);
        // A debugger-level hook keeps its refs out of the registry's slots.
        const bool privateRefs = atDebuggerLevel();

        // Already hooked? Then the reference just cloned is a trampoline, not the
        // original body: give it the hook that is dispatching now, so calling it
        // runs the existing chain exactly as calling the target did a moment
        // ago, and remember the record underneath for restorefunction.
        std::shared_ptr<HookRecord> below;
        int belowHookRef = LUA_NOREF;
        lua_getfield(state, LUA_REGISTRYINDEX, kHookTableKey);
        lua_pushvalue(state, 1);
        lua_rawget(state, -2);
        if (lua_isfunction(state, -1))
        {
            belowHookRef = privateRefs ? debuggerRef(state, -1) : lua_ref(state, -1);
            lua_pop(state, 2);
            inheritHookEntry(state, 1);  // the reference is on top, as it expects
            const auto existing = self->liveRecord(state, 1);
            if (existing != self->hookRecords.end())
                below = std::make_shared<HookRecord>(existing->second);
        }
        else
        {
            lua_pop(state, 2);
        }

        // Remember the hook against the *reference* for C targets (whose
        // original we cannot re-enter otherwise) and against the target itself.
        lua_getfield(state, LUA_REGISTRYINDEX, kHookTableKey);
        lua_pushvalue(state, 1);
        lua_pushvalue(state, 2);
        lua_settable(state, -3);
        lua_pop(state, 1);

        // Remember the hook closure so a stack walk can hide its frame.
        lua_getfield(state, LUA_REGISTRYINDEX, kHookFuncSetKey);
        lua_pushvalue(state, 2);
        lua_pushboolean(state, 1);
        lua_rawset(state, -3);
        lua_pop(state, 1);

        if (target->isC)
        {
            // Live frames of the target (running, or suspended in a yield)
            // finish in the reference, which keeps the continuation they
            // resume through.
            redirectLiveFrames(state, target,
                const_cast<Closure*>(static_cast<const Closure*>(lua_topointer(state, refIndex))));
            target->c.f = &lCHookTrampoline;
            target->c.cont = nullptr;
        }
        else
        {
            // *** THE TRAMPOLINE FROM THE HOST'S OWN REF, AND CHECKED. ***
            // (security, 2026-10-19) It was fetched through a registry ref and
            // cast to a closure unchecked -- and debug.getregistry() writes the
            // guest's edits into the registry, so a table put in that slot had
            // its bytes installed as the target's prototype. The private ref
            // also keeps the trampoline (and so trampolineProto) alive whatever
            // the guest does to the registry.
            const Closure* trampoline = nullptr;
            if (self->trampolinePrivateRef != LUA_NOREF)
            {
                debuggerGetRef(state, self->trampolinePrivateRef);
                if (lua_isfunction(state, -1) && !lua_iscfunction(state, -1))
                    trampoline = static_cast<const Closure*>(lua_topointer(state, -1));
                lua_pop(state, 1);
            }
            if (!trampoline || trampoline->l.p != self->trampolineProto || trampoline->l.p->nups != 0)
                return raiseLuaError(state, "hookfunction trampoline is unavailable");
            redirectLiveFrames(state, target,
                const_cast<Closure*>(static_cast<const Closure*>(lua_topointer(state, refIndex))));
            // The upvalues stay: the trampoline uses none, and a live frame of
            // the target still running with it as its cached closure reads
            // them (see redirectLiveFrames).
            target->l.p = trampoline->l.p;
            luaC_objbarrier(state, target, target->l.p);

            // The trampoline resolves `__hook_dispatch` through the running
            // closure's own env, so the closure is pointed at the private
            // dispatch table (see createHookMachinery). It now runs only the
            // trampoline -- its real body was cloned into the reference above,
            // with its own env intact -- and getfenv/setfenv on it answer for
            // that clone, so the swap is not observable.
            self->pushHookEnvironment(state, 1);
            lua_setfenv(state, 1);
        }

        // Keep the original so restorefunction can put it back, and note who
        // installed the hook. `concealHook` is set by xdebug.hookfunc.
        {
            HookRecord record;
            lua_pushvalue(state, refIndex);
            record.privateRef = privateRefs;
            record.originalRef = privateRefs ? debuggerRef(state, -1) : lua_ref(state, -1);
            lua_pop(state, 1);
            record.byDebugger = atDebuggerLevel();
            record.concealed = self->concealHook;
            record.below = below;
            record.belowHookRef = belowHookRef;
            if (record.concealed)
            {
                lua_getfield(state, LUA_REGISTRYINDEX, kOriginalTargetsKey);
                if (lua_istable(state, -1))
                {
                    lua_pushvalue(state, refIndex);
                    lua_pushvalue(state, 1);
                    lua_rawset(state, -3);
                }
                lua_pop(state, 1);
            }
            self->rememberHookTarget(state, record, 1);
            self->hookRecords[lua_topointer(state, 1)] = record;
        }

        lua_pushvalue(state, refIndex);
        return 1;
    }

    // xdebug.hookfunc: hookfunction, but the hook is hidden from every debug
    // query that asks about the function -- getproto, getconstant, getupvalue,
    // getlocal and their plural forms all answer for the original.
    static int lHookFunctionConcealed(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self)
            return 0;
        self->concealHook = true;
        const int results = lHookFunction(state);
        self->concealHook = false;
        return results;
    }

    // restorefunction(f) -- put a hooked function back. Always returns nil, so
    // a caller learns nothing from the return value about whether a hook was
    // there; xdebug.ishooked answers that question deliberately.
    static int lRestoreFunction(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self || !lua_isfunction(state, 1))
        {
            lua_pushnil(state);
            return 1;
        }

        // By identity: a record a collected closure left at this address is not
        // this closure's (see liveRecord).
        const auto found = self->liveRecord(state, 1);
        if (found == self->hookRecords.end())
        {
            lua_pushnil(state);
            return 1;
        }

        // A hook installed from the debugger is the debugger's to undo. A script
        // calling this on one does nothing at all, and cannot tell that from
        // having restored something.
        if (found->second.byDebugger && !atDebuggerLevel())
        {
            lua_pushnil(state);
            return 1;
        }

        // A stacked hook: put the hook beneath back in front and keep the target
        // hooked. The body is already the trampoline, so nothing else moves.
        if (found->second.below)
        {
            HookRecord& top = found->second;
            lua_getfield(state, LUA_REGISTRYINDEX, kHookTableKey);
            lua_pushvalue(state, 1);
            if (top.privateRef)
                debuggerGetRef(state, top.belowHookRef);
            else
                lua_getref(state, top.belowHookRef);
            lua_rawset(state, -3);
            lua_pop(state, 1);
            if (top.privateRef)
                debuggerUnref(state, top.belowHookRef);
            else
                lua_unref(state, top.belowHookRef);
            top.belowHookRef = LUA_NOREF;
            self->releaseOwnedOriginal(state, top);
            const HookRecord restored = *top.below;
            found->second = restored;
            lua_pushnil(state);
            return 1;
        }

        Closure* target = const_cast<Closure*>(
            static_cast<const Closure*>(lua_topointer(state, 1)));
        pushHookOriginal(state, found->second);
        // *** NOTHING IS WRITTEN INTO THE TARGET ON TRUST. *** (security,
        // 2026-10-19) The original comes back through a ref -- a registry slot
        // for a guest's hook, which debug.getregistry() lets the guest edit --
        // and was cast to a closure unchecked. It must be a function of the
        // target's kind with the target's upvalue count, its prototype must fit
        // those slots, and the target must still be in the state hooking left
        // it in. Anything else is not restored (and the record is dropped).
        const Closure* original = lua_isfunction(state, -1)
            ? static_cast<const Closure*>(lua_topointer(state, -1))
            : nullptr;
        const bool consistent = target && original && target->isC == original->isC
            && target->nupvalues == original->nupvalues
            && (target->isC
                    ? target->c.f == &lCHookTrampoline
                    : (self->trampolineProto && target->l.p == self->trampolineProto && original->l.p
                          && original->l.p->nups <= target->nupvalues));

        if (consistent)
        {
            if (target->isC)
            {
                target->c.f = original->c.f;
                target->c.cont = original->c.cont;
            }
            else
            {
                target->l.p = original->l.p;
                luaC_objbarrier(state, target, target->l.p);
                // And its environment: hooking pointed it at the dispatch table.
                lua_getfenv(state, -1);
                lua_setfenv(state, 1);
            }
            // Hooking a Lua closure nils its upvalues, so they come back too.
            const int shared = target->nupvalues < original->nupvalues
                ? target->nupvalues
                : original->nupvalues;
            for (int index = 0; index < shared; ++index)
            {
                // setobj expands to a block, so each arm needs braces of its own.
                if (target->isC)
                {
                    const TValue* source = &original->c.upvals[index];
                    setobj(state, &target->c.upvals[index], source);
                }
                else
                {
                    const TValue* source = &original->l.uprefs[index];
                    setobj(state, &target->l.uprefs[index], source);
                }
            }
            luaC_barrierfast(state, target);
        }
        lua_pop(state, 1);

        // Only the record that MINTED the ref may release it; a clone borrowed
        // it (and loses its record with it -- see releaseOwnedOriginal).
        HookRecord done = std::move(found->second);
        self->hookRecords.erase(found);
        self->releaseHookRecord(state, done);

        // Forget it as a hook closure too, so a stack walk stops hiding it.
        lua_getfield(state, LUA_REGISTRYINDEX, kHookTableKey);
        lua_pushvalue(state, 1);
        lua_pushnil(state);
        lua_settable(state, -3);
        lua_pop(state, 1);

        lua_pushnil(state);
        return 1;
    }

    static int lIsHooked(lua_State* state)
    {
        Impl* self = owner(state);
        lua_pushboolean(state, self && self->hookRecordFor(state, 1) != nullptr);
        return 1;
    }

    // xdebug.lock/unlock/islocked. Debugger sessions are per thread and every
    // thread here is a coroutine on one OS thread, so this orders turns between
    // them rather than guarding memory from concurrent access.
    static int lLock(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self)
            return 0;
        // Re-locking from the owning thread is not an error; releasing once is
        // enough, because there is no recursion count to unwind.
        self->lockOwner = state;
        lua_pushboolean(state, 1);
        return 1;
    }

    static int lUnlock(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self)
            return 0;
        // Only the holder may release it, or one thread could free another's
        // turn and the ordering the lock exists for would not hold.
        const bool released = self->lockOwner == state;
        if (released)
            self->lockOwner = nullptr;
        lua_pushboolean(state, released);
        return 1;
    }

    static int lIsLocked(lua_State* state)
    {
        Impl* self = owner(state);
        // "Locked" means held by somebody else: a thread asking whether it may
        // proceed does not want its own lock reported back at it.
        lua_pushboolean(state,
            self && self->lockOwner != nullptr && self->lockOwner != state);
        return 1;
    }

    static int lIsDebuggerHooked(lua_State* state)
    {
        Impl* self = owner(state);
        const HookRecord* record = self ? self->hookRecordFor(state, 1) : nullptr;
        lua_pushboolean(state, record && record->byDebugger);
        return 1;
    }

    // Body of the trampoline: find the hook registered for the closure that is
    // running and call it with the same arguments.
    static int lHookDispatch(lua_State* state)
    {
        Impl* self = owner(state);
        const int argc = lua_gettop(state);

        // Level 1 is the trampoline itself -- the closure that was hooked.
        // Level 0 would be this C dispatcher and level 2 its caller.
        lua_Debug ar;
        if (!lua_getinfo(state, 1, "f", &ar))
            return raiseLuaError(state, "hook dispatch lost its closure");
        // `lua_getinfo` with "f" pushed the running closure.
        lua_getfield(state, LUA_REGISTRYINDEX, kHookTableKey);
        lua_pushvalue(state, -2);
        lua_gettable(state, -2);
        if (!lua_isfunction(state, -1))
            return raiseLuaError(state, "hook dispatch found no hook");
        lua_insert(state, 1);
        lua_pop(state, 2);          // drop the table and the closure copy
        lua_call(state, argc, LUA_MULTRET);
        return lua_gettop(state);
    }

    // Same idea for a C target, whose `c.f` was swapped instead of its proto.
    static int lCHookTrampoline(lua_State* state)
    {
        const int argc = lua_gettop(state);
        // Level 0 is this C closure, which *is* the function that was hooked.
        lua_Debug ar;
        if (!lua_getinfo(state, 0, "f", &ar))
            return raiseLuaError(state, "hook dispatch lost its callee");
        lua_getfield(state, LUA_REGISTRYINDEX, kHookTableKey);
        lua_pushvalue(state, -2);
        lua_gettable(state, -2);
        if (!lua_isfunction(state, -1))
            return raiseLuaError(state, "hook dispatch found no hook");
        // *** A HOOK THE DEBUGGER MADE COSTS THE GUEST ONE FRAME, THIS ONE. ***
        // (D5) This trampoline is the host's (custom_luau_markhostfunction), so
        // a hook the guest installed costs it its own body and original. A
        // debugger's hook body is the host's, and so is the original it calls
        // -- a copy made in the debugger's memory category -- so with this
        // frame the host's too, a hooked C function cost the guest NO frame,
        // where unhooked it costs one: a loader recursing to the limit went one
        // level deeper. Measured with newproxy hooked: "1=ok" against the
        // client's "1=overflow".
        if (custom_luau_hostclosure(static_cast<const Closure*>(lua_topointer(state, -1))))
            custom_luau_guestframe(state);
        lua_insert(state, 1);
        lua_pop(state, 2);
        lua_call(state, argc, LUA_MULTRET);
        return lua_gettop(state);
    }

    // secure_call(func, lvl, ...) -- call func with the `lvl` frames directly
    // below this one hidden from the guest's own debug.info / traceback for the
    // duration of the call, then revealed again on return. Frame 1 is the
    // function that called secure_call; lvl 2 also hides its caller. This is the
    // same spoof hookfunction uses (the frames are never removed, only skipped by
    // the stealth walkers), so it composes with hooks and cannot corrupt the VM.
    // secure_call's own [C] frame is machinery, hence invisible too.
    // xdebug.secure_call(level_spoof, func, ...)
    //
    // *** THE LEVEL COMES FIRST. *** It used to be (func, levels, ...), which
    // read backwards against every other spoofing call and put the optional
    // argument in the middle of the required ones. The call now reads the way
    // it is described: spoof this many frames, then call this, with these.
    //
    //     xdebug.secure_call(1, xdebug.getfenv().print, "hi")
    //
    // It applies a hook's frame concealment to any call, so code that is not
    // itself a hook -- a debug.sethook callback, say -- can reach a guest
    // function with the same stealth a hook body gets. It does NOT change the
    // callee's environment: a Lua closure already carries its own, so a guest
    // function invoked from here resolves its globals against the guest's
    // environment without anything being switched.
    static int lSecureCall(lua_State* state)
    {
        Impl* self = owner(state);
        const int levels = static_cast<int>(luaL_checkinteger(state, 1));
        luaL_checktype(state, 2, LUA_TFUNCTION);
        if (levels < 0)
            return raiseLuaError(state, "secure_call: level must be >= 0");
        const int extraArgs = lua_gettop(state) - 2; // forwarded to func

        CallInfo* ci = state->ci;
        const std::ptrdiff_t secureOffset = ci - state->base_ci;
        int hide = levels;
        const int available = static_cast<int>(ci - state->base_ci) - 1; // never hide base_ci
        if (hide > available)
            hide = available;

        const bool pushed = self && hide > 0;
        if (pushed)
            self->hiddenFrameRanges.emplace_back(secureOffset - hide, secureOffset - 1);

        luaL_checkstack(state, extraArgs + 1, "secure_call");
        lua_pushvalue(state, 2);
        for (int index = 0; index < extraArgs; ++index)
            lua_pushvalue(state, 3 + index);
        const int status = lua_pcall(state, extraArgs, LUA_MULTRET, 0);

        if (pushed)
            self->hiddenFrameRanges.pop_back();

        if (status != LUA_OK)
            lua_error(state); // propagate; the hidden range is already popped
        return lua_gettop(state) - (2 + extraArgs);
    }

    static int lIsCClosure(lua_State* state)
    {
        lua_pushboolean(state, lua_isfunction(state, 1) && lua_iscfunction(state, 1));
        return 1;
    }

    static int lIsLClosure(lua_State* state)
    {
        lua_pushboolean(state, lua_isfunction(state, 1) && !lua_iscfunction(state, 1));
        return 1;
    }

    static int lIsExecutorClosure(lua_State* state)
    {
        if (!lua_isfunction(state, 1))
        {
            lua_pushboolean(state, 0);
            return 1;
        }
        lua_getglobal(state, "print");
        const bool robloxNative = lua_rawequal(state, 1, -1) != 0;
        lua_pop(state, 1);
        lua_pushboolean(state, !robloxNative);
        return 1;
    }

    static int lForwardClosure(lua_State* state)
    {
        const int arguments = lua_gettop(state);
        lua_pushvalue(state, lua_upvalueindex(1));
        lua_insert(state, 1);
        if (lua_pcall(state, arguments, LUA_MULTRET, 0) != LUA_OK)
            lua_error(state);
        return lua_gettop(state);
    }

    static int lNewCClosure(lua_State* state)
    {
        if (!lua_isfunction(state, 1))
            return raiseLuaError(state, "newcclosure expects a function");
        lua_pushvalue(state, 1);
        lua_pushcclosure(state, &lForwardClosure, "newcclosure", 1);
        return 1;
    }

    static int lGetRenv(lua_State* state)
    {
        lua_getref(state, owner(state)->renvRef);
        retireImportCache(state);
        return 1;
    }

    static int lBase64Encode(lua_State* state)
    {
        std::size_t length = 0;
        const char* value = luaL_checklstring(state, 1, &length);
        const std::string encoded = base64Encode(std::string_view(value, length));
        lua_pushlstring(state, encoded.data(), encoded.size());
        return 1;
    }

    static int lBase64Decode(lua_State* state)
    {
        std::size_t length = 0;
        const char* value = luaL_checklstring(state, 1, &length);
        const std::optional<std::string> decoded = base64Decode(std::string_view(value, length));
        if (!decoded)
            return raiseLuaError(state, "invalid base64 input");
        lua_pushlstring(state, decoded->data(), decoded->size());
        return 1;
    }

    static int lGenerateBytes(lua_State* state)
    {
        Impl* self = owner(state);
        const int count = luaL_checkinteger(state, 1);
        if (count < 0 || count > 16 * 1024 * 1024)
            return raiseLuaError(state, "crypt.generatebytes size is out of range");
        std::string bytes(static_cast<std::size_t>(count), '\0');
        for (char& byte : bytes)
            byte = static_cast<char>(self->random() & 0xffu);
        const std::string encoded = base64Encode(bytes);
        lua_pushlstring(state, encoded.data(), encoded.size());
        return 1;
    }

    static int lGenerateKey(lua_State* state)
    {
        Impl* self = owner(state);
        std::string bytes(32, '\0');
        for (char& byte : bytes)
            byte = static_cast<char>(self->random() & 0xffu);
        const std::string encoded = base64Encode(bytes);
        lua_pushlstring(state, encoded.data(), encoded.size());
        return 1;
    }

    static int lEncrypt(lua_State* state)
    {
        std::size_t length = 0;
        const char* value = luaL_checklstring(state, 1, &length);
        // Read BEFORE pushing anything: with two arguments, slot 3 is where the
        // encoded result lands, and testing it afterwards found that string and
        // handed the data back as its own IV.
        const bool haveIv = !lua_isnoneornil(state, 3);
        const std::string encoded = base64Encode(std::string_view(value, length));
        lua_pushlstring(state, encoded.data(), encoded.size());
        if (!haveIv)
        {
            Impl* self = owner(state);
            std::string bytes(16, '\0');
            for (char& byte : bytes)
                byte = static_cast<char>(self->random() & 0xffu);
            const std::string iv = base64Encode(bytes);
            lua_pushlstring(state, iv.data(), iv.size());
        }
        else
            lua_pushvalue(state, 3);
        return 2;
    }

    static int lDecrypt(lua_State* state)
    {
        return lBase64Decode(state);
    }

    static int lHash(lua_State* state)
    {
        std::size_t valueLength = 0;
        std::size_t algorithmLength = 0;
        const char* value = luaL_checklstring(state, 1, &valueLength);
        const char* algorithm = luaL_optlstring(state, 2, "sha256", &algorithmLength);
        std::ostringstream text;
        std::uint64_t seed = stableHash(
            std::string_view(value, valueLength),
            std::string_view(algorithm, algorithmLength)
        );
        for (int index = 0; index < 4; ++index)
        {
            text << std::hex << std::setw(16) << std::setfill('0') << seed;
            seed = stableHash(std::to_string(seed), std::string_view(value, valueLength));
        }
        const std::string result = text.str();
        lua_pushlstring(state, result.data(), result.size());
        return 1;
    }

    static int lDebugGetConstant(lua_State* state)
    {
        Impl* self = owner(state);
        // xdebug.hookfunc hides its hook from every query that asks
        // about the function, so this answers for the original.
        Proto* proto = luaProto(state, self ? self->resolveConcealed(state, 1) : 1);
        const int index = luaL_checkinteger(state, 2);
        if (!proto || index <= 0 || index > proto->sizek)
        {
            lua_pushnil(state);
            return 1;
        }
        pushTValue(state, &proto->k[index - 1]);
        return 1;
    }

    static int lDebugGetConstants(lua_State* state)
    {
        Impl* self = owner(state);
        // xdebug.hookfunc hides its hook from every query that asks
        // about the function, so this answers for the original.
        Proto* proto = luaProto(state, self ? self->resolveConcealed(state, 1) : 1);
        lua_createtable(state, proto ? proto->sizek : 0, 0);
        if (!proto)
        {
            lua_pushinteger(state, 0);
            lua_setfield(state, -2, "n");
            return 1;
        }
        for (int index = 0; index < proto->sizek; ++index)
        {
            pushTValue(state, &proto->k[index]);
            lua_rawseti(state, -2, index + 1);
        }
        // A constant table can hold nil, with the same truncation effect.
        lua_pushinteger(state, proto->sizek);
        lua_setfield(state, -2, "n");
        return 1;
    }

    // *** CONCEALED LIKE debug.info. *** This was registered after the stealth
    // version and so replaced it, and it consulted neither the hook records nor
    // the machinery filter: debug.getinfo(hookedFn) reported the trampoline
    // (source "hooktrampoline", no params, vararg) and a numeric level counted
    // hook and secure_call frames the guest can otherwise never see.
    static int lDebugGetInfo(lua_State* state)
    {
        Impl* self = owner(state);
        lua_Debug info{};
        bool ok = false;
        bool inputFunction = lua_isfunction(state, 1);
        int level = 0;
        if (inputFunction)
        {
            const int resolved = self ? self->resolveConcealed(state, 1) : 1;
            lua_pushvalue(state, resolved);
            ok = lua_getinfo(state, -1, "slnua", &info) != 0;
            lua_pop(state, 1);
            if (resolved != 1)
                lua_settop(state, 1);
        }
        else
        {
            level = luaL_optinteger(state, 1, 1);
            if (self && level >= 1 && (forwardedByHook(state) || !callerIsDebugger(state, self)))
                level = visibleToPhysical(state, self, level);
            ok = level >= 0 && lua_getinfo(state, level, "slnua", &info) != 0;
        }
        if (!ok)
        {
            lua_pushnil(state);
            return 1;
        }

        lua_newtable(state);
        if (info.source && *info.source != '=' && *info.source != '@' && custom_luau_spoofing(state)
            && std::strpbrk(info.source, "\n\r"))
        {
            // xdebug.line_spoofing: a chunk named after its own source reads
            // that source as one line, as its short_src does
            std::string oneLine;
            for (const char* c = info.source; *c; ++c)
                if (*c != '\n' && *c != '\r')
                    oneLine += *c;
            lua_pushlstring(state, oneLine.data(), oneLine.size());
        }
        else
        {
            lua_pushstring(state, info.source ? info.source : "");
        }
        lua_setfield(state, -2, "source");
        lua_pushstring(state, info.short_src ? info.short_src : ""); lua_setfield(state, -2, "short_src");
        lua_pushstring(state, info.what ? info.what : ""); lua_setfield(state, -2, "what");
        lua_pushstring(state, info.name ? info.name : ""); lua_setfield(state, -2, "name");
        lua_pushinteger(state, info.currentline); lua_setfield(state, -2, "currentline");
        lua_pushinteger(state, info.nupvals); lua_setfield(state, -2, "nups");
        lua_pushinteger(state, info.nparams); lua_setfield(state, -2, "numparams");
        lua_pushinteger(state, info.isvararg ? 1 : 0); lua_setfield(state, -2, "is_vararg");
        if (inputFunction)
        {
            lua_pushvalue(state, 1);
            lua_setfield(state, -2, "func");
        }
        else
        {
            // The function actually running at that level -- shown as the
            // hooked target when the frame belongs to a hook's hidden original.
            lua_Debug frame;
            if (lua_getinfo(state, level, "f", &frame))
            {
                showHookTarget(state, -1);
                lua_setfield(state, -2, "func");
            }
        }
        return 1;
    }

    static int lDebugGetProto(lua_State* state)
    {
        Impl* self = owner(state);
        Proto* parent = luaProto(state, self ? self->resolveConcealed(state, 1) : 1);
        const int index = luaL_checkinteger(state, 2);
        Proto* child = parent && index > 0 && index <= parent->sizep ? parent->p[index - 1] : nullptr;
        if (lua_toboolean(state, 3))
        {
            lua_createtable(state, child ? 1 : 0, 0);
            if (child)
            {
                pushProtoClosure(state, child);
                lua_rawseti(state, -2, 1);
            }
            return 1;
        }
        pushProtoClosure(state, child);
        return 1;
    }

    static int lDebugGetProtos(lua_State* state)
    {
        Impl* self = owner(state);
        Proto* parent = luaProto(state, self ? self->resolveConcealed(state, 1) : 1);
        lua_createtable(state, parent ? parent->sizep : 0, 0);
        if (!parent)
        {
            lua_pushinteger(state, 0);
            lua_setfield(state, -2, "n");
            return 1;
        }
        for (int index = 0; index < parent->sizep; ++index)
        {
            pushProtoClosure(state, parent->p[index]);
            lua_rawseti(state, -2, index + 1);
        }
        lua_pushinteger(state, parent->sizep);
        lua_setfield(state, -2, "n");
        return 1;
    }

    // The frame `level` counts back from this C function: level 1 is its caller.
    static CallInfo* frameAt(lua_State* state, int level)
    {
        if (level < 0)
            return nullptr;
        CallInfo* ci = state->ci - level;
        if (ci < state->base_ci)
            return nullptr;
        return ci;
    }

    // Anywhere a level selects a frame, a function may be given instead: the
    // caller usually knows which function it means and not how deep the stack
    // happens to be. The innermost live frame running that function wins, so a
    // recursive function resolves to its current invocation.
    //
    // Returns -1 when the function is not on the stack.
    static int levelArgument(lua_State* state, int index)
    {
        if (lua_isfunction(state, index))
        {
            const void* target = lua_topointer(state, index);
            for (int level = 0;; ++level)
            {
                CallInfo* ci = frameAt(state, level);
                if (!ci)
                    return -1;
                if (ttisfunction(ci->func) && static_cast<const void*>(clvalue(ci->func)) == target)
                    return level;
            }
        }
        return static_cast<int>(luaL_checkinteger(state, index));
    }

    // A function that is not running has no frame, so it has no live values --
    // but its prototype still carries the names it declares. Reporting those
    // with `live = false` is far more useful than refusing the call, which is
    // what `debug.getlocals(f)` after `f()` has returned would otherwise do.
    static int pushDeclaredLocals(lua_State* state, int functionIndex)
    {
        Impl* self = owner(state);
        if (self)
            functionIndex = self->resolveConcealed(state, functionIndex);
        Proto* proto = luaProto(state, functionIndex);
        lua_createtable(state, proto ? proto->sizelocvars : 0, 0);
        if (!proto)
            return 1;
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
            // `value` is deliberately absent: there is no frame to read one from.
            lua_pushboolean(state, 0);
            lua_setfield(state, -2, "live");
            lua_pushinteger(state, variable.reg);
            lua_setfield(state, -2, "register");
            lua_rawseti(state, -2, written);
        }
        return 1;
    }

    // The name a prototype declares for its `index`-th local, or nullptr.
    static const LocVar* declaredLocal(lua_State* state, int functionIndex, int index)
    {
        Impl* self = owner(state);
        if (self)
            functionIndex = self->resolveConcealed(state, functionIndex);
        Proto* proto = luaProto(state, functionIndex);
        if (!proto || index <= 0)
            return nullptr;
        int seen = 0;
        for (int slot = 0; slot < proto->sizelocvars; ++slot)
        {
            if (!proto->locvars[slot].varname)
                continue;
            if (++seen == index)
                return &proto->locvars[slot];
        }
        return nullptr;
    }

    // debug.getstack reads *register slots*, not named locals. The previous
    // implementation went through `lua_getlocal`, which only answers for locals
    // the compiler kept debug names for, so `debug.getstack(1, 1)` came back nil
    // where UNC expects the value sitting in the first slot.
    static int lDebugGetStack(lua_State* state)
    {
        Impl* self = owner(state);
        // A numeric level is remapped to skip hook and secure_call frames, the
        // same as debug.info -- otherwise a guest could read a hooked frame's
        // stack that debug.info/traceback hide. The debugger sees the real
        // stack (visibleToPhysical no-ops at debugger level).
        int level;
        if (lua_isnumber(state, 1) && self)
        {
            const int visible = static_cast<int>(lua_tointeger(state, 1));
            level = visible >= 1 ? visibleToPhysical(state, self, visible) : visible;
        }
        else
        {
            level = levelArgument(state, 1);
        }
        CallInfo* ci = level < 0 ? nullptr : frameAt(state, level);
        if (!ci)
            return raiseLuaError(state, lua_isfunction(state, 1)
                ? "debug.getstack function is not on the call stack"
                : "debug.getstack level is out of range");
        const int count = static_cast<int>(ci->top - ci->base);

        if (!lua_isnoneornil(state, 2))
        {
            const int index = luaL_checkinteger(state, 2);
            if (index <= 0 || index > count)
                return raiseLuaError(state, "debug.getstack index is out of range");
            lua_checkstack(state, 1);
            setobj2s(state, state->top, ci->base + (index - 1));
            state->top++;
            return 1;
        }

        lua_createtable(state, count, 0);
        for (int index = 0; index < count; ++index)
        {
            lua_checkstack(state, 1);
            setobj2s(state, state->top, ci->base + index);
            state->top++;
            lua_rawseti(state, -2, index + 1);
        }
        // A register holding nil leaves a hole the length operator cannot see
        // past, so the count is reported rather than left to be inferred.
        lua_pushinteger(state, count);
        lua_setfield(state, -2, "n");
        return 1;
    }

    static int lDebugGetUpvalue(lua_State* state)
    {
        if (!lua_isfunction(state, 1))
            return raiseLuaError(state, "debug.getupvalue expects a function");
        const int index = luaL_checkinteger(state, 2);
        Impl* self = owner(state);
        const int target = self ? self->resolveConcealed(state, 1) : 1;
        if (!lua_getupvalue(state, target, index))
            lua_pushnil(state);
        return 1;
    }

    static int lDebugGetUpvalues(lua_State* state)
    {
        if (!lua_isfunction(state, 1))
            return raiseLuaError(state, "debug.getupvalues expects a function");
        Impl* self = owner(state);
        const int target = self ? self->resolveConcealed(state, 1) : 1;
        lua_newtable(state);
        int count = 0;
        for (int index = 1; index <= 255; ++index)
        {
            if (!lua_getupvalue(state, target, index))
                break;
            lua_rawseti(state, -2, index);
            count = index;
        }
        // An upvalue holding nil left a hole, so a function with two upvalues
        // whose second is nil read as having one.
        lua_pushinteger(state, count);
        lua_setfield(state, -2, "n");
        return 1;
    }

    // debug.getlocal([level,] index) -> name, value
    //
    // Unlike debug.getstack, which reads raw register slots, this answers only
    // for locals the compiler kept a debug name for -- the Lua 5.1 contract.
    static int lDebugGetLocal(lua_State* state)
    {
        const int level = levelArgument(state, 1);
        const int index = luaL_checkinteger(state, 2);
        if (index <= 0)
            return raiseLuaError(state, "debug.getlocal index must be positive");
        if (level < 0 && lua_isfunction(state, 1))
        {
            // Not running: the declared name is known, the value is not.
            const LocVar* declared = declaredLocal(state, 1, index);
            if (!declared)
            {
                lua_pushnil(state);
                return 1;
            }
            lua_pushlstring(state, getstr(declared->varname), declared->varname->len);
            lua_pushnil(state);
            return 2;
        }
        if (level < 0 || !frameAt(state, level))
            return raiseLuaError(state, "debug.getlocal level is out of range");

        const char* name = lua_getlocal(state, level, index);
        if (!name)
        {
            lua_pushnil(state);
            return 1;
        }
        // lua_getlocal pushed the value; return the name in front of it.
        lua_pushstring(state, name);
        lua_insert(state, -2);
        return 2;
    }

    // debug.getlocals(level) -> array of values, plus `n`, ALSO keyed by name.
    //
    // This comment used to describe `{index=, name=, value=}` records, and said
    // they were records "because a map would silently drop every shadowed
    // binding". That is not what this returns. Verified by running it against a
    // frame holding two locals of the same name:
    //     local alpha, beta, alpha = 1, "two", 3
    //     t = debug.getlocals(1)
    //     #t == 3, t.n == 3, t[1] == 1, t[2] == "two", t[3] == 3
    //     t.alpha == 3          <- the LAST binding wins
    //     t.beta  == "two"
    // The ARRAY preserves every binding, shadowed ones included; the name keys
    // keep only the last. The concern the old comment raised is real -- the
    // array half is what answers it, not records.
    static int lDebugGetLocals(lua_State* state)
    {
        const int level = levelArgument(state, 1);
        if (level < 0 && lua_isfunction(state, 1))
        {
            // Not running, so it has no values. The declared names are still
            // readable one at a time through debug.getlocal. `n` is present and
            // zero so a caller never has to special-case this shape.
            lua_newtable(state);
            lua_pushinteger(state, 0);
            lua_setfield(state, -2, "n");
            return 1;
        }
        if (level < 0 || !frameAt(state, level))
            return raiseLuaError(state, "debug.getlocals level is out of range");

        // A plain table of the values, like every other plural getter here --
        // getupvalues, getconstants, getprotos and getstack all hand back the
        // things themselves. Returning wrappers instead meant anything driving a
        // call with a frame's locals had to unpick them first.
        //
        // Each value is also stored under its name, so a caller can reach one
        // without counting slots. Positional entries keep every binding even
        // when two locals share a name; the named key holds the innermost.
        lua_newtable(state);
        int written = 0;
        for (int index = 1; index <= 255; ++index)
        {
            const char* name = lua_getlocal(state, level, index);
            if (!name)
                break;
            lua_pushvalue(state, -1);
            lua_rawseti(state, -3, ++written);
            lua_setfield(state, -2, name);
        }
        // Locals can legitimately hold nil, which leaves a hole the length
        // operator cannot see past, so the count is reported explicitly.
        lua_pushinteger(state, written);
        lua_setfield(state, -2, "n");
        return 1;
    }

    // debug.setlocal(level or function, index, value) -> name
    //
    // The write counterpart of debug.getlocal. Returns the name of the local it
    // wrote, or nil when there is no such local -- the Lua 5.1 contract. Unlike
    // debug.setstack, which addresses a raw register slot, this only reaches
    // locals the compiler kept a name for, and only while they are in scope at
    // the frame's current pc.
    static int lDebugSetLocal(lua_State* state)
    {
        const int level = levelArgument(state, 1);
        const int index = luaL_checkinteger(state, 2);
        luaL_checkany(state, 3);
        if (index <= 0)
            return raiseLuaError(state, "debug.setlocal index must be positive");

        if (level < 0 && lua_isfunction(state, 1))
        {
            // The function is not running. Its declared names are readable --
            // debug.getlocal answers for them -- but there is no frame to store
            // a value in, so there is nothing to write.
            lua_pushnil(state);
            return 1;
        }
        if (level < 0 || !frameAt(state, level))
            return raiseLuaError(state, "debug.setlocal level is out of range");

        lua_pushvalue(state, 3);
        // lua_setlocal pops the value it stores.
        const char* name = lua_setlocal(state, level, index);
        if (!name)
        {
            lua_pushnil(state);
            return 1;
        }
        lua_pushstring(state, name);
        return 1;
    }

    // xdebug.getaddress(value) -> a BARE uppercase hex string with no "0x"
    // prefix (e.g. 000001A3FAE56140) for anything reference-shaped, nil
    // otherwise. The old wording here said "0x..." and "plain scalar" and both
    // are wrong: a STRING has an address, because Luau interns strings as
    // collectable objects, so only numbers, booleans and nil answer nil.
    //
    // The point is identity across time: two tables sampled at different moments
    // cannot otherwise be told apart without comparing contents, which is
    // guesswork. The format matches the addresses the capture artefacts write --
    // samples.jsonl, frames-N.json, heap.jsonl -- so a value seen from Lua joins
    // directly against them.
    static int lAddressOf(lua_State* state)
    {
        luaL_checkany(state, 1);
        const void* pointer = lua_topointer(state, 1);
        if (!pointer)
        {
            // Numbers, booleans and nil have no identity to report.
            lua_pushnil(state);
            return 1;
        }
        char address[32];
        std::snprintf(address, sizeof(address), "%p", pointer);
        lua_pushstring(state, address);
        return 1;
    }

    // The Luau VM has no Lua 5.1 hook mechanism; it has a per-instruction
    // single-step callback. debug.sethook is emulated on top of that, and the
    // previous callback is chained rather than replaced, so anything else
    // holding the step hook -- the env logger, the debugger -- keeps receiving
    // every step.
    //
    // One behavioural difference the caller has to know about: luau_execute
    // selects its stepping and non-stepping dispatch loops from L->singlestep
    // once, when it is entered. Turning single-step on from inside a C function
    // therefore cannot affect the interpreter invocation already running, so a
    // hook begins firing at the next entry into the interpreter -- a pcall, a
    // coroutine resume, or a scheduler resume -- not on the very next
    // instruction of the frame that called sethook.
    static void onDebugStep(lua_State* state, lua_Debug* ar)
    {
        Impl* self = gHookOwner;
        if (self && self->previousDebugStep)
            self->previousDebugStep(state, ar);
        // The guest's hook must not run on a symbolic.jcc path: it would see
        // (and act on) state the debugger is about to throw away.
        if (roblox::symbolic::speculating())
            return;
        if (!self || self->hookRef == LUA_NOREF || self->inHook)
            return;

        const int depth = static_cast<int>(state->ci - state->base_ci);
        std::string event;
        int reportedLine = -1;
        if (self->hookMask.find('c') != std::string::npos && depth > self->lastDepth)
            event = "call";
        else if (self->hookMask.find('r') != std::string::npos && depth < self->lastDepth)
            event = "return";
        self->lastDepth = depth;

        lua_Debug info{};
        const bool haveInfo = lua_getinfo(state, 0, "l", &info) != 0;
        if (event.empty() && self->hookMask.find('l') != std::string::npos && haveInfo
            && info.currentline != self->lastLine)
        {
            event = "line";
            reportedLine = info.currentline;
        }
        self->lastLine = haveInfo ? info.currentline : self->lastLine;

        if (event.empty() && self->hookCount > 0)
        {
            if (++self->stepsSinceHook >= self->hookCount)
            {
                self->stepsSinceHook = 0;
                event = "count";
            }
        }

        if (event.empty())
            return;

        self->inHook = true;
        lua_getref(state, self->hookRef);
        if (lua_isfunction(state, -1))
        {
            lua_pushlstring(state, event.data(), event.size());
            int arguments = 1;
            if (reportedLine >= 0)
            {
                lua_pushinteger(state, reportedLine);
                arguments = 2;
            }
            if (lua_pcall(state, arguments, 0, 0) != LUA_OK)
            {
                std::fprintf(stderr, "debug hook error: %s\n", lua_tostring(state, -1));
                lua_pop(state, 1);
            }
        }
        else
        {
            lua_pop(state, 1);
        }
        self->inHook = false;
    }

    // debug.sethook([hook, mask, count]) -- no arguments clears it.
    static int lDebugSetHook(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self)
            return 0;

        if (self->hookRef != LUA_NOREF)
        {
            lua_unref(state, self->hookRef);
            self->hookRef = LUA_NOREF;
        }

        if (lua_isnoneornil(state, 1))
        {
            // Clearing: only give back single-step if this hook is what turned
            // it on. Another consumer -- the env logger or the debugger -- may
            // be relying on it.
            if (self->enabledSingleStep)
            {
                lua_singlestep(state, 0);
                self->enabledSingleStep = false;
            }
            self->hookMask.clear();
            self->hookCount = 0;
            return 0;
        }

        luaL_checktype(state, 1, LUA_TFUNCTION);
        self->hookMask = luaL_optstring(state, 2, "l");
        self->hookCount = luaL_optinteger(state, 3, 0);
        self->stepsSinceHook = 0;
        self->lastLine = -1;
        self->lastDepth = static_cast<int>(state->ci - state->base_ci);

        lua_pushvalue(state, 1);
        self->hookRef = lua_ref(state, -1);
        lua_pop(state, 1);

        gHookOwner = self;
        lua_Callbacks* callbacks = lua_callbacks(state);
        if (callbacks->debugstep != &onDebugStep)
        {
            self->previousDebugStep = callbacks->debugstep;
            callbacks->debugstep = &onDebugStep;
        }
        if (!self->enabledSingleStep)
        {
            lua_singlestep(state, 1);
            self->enabledSingleStep = true;
        }
        return 0;
    }

    // debug.gethook() -> hook, mask, count
    static int lDebugGetHook(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self || self->hookRef == LUA_NOREF)
        {
            lua_pushnil(state);
            lua_pushliteral(state, "");
            lua_pushinteger(state, 0);
            return 3;
        }
        lua_getref(state, self->hookRef);
        lua_pushlstring(state, self->hookMask.data(), self->hookMask.size());
        lua_pushinteger(state, self->hookCount);
        return 3;
    }

    // *** THE REGISTRY, WITHOUT THE DEBUGGER IN IT. *** The xdebug table, its
    // callbacks, its metatables and the hook machinery all live in the registry,
    // and handing the raw table over let an executor script read them -- and
    // CALL xdebug.connect -- in every run. The guest gets one stable table
    // holding every entry that is not the debugger's. Writes the guest makes to
    // it are carried into the real registry the next time it is fetched; an
    // entry the debugger owns can be neither overwritten nor removed that way.
    static int lDebugGetRegistry(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self)
        {
            lua_pushvalue(state, LUA_REGISTRYINDEX);
            return 1;
        }
        self->pushRegistryView(state);
        return 1;
    }

    int registryViewRef = LUA_NOREF;
    int registrySnapshotRef = LUA_NOREF;

    [[nodiscard]] bool registryEntryHidden(lua_State* state, int key, int value) const
    {
        return debuggerOwnsValue(state, key, trampolineProto)
            || debuggerOwnsValue(state, value, trampolineProto);
    }

    // *** THE HOST'S REGISTRY ENTRIES ARE NOT WRITTEN THROUGH. *** (security,
    // 2026-10-19) The view carries the guest's edits into the real registry,
    // and host code reads some entries back as the C++ values it stored: a
    // light userdata (a pointer) as key or value, or one of the host's own
    // named slots. Those keep their values whatever the guest does to its view.
    static bool hostRegistryEntry(lua_State* state, int key, int value)
    {
        key = lua_absindex(state, key);
        value = lua_absindex(state, value);
        if (lua_type(state, key) == LUA_TLIGHTUSERDATA || lua_type(state, value) == LUA_TLIGHTUSERDATA)
            return true;
        if (lua_type(state, key) != LUA_TSTRING)
            return false;
        size_t length = 0;
        const char* name = lua_tolstring(state, key, &length);
        const std::string_view text(name, length);
        return text.rfind("__customluau", 0) == 0 || text.rfind("CustomLuau.", 0) == 0;
    }

    void pushRegistryView(lua_State* state)
    {
        if (registryViewRef == LUA_NOREF)
        {
            // An ordinary guest-category table: it is "the registry" as far as
            // the guest can tell, so it must show up in getgc like one.
            DebuggerAllocationScope guestAllocation(state, 0);
            lua_newtable(state);
            registryViewRef = debuggerRef(state, -1);
            lua_pop(state, 1);
            DebuggerAllocationScope debuggerAllocation(state);
            lua_newtable(state);
            registrySnapshotRef = debuggerRef(state, -1);
            lua_pop(state, 1);
        }
        debuggerGetRef(state, registryViewRef);
        const int view = lua_gettop(state);
        debuggerGetRef(state, registrySnapshotRef);
        const int snapshot = lua_gettop(state);

        // Carry the guest's edits since the last fetch into the real registry.
        lua_pushnil(state);
        while (lua_next(state, view) != 0)
        {
            lua_pushvalue(state, -2);
            lua_rawget(state, snapshot);
            const bool changed = !lua_rawequal(state, -1, -2);
            lua_pop(state, 1);
            if (changed)
            {
                lua_pushvalue(state, -2);
                lua_rawget(state, LUA_REGISTRYINDEX);
                const bool protectedEntry = debuggerOwnsValue(state, -1, trampolineProto)
                    || hostRegistryEntry(state, -3, -1);
                lua_pop(state, 1);
                if (!protectedEntry)
                {
                    lua_pushvalue(state, -2);
                    lua_pushvalue(state, -2);
                    lua_rawset(state, LUA_REGISTRYINDEX);
                }
            }
            lua_pop(state, 1);
        }
        lua_pushnil(state);
        while (lua_next(state, snapshot) != 0)
        {
            lua_pushvalue(state, -2);
            lua_rawget(state, view);
            const bool removed = lua_isnil(state, -1);
            lua_pop(state, 1);
            if (removed)
            {
                lua_pushvalue(state, -2);
                lua_rawget(state, LUA_REGISTRYINDEX);
                const bool protectedEntry = debuggerOwnsValue(state, -1, trampolineProto)
                    || hostRegistryEntry(state, -3, -1);
                lua_pop(state, 1);
                if (!protectedEntry)
                {
                    lua_pushvalue(state, -2);
                    lua_pushnil(state);
                    lua_rawset(state, LUA_REGISTRYINDEX);
                }
            }
            lua_pop(state, 1);
        }

        // Rebuild both from the real registry, leaving out the debugger.
        lua_cleartable(state, view);
        lua_cleartable(state, snapshot);
        lua_pushnil(state);
        while (lua_next(state, LUA_REGISTRYINDEX) != 0)
        {
            const int value = lua_gettop(state);
            const int key = value - 1;
            if (!registryEntryHidden(state, key, value))
            {
                lua_pushvalue(state, key);
                lua_pushvalue(state, value);
                lua_rawset(state, view);
                lua_pushvalue(state, key);
                lua_pushvalue(state, value);
                lua_rawset(state, snapshot);
            }
            lua_pop(state, 1);
        }
        lua_pop(state, 1);  // the snapshot; the view stays on top
    }

    // debug.setproto(func, index, replacement) -- --unsafe only.
    //
    // Rewrites one entry of a function's child-prototype table, the table
    // debug.getproto and debug.getprotos read. The parent's CLOSURE
    // instructions capture upvalues positionally for the proto that was there
    // at compile time, so a replacement whose upvalue count differs leaves the
    // VM reading upvalues that do not exist. That check is enforced; everything
    // else about this call is the caller's problem, which is why it is gated.
    static int lDebugSetProto(lua_State* state)
    {
        Impl* self = owner(state);
        if (!self || !self->unsafeAllowed())
        {
            return raiseLuaError(state,
                "debug.setproto requires --unsafe; it can leave the VM in an invalid state");
        }

        Proto* parent = luaProto(state, 1);
        if (!parent)
            return raiseLuaError(state, "debug.setproto expects a Lua function");
        const int index = luaL_checkinteger(state, 2);
        if (index <= 0 || index > parent->sizep)
            return raiseLuaError(state, "debug.setproto index is out of range");

        Proto* replacement = luaProto(state, 3);
        if (!replacement)
            return raiseLuaError(state, "debug.setproto expects a Lua function to install");

        Proto* previous = parent->p[index - 1];
        if (previous && previous->nups != replacement->nups)
        {
            return raiseLuaError(state,
                "debug.setproto replacement captures %d upvalue(s) but the prototype it replaces "
                "captures %d; the parent's CLOSURE instruction would read past the end",
                replacement->nups, previous ? previous->nups : 0);
        }

        parent->p[index - 1] = replacement;
        // The parent now references a proto it did not before; without this the
        // collector can free the replacement while the parent still points at it.
        luaC_objbarrier(state, parent, replacement);

        pushProtoClosure(state, previous);
        return 1;
    }

    static int lDebugSetConstant(lua_State* state)
    {
        Impl* self = owner(state);
        // xdebug.hookfunc hides its hook from every query that asks
        // about the function, so this answers for the original.
        Proto* proto = luaProto(state, self ? self->resolveConcealed(state, 1) : 1);
        const int index = luaL_checkinteger(state, 2);
        // The trampoline every hooked Lua function shares is not the guest's to
        // edit: one write there redirects every hook's dispatch, the
        // debugger's included. It answers as a function with no such constant.
        if (!proto || index <= 0 || index > proto->sizek || (self && proto == self->trampolineProto))
            return raiseLuaError(state, "constant index is out of range");
        luaL_checkany(state, 3);
        TValue* value = state->base + 2;
        // *** A CONSTANT KEEPS ITS TYPE. *** (security, 2026-10-19) The VM
        // trusts a constant's type from the instruction that reads it, without
        // checking: DUPCLOSURE takes clvalue(k), DUPTABLE clones hvalue(k),
        // NAMECALL and GETTABLEKS read the key through tsvalue(k). Any value at
        // all used to be accepted, so a number written over one of those became
        // a pointer the VM followed. A value of the constant's own type is
        // what the instructions can take -- and not even that for a closure
        // constant: DUPCLOSURE also walks the CAPTUREs after it by the
        // closure's upvalue count, so another function can over-read.
        const TValue* current = &proto->k[index - 1];
        if (ttisfunction(current))
            return raiseLuaError(state, "debug.setconstant cannot replace a function constant");
        if (ttype(current) != ttype(value))
            return raiseLuaError(state, "debug.setconstant expects a %s for constant %d, got %s",
                lua_typename(state, ttype(current)), index, luaL_typename(state, 3));
        setobj(state, &proto->k[index - 1], value);
        luaC_barrier(state, proto, value);
        return 0;
    }

    static int lDebugSetStack(lua_State* state)
    {
        const int level = levelArgument(state, 1);
        const int index = luaL_checkinteger(state, 2);
        luaL_checkany(state, 3);
        CallInfo* ci = level < 0 ? nullptr : frameAt(state, level);
        if (!ci)
            return raiseLuaError(state, lua_isfunction(state, 1)
                ? "debug.setstack function is not on the call stack"
                : "debug.setstack level is out of range");
        // *** A LUA FRAME, AND THE GUEST'S. *** (security, 2026-10-19) Any frame
        // used to be writable, a C function's included -- and C code reads back
        // what it put on its own stack without checking its type again
        // (table.sort type-checks its table once, then indexes it raw on every
        // comparison). A comparator could put any value there for the C code
        // to treat as a table. Only a Lua function's registers are values the
        // VM checks as it uses them; the debugger's own frames are not the
        // guest's to write either.
        const Closure* frameFunction = ttisfunction(ci->func) ? clvalue(ci->func) : nullptr;
        if (!frameFunction || frameFunction->isC || !frameFunction->l.p
            || frameFunction->l.p->memcat == kDebuggerMemoryCategory)
            return raiseLuaError(state, "debug.setstack level is not a Lua function");
        const int count = static_cast<int>(ci->top - ci->base);
        if (index <= 0 || index > count || index > frameFunction->l.p->maxstacksize)
            return raiseLuaError(state, "debug.setstack index is out of range");
        // Writing into a live frame's register. The stack is a GC root, so the
        // store needs no barrier.
        setobj(state, ci->base + (index - 1), state->base + 2);
        return 0;
    }

    static int lDebugSetUpvalue(lua_State* state)
    {
        if (!lua_isfunction(state, 1))
            return raiseLuaError(state, "debug.setupvalue expects a function");
        // *** NOT A C FUNCTION'S. *** (security, 2026-10-19) A host C function
        // reads its upvalues as the C++ values it put there (an owner pointer,
        // a name), without checking again; the guest could replace them with
        // anything -- including a pointer it read out of another closure.
        if (lua_iscfunction(state, 1))
            return raiseLuaError(state, "debug.setupvalue expects a Lua function");
        const int index = luaL_checkinteger(state, 2);
        luaL_checkany(state, 3);
        lua_pushvalue(state, 3);
        (void)lua_setupvalue(state, 1, index);
        return 0;
    }

    static int lReadFile(lua_State* state)
    {
        if (useRealFiles(state))
        {
            const auto real = workspaceFile(state, 1);
            if (!real)
                return raiseLuaError(state, "readfile path must stay inside %s -- pass --no-sandbox to write outside it",
                workspaceRootDescription().c_str());
            std::ifstream in(*real, std::ios::binary);
            if (!in)
                return raiseLuaError(state, "file does not exist");
            std::ostringstream contents;
            contents << in.rdbuf();
            const std::string bytes = contents.str();
            lua_pushlstring(state, bytes.data(), bytes.size());
            return 1;
        }
        Impl* self = owner(state);
        const auto path = virtualPath(state, 1);
        if (!path || !self->files.contains(*path))
            return raiseLuaError(state, "virtual file does not exist");
        const std::string& value = self->files.at(*path);
        lua_pushlstring(state, value.data(), value.size());
        return 1;
    }

    void ensureVirtualParents(std::string_view path)
    {
        std::string parent = parentPath(path);
        while (!parent.empty())
        {
            folders.insert(parent);
            parent = parentPath(parent);
        }
    }

    static int lWriteFile(lua_State* state)
    {
        if (useRealFiles(state))
        {
            const auto real = workspaceFile(state, 1);
            if (!real)
                return raiseLuaError(state, "writefile path must stay inside %s -- pass --no-sandbox to write outside it",
                workspaceRootDescription().c_str());
            std::size_t size = 0;
            const char* bytes = luaL_checklstring(state, 2, &size);
            if (!workspaceWrite(*real, std::string_view(bytes, size), false))
                return raiseLuaError(state, "writefile could not write the file");
            return 0;
        }
        Impl* self = owner(state);
        const auto path = virtualPath(state, 1);
        if (!path)
            return raiseLuaError(state, "writefile path must stay inside the virtual executor filesystem");
        std::size_t length = 0;
        const char* value = luaL_checklstring(state, 2, &length);
        if (length > kMaxVirtualFileBytes)
            return raiseLuaError(state,
                "writefile exceeds the 2 MB virtual file limit");
        noteVirtualWrite("writefile");
        self->files[*path] = std::string(value, length);
        self->ensureVirtualParents(*path);
        return 0;
    }

    static int lAppendFile(lua_State* state)
    {
        if (useRealFiles(state))
        {
            const auto real = workspaceFile(state, 1);
            if (!real)
                return raiseLuaError(state, "appendfile path must stay inside %s -- pass --no-sandbox to write outside it",
                workspaceRootDescription().c_str());
            std::size_t size = 0;
            const char* bytes = luaL_checklstring(state, 2, &size);
            if (!workspaceWrite(*real, std::string_view(bytes, size), true))
                return raiseLuaError(state, "appendfile could not write the file");
            return 0;
        }
        Impl* self = owner(state);
        const auto path = virtualPath(state, 1);
        if (!path)
            return raiseLuaError(state, "appendfile path must stay inside the virtual executor filesystem");
        std::size_t length = 0;
        const char* value = luaL_checklstring(state, 2, &length);
        noteVirtualWrite("appendfile");
        std::string& stored = self->files[*path];
        if (stored.size() + length > kMaxVirtualFileBytes)
            return raiseLuaError(state,
                "appendfile exceeds the 2 MB virtual file limit");
        stored.append(value, length);
        self->ensureVirtualParents(*path);
        return 0;
    }

    static int lMakeFolder(lua_State* state)
    {
        if (useRealFiles(state))
        {
            const auto real = workspaceFile(state, 1);
            if (!real)
                return raiseLuaError(state, "makefolder path must stay inside %s -- pass --no-sandbox to write outside it",
                workspaceRootDescription().c_str());
            std::error_code error;
            std::filesystem::create_directories(*real, error);
            return 0;
        }
        Impl* self = owner(state);
        const auto path = virtualPath(state, 1);
        if (!path)
            return raiseLuaError(state, "makefolder path must stay inside the virtual executor filesystem");
        self->folders.insert(*path);
        self->ensureVirtualParents(*path);
        return 0;
    }

    static int lIsFile(lua_State* state)
    {
        if (useRealFiles(state))
        {
            const auto real = workspaceFile(state, 1);
            std::error_code error;
            lua_pushboolean(state,
                real && std::filesystem::is_regular_file(*real, error) ? 1 : 0);
            return 1;
        }
        const auto path = virtualPath(state, 1);
        lua_pushboolean(state, path && owner(state)->files.contains(*path));
        return 1;
    }

    static int lIsFolder(lua_State* state)
    {
        if (useRealFiles(state))
        {
            const auto real = workspaceFile(state, 1);
            std::error_code error;
            lua_pushboolean(state,
                real && std::filesystem::is_directory(*real, error) ? 1 : 0);
            return 1;
        }
        const auto path = virtualPath(state, 1);
        lua_pushboolean(state, path && owner(state)->folders.contains(*path));
        return 1;
    }

    static int lDeleteFile(lua_State* state)
    {
        if (useRealFiles(state))
        {
            const auto real = workspaceFile(state, 1);
            std::error_code error;
            if (real)
                std::filesystem::remove(*real, error);
            return 0;
        }
        const auto path = virtualPath(state, 1);
        if (path) owner(state)->files.erase(*path);
        return 0;
    }

    static int lDeleteFolder(lua_State* state)
    {
        if (useRealFiles(state))
        {
            const auto real = workspaceFile(state, 1);
            std::error_code error;
            if (real)
                std::filesystem::remove_all(*real, error);
            return 0;
        }
        Impl* self = owner(state);
        const auto path = virtualPath(state, 1);
        if (!path) return 0;
        const std::string prefix = *path + '/';
        for (auto iterator = self->files.begin(); iterator != self->files.end();)
            iterator = iterator->first.starts_with(prefix) ? self->files.erase(iterator) : std::next(iterator);
        for (auto iterator = self->folders.begin(); iterator != self->folders.end();)
            iterator = (*iterator == *path || iterator->starts_with(prefix))
                ? self->folders.erase(iterator) : std::next(iterator);
        return 0;
    }

    static int lListFiles(lua_State* state)
    {
        if (useRealFiles(state))
        {
            const auto real = workspaceFile(state, 1);
            lua_newtable(state);
            if (!real)
                return 1;
            std::error_code error;
            int written = 0;
            for (std::filesystem::directory_iterator it(*real, error), end;
                 !error && it != end; it.increment(error))
            {
                const std::string name = it->path().lexically_relative(kWorkspaceRoot).string();
                lua_pushlstring(state, name.data(), name.size());
                lua_rawseti(state, -2, ++written);
            }
            return 1;
        }
        Impl* self = owner(state);
        const auto path = virtualPath(state, 1);
        lua_newtable(state);
        if (!path) return 1;
        const std::string prefix = *path + '/';
        std::vector<std::string> entries;
        for (const auto& [name, value] : self->files)
        {
            (void)value;
            if (name.starts_with(prefix) && name.find('/', prefix.size()) == std::string::npos)
                entries.push_back(name);
        }
        for (const std::string& name : self->folders)
            if (name.starts_with(prefix) && name.find('/', prefix.size()) == std::string::npos)
                entries.push_back(name);
        std::sort(entries.begin(), entries.end());
        entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
        for (std::size_t index = 0; index < entries.size(); ++index)
        {
            lua_pushlstring(state, entries[index].data(), entries[index].size());
            lua_rawseti(state, -2, static_cast<int>(index + 1));
        }
        return 1;
    }

    int pushLoadedVirtualFile(lua_State* state, std::string_view path)
    {
        const auto found = files.find(std::string(path));
        if (found == files.end())
        {
            lua_pushnil(state);
            lua_pushliteral(state, "virtual file does not exist");
            return 2;
        }
        std::string bytecode;
        try
        {
            bytecode = compile(found->second);
        }
        catch (const std::exception& exception)
        {
            lua_pushnil(state);
            lua_pushstring(state, exception.what());
            return 2;
        }
        const std::string chunk = "=" + std::string(path);
        if (luau_load(state, chunk.c_str(), bytecode.data(), bytecode.size(), 0) != LUA_OK)
        {
            lua_pushnil(state);
            lua_insert(state, -2);
            return 2;
        }
        return 1;
    }

    static int lLoadFile(lua_State* state)
    {
        const auto path = virtualPath(state, 1);
        if (!path)
        {
            lua_pushnil(state);
            lua_pushliteral(state, "loadfile path must stay inside the virtual executor filesystem");
            return 2;
        }
        return owner(state)->pushLoadedVirtualFile(state, *path);
    }

    static int lDoFile(lua_State* state)
    {
        const auto path = virtualPath(state, 1);
        if (!path)
            return raiseLuaError(state, "dofile path must stay inside the virtual executor filesystem");
        const int loaded = owner(state)->pushLoadedVirtualFile(state, *path);
        if (loaded != 1 || !lua_isfunction(state, -1))
            return raiseLuaError(state, "%s", lua_tostring(state, -1));
        lua_call(state, 0, LUA_MULTRET);
        return lua_gettop(state) - 1;
    }

    static int lGetCallbackValue(lua_State* state)
    {
        const char* property = luaL_checkstring(state, 2);

        // A callback member cannot be read through the normal path: it RAISES
        // ("OnInvoke is a callback member of BindableFunction; you can only set
        // the callback value, get is not available"), which is exactly what a
        // client does to a script -- and exactly what getcallbackvalue exists
        // to get around. Reading the field here made the one case this function
        // is for the one case it could not answer. The Roblox side publishes a
        // lookup in the registry; ask it first.
        lua_getfield(state, LUA_REGISTRYINDEX, "customluau.callbacklookup");
        if (lua_isfunction(state, -1))
        {
            lua_pushvalue(state, 1);
            lua_pushvalue(state, 2);
            if (lua_pcall(state, 2, 2, 0) == 0)
            {
                // The second result says the member IS a callback one, in which
                // case nil is the answer rather than a reason to read the field
                // -- reading it would raise on the very members this is for.
                const bool isCallback = lua_toboolean(state, -1) != 0;
                lua_pop(state, 1);
                if (isCallback)
                    return 1;
                lua_pop(state, 1);
            }
            else
            {
                lua_pop(state, 1);
            }
        }
        else
        {
            lua_pop(state, 1);
        }

        // Not a bound callback. Ordinary properties still answer their value,
        // which is what this returned before and what a plain read gives.
        lua_getfield(state, 1, property);
        return 1;
    }

    static int lConnectionNoop(lua_State*) { return 0; }

    static int lGetConnections(lua_State* state)
    {
        lua_createtable(state, 1, 0);
        lua_newtable(state);
        lua_pushboolean(state, 1); lua_setfield(state, -2, "Enabled");
        lua_pushboolean(state, 0); lua_setfield(state, -2, "ForeignState");
        lua_pushboolean(state, 1); lua_setfield(state, -2, "LuaConnection");
        lua_pushcfunction(state, &lConnectionNoop, "connection.Function"); lua_setfield(state, -2, "Function");
        lua_newthread(state); lua_setfield(state, -2, "Thread");
        for (const char* name : {"Fire", "Defer", "Disconnect", "Disable", "Enable"})
        {
            lua_pushcfunction(state, &lConnectionNoop, name);
            lua_setfield(state, -2, name);
        }
        lua_rawseti(state, -2, 1);
        return 1;
    }

    static int lGetCustomAsset(lua_State* state)
    {
        const auto path = virtualPath(state, 1);
        if (!path || !owner(state)->files.contains(*path))
            return raiseLuaError(state, "custom asset does not exist in the virtual filesystem");
        const std::string result = "rbxasset://virtual/" + *path;
        lua_pushlstring(state, result.data(), result.size());
        return 1;
    }

    static int lGetHiddenProperty(lua_State* state)
    {
        const char* property = luaL_checkstring(state, 2);
        lua_getfield(state, 1, property);
        lua_pushboolean(state, 1);
        return 2;
    }

    static int lSetHiddenProperty(lua_State* state)
    {
        const char* property = luaL_checkstring(state, 2);
        luaL_checkany(state, 3);
        lua_pushvalue(state, 3);
        lua_setfield(state, 1, property);
        lua_pushboolean(state, 1);
        return 1;
    }

    static int lIsScriptable(lua_State* state)
    {
        const std::string property = luaL_checkstring(state, 2);
        lua_pushboolean(state, property != "size_xml");
        return 1;
    }

    static int lSetScriptable(lua_State* state)
    {
        const std::string property = luaL_checkstring(state, 2);
        lua_pushboolean(state, property != "size_xml");
        return 1;
    }

    static int lGetRawMetatable(lua_State* state)
    {
        if (!lua_getmetatable(state, 1))
            lua_pushnil(state);
        return 1;
    }

    // Whether the table at `index` is a host type's metatable: one registered
    // under a type name (luaL_newmetatable), which is how the host recognises
    // its own userdata (RobloxEnvironment's hasMetatable / testBox).
    static bool isHostTypeMetatable(lua_State* state, int index)
    {
        index = lua_absindex(state, index);
        lua_pushnil(state);
        while (lua_next(state, LUA_REGISTRYINDEX) != 0)
        {
            if (lua_type(state, -2) == LUA_TSTRING && lua_rawequal(state, -1, index))
            {
                lua_pop(state, 2);
                return true;
            }
            lua_pop(state, 1);
        }
        return false;
    }

    static int lSetRawMetatable(lua_State* state)
    {
        if (!lua_istable(state, 2) && !lua_isnil(state, 2))
            return raiseLuaError(state, "setrawmetatable expects a table or nil metatable");
        // *** NO USERDATA TAKES ON ANOTHER TYPE. *** (security, 2026-10-19) The
        // host tells its userdata apart by metatable alone and then reads the
        // payload as that type's C++ object. Handing a userdata a host type's
        // metatable -- a Vector3 box, or a payload-less newproxy(), given the
        // Instance metatable -- made the host read it as an Instance. Taking a
        // host metatable away is harmless (the host stops recognising the
        // object); giving one is refused unless it is already the object's.
        if (lua_type(state, 1) == LUA_TUSERDATA && lua_istable(state, 2) && isHostTypeMetatable(state, 2))
        {
            bool alreadyIts = false;
            if (lua_getmetatable(state, 1))
            {
                alreadyIts = lua_rawequal(state, -1, 2) != 0;
                lua_pop(state, 1);
            }
            if (!alreadyIts)
                return raiseLuaError(state, "setrawmetatable cannot give a userdata another type's metatable");
        }
        lua_pushvalue(state, 2);
        lua_setmetatable(state, 1);
        lua_pushvalue(state, 1);
        return 1;
    }

    static int lHookMetamethod(lua_State* state)
    {
        const char* method = luaL_checkstring(state, 2);
        if (!lua_isfunction(state, 3))
            return raiseLuaError(state, "hookmetamethod expects a replacement function");
        if (!lua_getmetatable(state, 1))
            return raiseLuaError(state, "object does not have a metatable");
        const int metatable = lua_gettop(state);
        lua_getfield(state, metatable, method);
        lua_pushvalue(state, 3);
        lua_setfield(state, metatable, method);
        lua_remove(state, metatable);
        return 1;
    }

    static int lGetNamecallMethod(lua_State* state)
    {
        const char* method = lua_namecallatom(state, nullptr);
        if (method) lua_pushstring(state, method); else lua_pushnil(state);
        return 1;
    }

    // setnamecallmethod(name) -- rewrite the method a __namecall is dispatching,
    // from inside a hook on __namecall. The name lives in `L->namecall`, which is
    // what lua_namecallatom reads and what every __namecall handler dispatches
    // on, so replacing it redirects the call: read "New", write "Destroy", and
    // the original handler runs Destroy. The string is interned, and the GC
    // marks L->namecall, so it stays alive for the rest of the dispatch.
    static int lSetNamecallMethod(lua_State* state)
    {
        size_t length = 0;
        const char* name = luaL_checklstring(state, 1, &length);
        // Only meaningful during a namecall. The VM does not clear the field
        // after dispatch, so this catches a call made before any namecall has
        // happened but not one made after an earlier dispatch -- there is no
        // flag to read for that. Writing it then is harmless: the next NAMECALL
        // overwrites it before anything dispatches on it.
        if (!state->namecall)
            luaL_error(state, "setnamecallmethod: not in a __namecall");
        state->namecall = luaS_newlstr(state, name, length);
        return 0;
    }

    static int lIsReadonly(lua_State* state)
    {
        if (!lua_istable(state, 1))
        {
            lua_pushboolean(state, 0);
            return 1;
        }
        lua_pushboolean(state, lua_getreadonly(state, 1));
        return 1;
    }

    static int lSetReadonly(lua_State* state)
    {
        if (!lua_istable(state, 1))
            return raiseLuaError(state, "setreadonly expects a table");
        lua_setreadonly(state, 1, lua_toboolean(state, 2));
        return 0;
    }

    static int lIdentityString(lua_State* state)
    {
        std::size_t length = 0;
        const char* value = luaL_checklstring(state, 1, &length);
        lua_pushlstring(state, value, length);
        return 1;
    }

    static int lQueueOnTeleport(lua_State* state)
    {
        std::size_t length = 0;
        const char* value = luaL_checklstring(state, 1, &length);
        owner(state)->teleportQueue.assign(value, length);
        return 0;
    }

    static int lRequest(lua_State* state)
    {
        luaL_checktype(state, 1, LUA_TTABLE);

        http::Request request;
        lua_getfield(state, 1, "Url");
        if (!lua_isstring(state, -1))
        {
            lua_pop(state, 1);
            luaL_error(state, "request requires a Url");
        }
        request.url = lua_tostring(state, -1);
        lua_pop(state, 1);

        lua_getfield(state, 1, "Method");
        if (lua_isstring(state, -1))
            request.method = lua_tostring(state, -1);
        lua_pop(state, 1);

        lua_getfield(state, 1, "Body");
        if (lua_isstring(state, -1))
        {
            std::size_t length = 0;
            const char* body = lua_tolstring(state, -1, &length);
            request.body.assign(body, length);
        }
        lua_pop(state, 1);

        bool sawUserAgent = false;
        lua_getfield(state, 1, "Headers");
        if (lua_istable(state, -1))
        {
            const int headerIndex = lua_gettop(state);
            lua_pushnil(state);
            while (lua_next(state, headerIndex) != 0)
            {
                if (lua_isstring(state, -2) && lua_isstring(state, -1))
                {
                    std::string name = lua_tostring(state, -2);
                    request.headers.emplace_back(name, lua_tostring(state, -1));
                    std::transform(name.begin(), name.end(), name.begin(),
                        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (name == "user-agent")
                        sawUserAgent = true;
                }
                lua_pop(state, 1);
            }
        }
        lua_pop(state, 1);
        // outgoingUserAgent, not userAgent: in --executor mode a script that
        // does not set its own User-Agent must get the EXECUTOR's, and
        // userAgent() answers the Roblox client's regardless of form.
        if (!sawUserAgent)
            request.headers.emplace_back("User-Agent", http::outgoingUserAgent());

        const http::Response response = http::perform(request);
        if (!response.error.empty())
            luaL_error(state, "request failed: %s", response.error.c_str());

        lua_newtable(state);
        lua_pushinteger(state, response.statusCode); lua_setfield(state, -2, "StatusCode");
        lua_pushlstring(state, response.statusMessage.data(), response.statusMessage.size());
        lua_setfield(state, -2, "StatusMessage");
        lua_pushboolean(state, response.success); lua_setfield(state, -2, "Success");
        lua_pushlstring(state, response.body.data(), response.body.size());
        lua_setfield(state, -2, "Body");
        lua_createtable(state, 0, static_cast<int>(response.headers.size()));
        for (const auto& [name, value] : response.headers)
        {
            lua_pushlstring(state, value.data(), value.size());
            lua_setfield(state, -2, name.c_str());
        }
        lua_setfield(state, -2, "Headers");
        return 1;
    }

    static int lSetClipboard(lua_State* state)
    {
        std::size_t length = 0;
        const char* value = luaL_checklstring(state, 1, &length);
        owner(state)->clipboard.assign(value, length);
        return 0;
    }

    static int lSetFpsCap(lua_State* state)
    {
        const double requested = std::max(0.0, luaL_checknumber(state, 1));
        owner(state)->fpsCap = requested;
        // 0 means uncapped in Roblox; the signals still need a real delta.
        roblox::setEmulatedFrameRate(requested > 0.0 ? requested : 240.0);
        return 0;
    }

    // What getgc collects on one pass over the allocator's pages. The objects
    // are gathered first and pushed afterwards because building the result table
    // allocates, and allocating during the walk would move the pages being
    // walked.
    struct GetGcCollect
    {
        global_State* global = nullptr;
        bool includeTables = false;
        std::vector<GCObject*> objects;
        // Hooked guest closures run this prototype and must stay visible.
        const void* exemptProto = nullptr;
        // The real registry: the guest is shown the filtered view instead.
        const GCObject* hiddenRegistry = nullptr;
    };

    static bool getGcVisitor(void* context, lua_Page*, GCObject* gco)
    {
        GetGcCollect* collect = static_cast<GetGcCollect*>(context);
        // A dead object is unreachable and due to be swept. Handing one to the
        // guest is a use-after-free as soon as the next step runs, so it is
        // skipped even though the page still holds it.
        if (isdead(collect->global, gco))
            return false;
        const uint8_t tag = gco->gch.tt;
        // Roblox executors return functions and userdata by default and add
        // tables only when asked, because the table set is far larger and most
        // callers are hunting closures.
        const bool wanted = tag == LUA_TFUNCTION || tag == LUA_TUSERDATA ||
                            (collect->includeTables && tag == LUA_TTABLE);
        // Never the debugger's own objects (kDebuggerMemoryCategory), and never
        // the raw registry, which holds them.
        if (wanted && gco != collect->hiddenRegistry && !debuggerOwnsObject(gco, collect->exemptProto))
            collect->objects.push_back(gco);
        return false;
    }

    // Real heap enumeration. This used to return a one-element table holding
    // _G, which is present-but-dead: every caller that walked the result found
    // exactly one object and concluded the heap was empty. The sampler's "u"
    // array covers the closure-state case, but only for frames that are ON the
    // stack -- getgc is the way to reach a closure that is merely reachable.
    static int lGetGc(lua_State* state)
    {
        Impl* self = owner(state);
        GetGcCollect collect;
        collect.global = state->global;
        collect.includeTables = lua_toboolean(state, 1) != 0;
        collect.exemptProto = self ? self->trampolineProto : nullptr;
        collect.hiddenRegistry = gcvalue(registry(state));
        // Bring the registry view up to date BEFORE the walk (it allocates, and
        // the walk must not): it is the registry the guest is meant to find.
        if (self)
        {
            self->pushRegistryView(state);
            lua_pop(state, 1);
        }

        // The collection walk must not allocate: luaM_visitgco iterates the
        // allocator's own pages, and a GC step during it would free pages out
        // from under the iteration. Building the table below DOES allocate, so
        // the threshold stays raised until the last object has been stored.
        const size_t savedThreshold = collect.global->GCthreshold;
        collect.global->GCthreshold = SIZE_MAX;

        luaM_visitgco(state, &collect, &getGcVisitor);

        lua_createtable(state, static_cast<int>(collect.objects.size()), 0);
        int written = 0;
        for (GCObject* gco : collect.objects)
        {
            TValue value;
            value.value.gc = gco;
            value.tt = gco->gch.tt;
            setobj2s(state, state->top, &value);
            incr_top(state);
            lua_rawseti(state, -2, ++written);
        }

        collect.global->GCthreshold = savedThreshold;
        return 1;
    }

    static int lGetLoadedModules(lua_State* state)
    {
        lua_createtable(state, 1, 0);
        lua_getglobal(state, "Instance");
        if (lua_istable(state, -1))
        {
            lua_getfield(state, -1, "new");
            lua_remove(state, -2);
            if (lua_isfunction(state, -1))
            {
                lua_pushliteral(state, "ModuleScript");
                lua_call(state, 1, 1);
                lua_rawseti(state, -2, 1);
                return 1;
            }
        }
        lua_pop(state, 1);
        return 1;
    }

    static int lGetScripts(lua_State* state)
    {
        lua_createtable(state, 1, 0);
        lua_getglobal(state, "script");
        if (!lua_isnil(state, -1))
            lua_rawseti(state, -2, 1);
        else
            lua_pop(state, 1);
        return 1;
    }





    static int lGetScriptEnvironment(lua_State* state)
    {
        luaL_checkany(state, 1);
        lua_newtable(state);
        lua_pushvalue(state, 1);
        lua_setfield(state, -2, "script");
        return 1;
    }

    static int lGetThreadIdentity(lua_State* state)
    {
        lua_pushinteger(state, owner(state)->threadIdentity);
        return 1;
    }

    static int lSetThreadIdentity(lua_State* state)
    {
        owner(state)->threadIdentity = luaL_checkinteger(state, 1);
        return 0;
    }

    static int lDrawingDestroy(lua_State* state)
    {
        if (lua_istable(state, 1))
        {
            lua_pushboolean(state, 0); lua_setfield(state, 1, "Visible");
            lua_pushboolean(state, 1); lua_setfield(state, 1, "__destroyed");
        }
        return 0;
    }

    static int lDrawingNew(lua_State* state)
    {
        const char* type = luaL_checkstring(state, 1);
        lua_newtable(state);
        lua_pushboolean(state, 1); lua_setfield(state, -2, "__executor_drawing");
        lua_pushboolean(state, 0); lua_setfield(state, -2, "Visible");
        lua_pushstring(state, type); lua_setfield(state, -2, "Type");
        lua_pushcfunction(state, &lDrawingDestroy, "Drawing.Destroy"); lua_setfield(state, -2, "Destroy");
        lua_pushcfunction(state, &lDrawingDestroy, "Drawing.Remove"); lua_setfield(state, -2, "Remove");
        return 1;
    }

    static int lIsRenderObject(lua_State* state)
    {
        if (!lua_istable(state, 1))
        {
            lua_pushboolean(state, 0);
            return 1;
        }
        lua_getfield(state, 1, "__executor_drawing");
        const bool result = lua_toboolean(state, -1) != 0;
        lua_pop(state, 1);
        lua_pushboolean(state, result);
        return 1;
    }

    static int lGetRenderProperty(lua_State* state)
    {
        const char* property = luaL_checkstring(state, 2);
        lua_getfield(state, 1, property);
        return 1;
    }

    static int lSetRenderProperty(lua_State* state)
    {
        const char* property = luaL_checkstring(state, 2);
        luaL_checkany(state, 3);
        lua_pushvalue(state, 3);
        lua_setfield(state, 1, property);
        return 0;
    }

    static int lWebSocketConnect(lua_State* state)
    {
        (void)luaL_checkstring(state, 1);
        lua_newtable(state);
        lua_pushcfunction(state, &lNoop, "WebSocket.Send"); lua_setfield(state, -2, "Send");
        lua_pushcfunction(state, &lNoop, "WebSocket.Close"); lua_setfield(state, -2, "Close");
        lua_newtable(state); lua_setfield(state, -2, "OnMessage");
        lua_newtable(state); lua_setfield(state, -2, "OnClose");
        return 1;
    }
};

ExecutorEnvironment::Impl* ExecutorEnvironment::Impl::gHookOwner = nullptr;

bool executorIsForwardedClosure(const void* function) noexcept
{
    return function != nullptr && function == gForwardClosureFunction;
}

bool executorHookedByHost(lua_State* state, const void* closure)
{
    Closure* cl = static_cast<Closure*>(const_cast<void*>(closure));
    if (!cl || !cl->isC || !gCHookTrampolineFunction || cl->c.f != gCHookTrampolineFunction)
        return false;
    if (!lua_checkstack(state, 2))
        return false;
    lua_getfield(state, LUA_REGISTRYINDEX, gHookTableKeyName);
    if (!lua_istable(state, -1))
    {
        lua_pop(state, 1);
        return false;
    }
    setclvalue(state, state->top, cl);
    state->top++;
    lua_rawget(state, -2);
    const bool host = lua_isfunction(state, -1)
        && custom_luau_hostclosure(static_cast<const Closure*>(lua_topointer(state, -1)));
    lua_pop(state, 2);
    return host;
}

ExecutorEnvironment::ExecutorEnvironment(
    lua_State* globalState,
    CompileCallback compile,
    bool unsafe,
    bool stepFromStart,
    std::string debuggerScript,
    bool sandbox,
    bool exposeToGuest)
    : impl_(std::make_unique<Impl>(globalState, compile, unsafe, stepFromStart))
{
    impl_->debugger = std::make_unique<Debugger>(globalState, std::move(compile));
    // xdebug.line_spoofing: on by default when --debugger attaches a setup
    // (the Debugger object exists for every --executor run)
    custom_luau_line_spoofing = stepFromStart;
    impl_->sandbox = sandbox;
    // --no-sandbox is what an operator reaches for when they want the debugger
    // to be able to write where they ask; before this it only froze globals and
    // left every file write confined, which read as "--no-sandbox does nothing".
    gWorkspaceUnconfined.store(!sandbox);
    impl_->exposeToGuest = exposeToGuest;
    // The executor surface is the debugger's alone when it is not exposed to
    // the guest, which is what makes real files safe to hand it.
    gDebuggerOwnsFileSurface.store(!exposeToGuest);
    if (!debuggerScript.empty())
        impl_->debugger->setInitialCallbackPath(std::move(debuggerScript));
}

ExecutorEnvironment::~ExecutorEnvironment() = default;

void ExecutorEnvironment::install()
{
    impl_->install();
}

void ExecutorEnvironment::setDebuggerCatching(bool enabled)
{
    if (impl_->debugger)
        impl_->debugger->setCatching(enabled);
}

void ExecutorEnvironment::pushExecutorGlobals(lua_State* state)
{
    impl_->pushExecutorGlobals(state);
}

void ExecutorEnvironment::publishToRenv(const char* name, int reference)
{
    impl_->publishToRenv(name, reference);
}
} // namespace roblox
