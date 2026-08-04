#include "ExecutorEnvironment.hpp"

#include "lua.h"
#include "lualib.h"

#include "lfunc.h"
#include "lgc.h"
#include "lstate.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <iomanip>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace roblox
{
namespace
{
template<typename... Args>
[[noreturn]] int raiseLuaError(lua_State* state, const char* format, Args&&... args)
{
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

struct ExecutorEnvironment::Impl
{
    lua_State* globalState = nullptr;
    CompileCallback compile;
    std::unordered_map<std::string, std::string> files;
    std::unordered_set<std::string> folders{std::string{}};
    std::unordered_set<const void*> invalidatedCacheEntries;
    std::mt19937_64 random{0x435553544f4d4c55ull};
    int robloxEnvironmentRef = LUA_NOREF;
    int threadIdentity = 2;
    double fpsCap = 0.0;
    std::string clipboard;
    std::string teleportQueue;

    Impl(lua_State* state, CompileCallback compiler)
        : globalState(state)
        , compile(std::move(compiler))
    {
    }

    ~Impl()
    {
        if (robloxEnvironmentRef != LUA_NOREF)
            lua_unref(globalState, robloxEnvironmentRef);
    }

    static Impl* owner(lua_State* state)
    {
        return static_cast<Impl*>(lua_tolightuserdata(state, lua_upvalueindex(1)));
    }

    void pushClosure(lua_State* state, lua_CFunction function, const char* debugName)
    {
        lua_pushlightuserdata(state, this);
        lua_pushcclosure(state, function, debugName, 1);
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
            pushClosure(globalState, function, "executor.compat");
            lua_setglobal(globalState, std::string(parts[0]).c_str());
            return;
        }

        const int parent = ensureParentTable(globalState, parts);
        const std::string leaf(parts.back());
        lua_getfield(globalState, parent, leaf.c_str());
        const bool missing = lua_isnil(globalState, -1);
        lua_pop(globalState, 1);
        if (replace || missing)
        {
            pushClosure(globalState, function, "executor.compat");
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

    void install()
    {
        createRobloxEnvironment();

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
        setFunction("iscclosure", &lIsCClosure);
        setFunction("islclosure", &lIsLClosure);
        setFunction("isexecutorclosure", &lIsExecutorClosure);
        setFunction("checkclosure", &lIsExecutorClosure);
        setFunction("isourclosure", &lIsExecutorClosure);
        setFunction("newcclosure", &lNewCClosure);
        setFunction("getrenv", &lGetRenv, true);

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
        setFunction("getscriptbytecode", &lGetScriptBytecode);
        setFunction("dumpstring", &lGetScriptBytecode);
        setFunction("getscripthash", &lGetScriptHash);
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

    static int lCloneFunction(lua_State* state)
    {
        if (!lua_isfunction(state, 1))
            return raiseLuaError(state, "clonefunction expects a function");
        if (lua_iscfunction(state, 1))
        {
            lua_pushvalue(state, 1);
            return 1;
        }
        lua_clonefunction(state, 1);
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

    static int lHookFunction(lua_State* state)
    {
        if (!lua_isfunction(state, 1) || !lua_isfunction(state, 2))
            return raiseLuaError(state, "hookfunction expects two functions");
        // Return a detached reference to the original. Replacing arbitrary VM
        // closures in-place is intentionally outside this safe emulator.
        if (lua_iscfunction(state, 1))
            lua_pushvalue(state, 1);
        else
            lua_clonefunction(state, 1);
        return 1;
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
        lua_getref(state, owner(state)->robloxEnvironmentRef);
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
        const std::string encoded = base64Encode(std::string_view(value, length));
        lua_pushlstring(state, encoded.data(), encoded.size());
        if (lua_isnoneornil(state, 3))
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
        Proto* proto = luaProto(state, 1);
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
        Proto* proto = luaProto(state, 1);
        lua_createtable(state, proto ? proto->sizek : 0, 0);
        if (!proto)
            return 1;
        for (int index = 0; index < proto->sizek; ++index)
        {
            pushTValue(state, &proto->k[index]);
            lua_rawseti(state, -2, index + 1);
        }
        return 1;
    }

    static int lDebugGetInfo(lua_State* state)
    {
        lua_Debug info{};
        bool ok = false;
        bool inputFunction = lua_isfunction(state, 1);
        if (inputFunction)
        {
            lua_pushvalue(state, 1);
            ok = lua_getinfo(state, -1, "slnua", &info) != 0;
            lua_pop(state, 1);
        }
        else
        {
            const int level = luaL_optinteger(state, 1, 1);
            ok = lua_getinfo(state, level, "slnua", &info) != 0;
        }
        if (!ok)
        {
            lua_pushnil(state);
            return 1;
        }

        lua_newtable(state);
        lua_pushstring(state, info.source ? info.source : ""); lua_setfield(state, -2, "source");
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
            lua_pushcfunction(state, &lNoop, "debug.info.function");
            lua_setfield(state, -2, "func");
        }
        return 1;
    }

    static int lDebugGetProto(lua_State* state)
    {
        Proto* parent = luaProto(state, 1);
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
        Proto* parent = luaProto(state, 1);
        lua_createtable(state, parent ? parent->sizep : 0, 0);
        if (!parent)
            return 1;
        for (int index = 0; index < parent->sizep; ++index)
        {
            pushProtoClosure(state, parent->p[index]);
            lua_rawseti(state, -2, index + 1);
        }
        return 1;
    }

    static int lDebugGetStack(lua_State* state)
    {
        const int level = luaL_checkinteger(state, 1);
        if (!lua_isnoneornil(state, 2))
        {
            const int index = luaL_checkinteger(state, 2);
            if (!lua_getlocal(state, level, index))
                lua_pushnil(state);
            return 1;
        }
        lua_newtable(state);
        for (int index = 1; index <= 255; ++index)
        {
            if (!lua_getlocal(state, level, index))
                break;
            lua_rawseti(state, -2, index);
        }
        return 1;
    }

    static int lDebugGetUpvalue(lua_State* state)
    {
        if (!lua_isfunction(state, 1))
            return raiseLuaError(state, "debug.getupvalue expects a function");
        const int index = luaL_checkinteger(state, 2);
        if (!lua_getupvalue(state, 1, index))
            lua_pushnil(state);
        return 1;
    }

    static int lDebugGetUpvalues(lua_State* state)
    {
        if (!lua_isfunction(state, 1))
            return raiseLuaError(state, "debug.getupvalues expects a function");
        lua_newtable(state);
        for (int index = 1; index <= 255; ++index)
        {
            if (!lua_getupvalue(state, 1, index))
                break;
            lua_rawseti(state, -2, index);
        }
        return 1;
    }

    static int lDebugSetConstant(lua_State* state)
    {
        Proto* proto = luaProto(state, 1);
        const int index = luaL_checkinteger(state, 2);
        if (!proto || index <= 0 || index > proto->sizek)
            return raiseLuaError(state, "constant index is out of range");
        TValue* value = state->base + 2;
        setobj(state, &proto->k[index - 1], value);
        luaC_barrier(state, proto, value);
        return 0;
    }

    static int lDebugSetStack(lua_State* state)
    {
        const int level = luaL_checkinteger(state, 1);
        const int index = luaL_checkinteger(state, 2);
        luaL_checkany(state, 3);
        lua_pushvalue(state, 3);
        (void)lua_setlocal(state, level, index);
        return 0;
    }

    static int lDebugSetUpvalue(lua_State* state)
    {
        if (!lua_isfunction(state, 1))
            return raiseLuaError(state, "debug.setupvalue expects a function");
        const int index = luaL_checkinteger(state, 2);
        luaL_checkany(state, 3);
        lua_pushvalue(state, 3);
        (void)lua_setupvalue(state, 1, index);
        return 0;
    }

    static int lReadFile(lua_State* state)
    {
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
        Impl* self = owner(state);
        const auto path = virtualPath(state, 1);
        if (!path)
            return raiseLuaError(state, "writefile path must stay inside the virtual executor filesystem");
        std::size_t length = 0;
        const char* value = luaL_checklstring(state, 2, &length);
        self->files[*path] = std::string(value, length);
        self->ensureVirtualParents(*path);
        return 0;
    }

    static int lAppendFile(lua_State* state)
    {
        Impl* self = owner(state);
        const auto path = virtualPath(state, 1);
        if (!path)
            return raiseLuaError(state, "appendfile path must stay inside the virtual executor filesystem");
        std::size_t length = 0;
        const char* value = luaL_checklstring(state, 2, &length);
        self->files[*path].append(value, length);
        self->ensureVirtualParents(*path);
        return 0;
    }

    static int lMakeFolder(lua_State* state)
    {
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
        const auto path = virtualPath(state, 1);
        lua_pushboolean(state, path && owner(state)->files.contains(*path));
        return 1;
    }

    static int lIsFolder(lua_State* state)
    {
        const auto path = virtualPath(state, 1);
        lua_pushboolean(state, path && owner(state)->folders.contains(*path));
        return 1;
    }

    static int lDeleteFile(lua_State* state)
    {
        const auto path = virtualPath(state, 1);
        if (path) owner(state)->files.erase(*path);
        return 0;
    }

    static int lDeleteFolder(lua_State* state)
    {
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

    static int lSetRawMetatable(lua_State* state)
    {
        if (!lua_istable(state, 2) && !lua_isnil(state, 2))
            return raiseLuaError(state, "setrawmetatable expects a table or nil metatable");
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
        lua_newtable(state);
        lua_pushinteger(state, 200); lua_setfield(state, -2, "StatusCode");
        lua_pushliteral(state, "OK"); lua_setfield(state, -2, "StatusMessage");
        lua_pushboolean(state, 1); lua_setfield(state, -2, "Success");
        lua_pushliteral(state, "{\"user-agent\":\"CustomLuau Offline UNC Emulator\"}");
        lua_setfield(state, -2, "Body");
        lua_newtable(state); lua_setfield(state, -2, "Headers");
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
        owner(state)->fpsCap = std::max(0.0, luaL_checknumber(state, 1));
        return 0;
    }

    static int lGetGc(lua_State* state)
    {
        lua_createtable(state, 1, 0);
        lua_pushvalue(state, LUA_GLOBALSINDEX);
        lua_rawseti(state, -2, 1);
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

    static bool pushScriptSource(lua_State* state, int index)
    {
        lua_getfield(state, index, "Source");
        return lua_isstring(state, -1);
    }

    static int lGetScriptBytecode(lua_State* state)
    {
        Impl* self = owner(state);
        if (!pushScriptSource(state, 1))
        {
            lua_pop(state, 1);
            lua_pushliteral(state, "");
            return 1;
        }
        std::size_t length = 0;
        const char* source = lua_tolstring(state, -1, &length);
        std::string bytecode;
        try
        {
            bytecode = self->compile(std::string_view(source, length));
        }
        catch (...)
        {
            bytecode.clear();
        }
        lua_pop(state, 1);
        lua_pushlstring(state, bytecode.data(), bytecode.size());
        return 1;
    }

    static int lGetScriptHash(lua_State* state)
    {
        if (!pushScriptSource(state, 1))
        {
            lua_pop(state, 1);
            lua_pushliteral(state, "0000000000000000");
            return 1;
        }
        std::size_t length = 0;
        const char* source = lua_tolstring(state, -1, &length);
        const std::uint64_t hash = stableHash(std::string_view(source, length));
        lua_pop(state, 1);
        std::ostringstream text;
        text << std::hex << std::setw(16) << std::setfill('0') << hash;
        const std::string value = text.str();
        lua_pushlstring(state, value.data(), value.size());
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

ExecutorEnvironment::ExecutorEnvironment(lua_State* globalState, CompileCallback compile)
    : impl_(std::make_unique<Impl>(globalState, std::move(compile)))
{
}

ExecutorEnvironment::~ExecutorEnvironment() = default;

void ExecutorEnvironment::install()
{
    impl_->install();
}
} // namespace roblox
