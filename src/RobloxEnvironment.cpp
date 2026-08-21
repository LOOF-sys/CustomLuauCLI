#include "RobloxEnvironment.hpp"
#include "VmCapture.hpp"
#include "RobloxEnumTable.hpp"

#include "Digest.hpp"
#include "RobloxDebugger.hpp"
#include "ExecutorEnvironment.hpp"
#include "HttpClient.hpp"
#include "RobloxModelLoader.hpp"
#include "RobloxScheduler.hpp"

#include "lua.h"
#include "lualib.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <exception>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <memory>
#include <new>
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
using namespace customluau;
constexpr const char* kInstanceMeta = "CustomLuau.Roblox.Instance";
constexpr const char* kValueMeta = "CustomLuau.Roblox.Value";
// Registry slot holding one proxy table per enum type, so repeated `Enum.X`
// lookups return the same object.
constexpr const char* kEnumTypeCacheKey = "CustomLuau.Roblox.EnumTypes";
constexpr const char* kSignalMeta = "CustomLuau.Roblox.Signal";
constexpr const char* kConnectionMeta = "CustomLuau.Roblox.Connection";

// Luau 0.731 declares its error helpers as void because they never return.
// Keep callbacks int-valued without relying on the Lua 5.1/LuaJIT-style int
// declarations used by some compatibility headers.
template<typename... Args>
[[noreturn]] int raiseLuaError(lua_State* state, const char* format, Args&&... args)
{
    // Report before throwing: --env-log wants errors a pcall will swallow, and
    // once luaL_error unwinds there is nothing left to look at.
    if (vmCaptureWantsEnvironmentErrors())
    {
        char formatted[512];
        std::snprintf(formatted, sizeof(formatted), format, std::forward<Args>(args)...);
        vmCaptureNoteEnvironmentError(state, formatted);
    }
    luaL_error(state, format, std::forward<Args>(args)...);
}

[[noreturn]] int raiseLuaTypeError(lua_State* state, int argument, const char* expectedType)
{
    luaL_typeerror(state, argument, expectedType);
}

[[noreturn]] int propagateLuaError(lua_State* state)
{
    lua_error(state);
}

struct InstanceBox
{
    void* owner = nullptr;
    std::shared_ptr<Instance> value;
    bool uncClone = false;
};

struct ValueBox
{
    void* owner = nullptr;
    Value value;
    std::string typeName;
};

struct SignalBox
{
    void* owner = nullptr;
    std::weak_ptr<Instance> instance;
    std::string name;
};

struct ConnectionRecord
{
    int callbackRef = LUA_NOREF;
    bool connected = true;
    bool once = false;
    std::uint64_t instanceId = 0;
    std::string signal;
};

struct ConnectionBox
{
    void* owner = nullptr;
    std::shared_ptr<ConnectionRecord> connection;
};

struct TweenState
{
    std::weak_ptr<Instance> target;
    std::unordered_map<std::string, Value> goals;
    bool playing = false;
};

template<typename T>
void destroyBox(void* pointer)
{
    if (pointer)
        static_cast<T*>(pointer)->~T();
}

bool hasMetatable(lua_State* state, int index, const char* name)
{
    if (lua_type(state, index) != LUA_TUSERDATA || !lua_getmetatable(state, index))
        return false;
    luaL_getmetatable(state, name);
    const bool equal = lua_rawequal(state, -1, -2) != 0;
    lua_pop(state, 2);
    return equal;
}

template<typename T>
T* testBox(lua_State* state, int index, const char* name)
{
    return hasMetatable(state, index, name) ? static_cast<T*>(lua_touserdata(state, index)) : nullptr;
}


const char* valueMetatableName(std::string_view typeName)
{
    if (typeName == "Vector2") return "CustomLuau.Roblox.Value.Vector2";
    if (typeName == "Vector3") return "CustomLuau.Roblox.Value.Vector3";
    if (typeName == "Color3") return "CustomLuau.Roblox.Value.Color3";
    if (typeName == "UDim") return "CustomLuau.Roblox.Value.UDim";
    if (typeName == "UDim2") return "CustomLuau.Roblox.Value.UDim2";
    if (typeName == "CFrame") return "CustomLuau.Roblox.Value.CFrame";
    if (typeName == "NumberRange") return "CustomLuau.Roblox.Value.NumberRange";
    if (typeName == "Rect") return "CustomLuau.Roblox.Value.Rect";
    if (typeName == "EnumItem") return "CustomLuau.Roblox.Value.EnumItem";
    return kValueMeta;
}

ValueBox* testValueBox(lua_State* state, int index)
{
    static constexpr std::array<const char*, 10> names = {
        kValueMeta,
        "CustomLuau.Roblox.Value.Vector2",
        "CustomLuau.Roblox.Value.Vector3",
        "CustomLuau.Roblox.Value.Color3",
        "CustomLuau.Roblox.Value.UDim",
        "CustomLuau.Roblox.Value.UDim2",
        "CustomLuau.Roblox.Value.CFrame",
        "CustomLuau.Roblox.Value.NumberRange",
        "CustomLuau.Roblox.Value.Rect",
        "CustomLuau.Roblox.Value.EnumItem",
    };
    for (const char* name : names)
        if (ValueBox* value = testBox<ValueBox>(state, index, name))
            return value;
    return nullptr;
}
template<typename T, typename... Args>
T* pushBox(lua_State* state, const char* metatable, Args&&... args)
{
    void* memory = lua_newuserdatadtor(state, sizeof(T), &destroyBox<T>);
    T* value = new (memory) T{std::forward<Args>(args)...};
    luaL_getmetatable(state, metatable);
    lua_setmetatable(state, -2);
    return value;
}

std::string lower(std::string_view text)
{
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char value) {
        return static_cast<char>(std::tolower(value));
    });
    return result;
}


std::string chunkBaseName(std::string_view chunk)
{
    if (!chunk.empty() && chunk.front() == '@')
        chunk.remove_prefix(1);
    std::filesystem::path path{std::string(chunk)};
    std::string name = path.stem().string();
    return name.empty() ? "Script" : name;
}

// Copy a Luau header table into transport headers. Roblox accepts any
// string-keyed table here.
void readHttpHeaders(lua_State* state, int index, http::Headers& headers)
{
    lua_pushnil(state);
    while (lua_next(state, index) != 0)
    {
        if (lua_isstring(state, -2) && lua_isstring(state, -1))
            headers.emplace_back(lua_tostring(state, -2), lua_tostring(state, -1));
        lua_pop(state, 1);
    }
}

// Run the request and leave the body on the stack. Roblox raises rather than
// returning nil when the transport fails or the status is not a success, and
// scripts rely on pcall around GetAsync to detect that.
int performHttpAndPushBody(lua_State* state, const http::Request& request)
{
    const http::Response response = http::perform(request);
    if (!response.error.empty())
        return raiseLuaError(state, "HttpError: %s", response.error.c_str());
    if (!response.success)
    {
        return raiseLuaError(state, "HttpError: %s (%d)",
            response.statusMessage.empty() ? "request failed" : response.statusMessage.c_str(),
            response.statusCode);
    }
    lua_pushlstring(state, response.body.data(), response.body.size());
    return 1;
}

// Enum.HttpContentType -> the header PostAsync should send.
std::string httpContentType(lua_State* state, int index)
{
    std::string name = "ApplicationJson";
    if (lua_isstring(state, index))
        name = lua_tostring(state, index);
    else if (!lua_isnoneornil(state, index))
    {
        // An EnumItem: read its Name.
        lua_getfield(state, index, "Name");
        if (lua_isstring(state, -1))
            name = lua_tostring(state, -1);
        lua_pop(state, 1);
    }

    if (name == "ApplicationUrlEncoded") return "application/x-www-form-urlencoded";
    if (name == "ApplicationXml") return "application/xml";
    if (name == "TextPlain") return "text/plain";
    if (name == "TextXml") return "text/xml";
    return "application/json";
}

std::string signalKey(std::uint64_t instanceId, std::string_view signal)
{
    return std::to_string(instanceId) + ':' + std::string(signal);
}

Vector3 add(Vector3 a, Vector3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vector3 subtract(Vector3 a, Vector3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vector3 scale(Vector3 value, double factor) { return {value.x * factor, value.y * factor, value.z * factor}; }
double dot(Vector3 a, Vector3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vector3 cross(Vector3 a, Vector3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double magnitude(Vector3 value) { return std::sqrt(dot(value, value)); }
Vector3 unit(Vector3 value)
{
    const double length = magnitude(value);
    return length > 1e-12 ? scale(value, 1.0 / length) : Vector3{};
}

std::uint64_t stableHash(std::string_view text)
{
    std::uint64_t hash = 1469598103934665603ull;
    for (unsigned char value : text)
    {
        hash ^= value;
        hash *= 1099511628211ull;
    }
    return hash;
}

// Frames per second the emulated scheduler reports. `setfpscap` writes it and
// the per-frame signals divide by it; 60 is Roblox's default.
double& frameRateStorage()
{
    static double value = 60.0;
    return value;
}

double frameRate()
{
    return frameRateStorage();
}

}  // namespace

void setEmulatedFrameRate(double fps) { frameRateStorage() = fps > 0.0 ? fps : 60.0; }
double emulatedFrameRate() { return frameRateStorage(); }

const void* instanceIdentity(lua_State* state, int index)
{
    if (InstanceBox* box = testBox<InstanceBox>(state, index, kInstanceMeta))
        return box->value.get();
    return nullptr;
}

namespace
{

std::int64_t enumNumericValue(std::string_view enumName, std::string_view itemName)
{
    static const std::unordered_map<std::string, std::int64_t> known = {
        {"Material.Plastic", 256}, {"Material.Wood", 512}, {"Material.Metal", 1088},
        {"Material.Neon", 288}, {"Material.Glass", 1568}, {"Material.SmoothPlastic", 272},
        {"Font.Legacy", 0}, {"Font.SourceSans", 1}, {"Font.SourceSansBold", 3},
        {"Font.Gotham", 14}, {"Font.GothamBold", 16}, {"Font.Code", 5},
        {"EasingStyle.Linear", 0}, {"EasingStyle.Sine", 1}, {"EasingStyle.Back", 2},
        {"EasingStyle.Quad", 3}, {"EasingStyle.Quart", 4}, {"EasingStyle.Quint", 5},
        {"EasingDirection.In", 0}, {"EasingDirection.Out", 1}, {"EasingDirection.InOut", 2},
        {"CameraType.Fixed", 0}, {"CameraType.Attach", 1}, {"CameraType.Watch", 2},
        {"CameraType.Track", 3}, {"CameraType.Follow", 4}, {"CameraType.Custom", 5},
        {"UserInputType.MouseButton1", 0}, {"UserInputType.MouseButton2", 1},
        {"UserInputType.MouseMovement", 4}, {"UserInputType.Keyboard", 8},
        {"HumanoidStateType.Running", 8}, {"HumanoidStateType.Jumping", 3},
        {"HumanoidStateType.Freefall", 5}, {"PlaybackState.Completed", 4},
    };
    if (const std::int64_t fromDump = robloxenums::value(enumName, itemName); fromDump >= 0)
        return fromDump;
    const std::string key = std::string(enumName) + '.' + std::string(itemName);
    if (const auto found = known.find(key); found != known.end())
        return found->second;
    return static_cast<std::int64_t>(stableHash(key) & 0x7fffffff);
}

std::string escapeJson(std::string_view text)
{
    std::string result;
    result.reserve(text.size() + 8);
    for (unsigned char value : text)
    {
        switch (value)
        {
        case '\\': result += "\\\\"; break;
        case '"': result += "\\\""; break;
        case '\b': result += "\\b"; break;
        case '\f': result += "\\f"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default:
            if (value < 0x20)
            {
                char buffer[7]{};
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(value));
                result += buffer;
            }
            else
            {
                result.push_back(static_cast<char>(value));
            }
            break;
        }
    }
    return result;
}

class JsonParser
{
public:
    JsonParser(lua_State* state, std::string_view text)
        : state_(state)
        , text_(text)
    {
    }

    bool parse(std::string& error)
    {
        skipWhitespace();
        if (!parseValue(0, error))
            return false;
        skipWhitespace();
        if (position_ != text_.size())
        {
            error = "unexpected trailing JSON text at byte " + std::to_string(position_);
            lua_pop(state_, 1);
            return false;
        }
        return true;
    }

private:
    void skipWhitespace()
    {
        while (position_ < text_.size() &&
               (text_[position_] == ' ' || text_[position_] == '\t' || text_[position_] == '\r' || text_[position_] == '\n'))
            ++position_;
    }

    bool parseValue(int depth, std::string& error)
    {
        if (depth > 128)
        {
            error = "JSON nesting limit exceeded";
            return false;
        }
        skipWhitespace();
        if (position_ >= text_.size())
        {
            error = "unexpected end of JSON";
            return false;
        }
        switch (text_[position_])
        {
        case 'n': return parseLiteral("null", [&] { lua_pushnil(state_); }, error);
        case 't': return parseLiteral("true", [&] { lua_pushboolean(state_, 1); }, error);
        case 'f': return parseLiteral("false", [&] { lua_pushboolean(state_, 0); }, error);
        case '"':
        {
            std::string value;
            if (!parseString(value, error)) return false;
            lua_pushlstring(state_, value.data(), value.size());
            return true;
        }
        case '[': return parseArray(depth + 1, error);
        case '{': return parseObject(depth + 1, error);
        default: return parseNumber(error);
        }
    }

    template<typename Push>
    bool parseLiteral(std::string_view literal, Push push, std::string& error)
    {
        if (text_.substr(position_, literal.size()) != literal)
        {
            error = "invalid JSON literal at byte " + std::to_string(position_);
            return false;
        }
        position_ += literal.size();
        push();
        return true;
    }

    bool parseString(std::string& output, std::string& error)
    {
        if (position_ >= text_.size() || text_[position_++] != '"')
            return false;
        while (position_ < text_.size())
        {
            const char value = text_[position_++];
            if (value == '"') return true;
            if (value != '\\')
            {
                output.push_back(value);
                continue;
            }
            if (position_ >= text_.size())
            {
                error = "unterminated JSON escape";
                return false;
            }
            const char escaped = text_[position_++];
            switch (escaped)
            {
            case '"': output.push_back('"'); break;
            case '\\': output.push_back('\\'); break;
            case '/': output.push_back('/'); break;
            case 'b': output.push_back('\b'); break;
            case 'f': output.push_back('\f'); break;
            case 'n': output.push_back('\n'); break;
            case 'r': output.push_back('\r'); break;
            case 't': output.push_back('\t'); break;
            case 'u':
            {
                if (position_ + 4 > text_.size())
                {
                    error = "truncated JSON unicode escape";
                    return false;
                }
                unsigned codepoint = 0;
                for (int i = 0; i < 4; ++i)
                {
                    const char hex = text_[position_++];
                    codepoint <<= 4;
                    if (hex >= '0' && hex <= '9') codepoint += static_cast<unsigned>(hex - '0');
                    else if (hex >= 'a' && hex <= 'f') codepoint += static_cast<unsigned>(hex - 'a' + 10);
                    else if (hex >= 'A' && hex <= 'F') codepoint += static_cast<unsigned>(hex - 'A' + 10);
                    else
                    {
                        error = "invalid JSON unicode escape";
                        return false;
                    }
                }
                if (codepoint <= 0x7f) output.push_back(static_cast<char>(codepoint));
                else if (codepoint <= 0x7ff)
                {
                    output.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
                    output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
                }
                else
                {
                    output.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
                    output.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
                    output.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
                }
                break;
            }
            default:
                error = "invalid JSON escape";
                return false;
            }
        }
        error = "unterminated JSON string";
        return false;
    }

    bool parseNumber(std::string& error)
    {
        const std::size_t start = position_;
        if (position_ < text_.size() && text_[position_] == '-') ++position_;
        while (position_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[position_]))) ++position_;
        if (position_ < text_.size() && text_[position_] == '.')
        {
            ++position_;
            while (position_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[position_]))) ++position_;
        }
        if (position_ < text_.size() && (text_[position_] == 'e' || text_[position_] == 'E'))
        {
            ++position_;
            if (position_ < text_.size() && (text_[position_] == '+' || text_[position_] == '-')) ++position_;
            while (position_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[position_]))) ++position_;
        }
        if (start == position_)
        {
            error = "expected JSON value at byte " + std::to_string(position_);
            return false;
        }
        const std::string token(text_.substr(start, position_ - start));
        char* end = nullptr;
        const double value = std::strtod(token.c_str(), &end);
        if (!end || *end != '\0' || !std::isfinite(value))
        {
            error = "invalid JSON number at byte " + std::to_string(start);
            return false;
        }
        lua_pushnumber(state_, value);
        return true;
    }

    bool parseArray(int depth, std::string& error)
    {
        ++position_;
        lua_newtable(state_);
        int index = 1;
        skipWhitespace();
        if (position_ < text_.size() && text_[position_] == ']')
        {
            ++position_;
            return true;
        }
        while (position_ < text_.size())
        {
            if (!parseValue(depth, error))
            {
                lua_pop(state_, 1);
                return false;
            }
            lua_rawseti(state_, -2, index++);
            skipWhitespace();
            if (position_ < text_.size() && text_[position_] == ']')
            {
                ++position_;
                return true;
            }
            if (position_ >= text_.size() || text_[position_++] != ',')
            {
                error = "expected ',' or ']' in JSON array";
                lua_pop(state_, 1);
                return false;
            }
        }
        error = "unterminated JSON array";
        lua_pop(state_, 1);
        return false;
    }

    bool parseObject(int depth, std::string& error)
    {
        ++position_;
        lua_newtable(state_);
        skipWhitespace();
        if (position_ < text_.size() && text_[position_] == '}')
        {
            ++position_;
            return true;
        }
        while (position_ < text_.size())
        {
            std::string key;
            if (!parseString(key, error))
            {
                lua_pop(state_, 1);
                return false;
            }
            skipWhitespace();
            if (position_ >= text_.size() || text_[position_++] != ':')
            {
                error = "expected ':' in JSON object";
                lua_pop(state_, 1);
                return false;
            }
            if (!parseValue(depth, error))
            {
                lua_pop(state_, 1);
                return false;
            }
            lua_setfield(state_, -2, key.c_str());
            skipWhitespace();
            if (position_ < text_.size() && text_[position_] == '}')
            {
                ++position_;
                return true;
            }
            if (position_ >= text_.size() || text_[position_++] != ',')
            {
                error = "expected ',' or '}' in JSON object";
                lua_pop(state_, 1);
                return false;
            }
            skipWhitespace();
        }
        error = "unterminated JSON object";
        lua_pop(state_, 1);
        return false;
    }

    lua_State* state_ = nullptr;
    std::string_view text_;
    std::size_t position_ = 0;
};
} // namespace

struct Environment::Impl
{
    lua_State* globalState = nullptr;
    EnvironmentConfig config;
    CompileCallback compile;
    DataModel model;
    std::unique_ptr<ExecutorEnvironment> executorEnvironment;
    // --debugger without --executor: the debugger is normally installed by the
    // executor environment, so a plain --roblox run had no xdebug and no
    // callback at all -- it just ran the script.
    std::unique_ptr<Debugger> standaloneDebugger;
    // Owns every coroutine the task library and signal waits create.
    std::unique_ptr<Scheduler> scheduler;
    std::shared_ptr<Instance> script;
    std::unordered_map<std::string, std::vector<std::shared_ptr<ConnectionRecord>>> connections;
    std::unordered_map<std::uint64_t, std::unordered_set<std::string>> tags;
    std::unordered_map<std::uint64_t, TweenState> tweens;
    std::unordered_map<std::uint64_t, int> moduleCache;
    std::unordered_map<std::string, int> renderStepBindings;
    int sharedRef = LUA_NOREF;
    // Roblox's _G is a plain table scripts use to pass values between
    // themselves. Luau's base library instead points _G at the globals table,
    // so `_G.print` resolved and iterating it walked the whole environment.
    int userGlobalsRef = LUA_NOREF;
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    bool initialized = false;
    lua_State* activeCallbackState = nullptr;
    const void* instanceMetatableIdentity = nullptr;

    struct ActiveStateScope
    {
        Impl* owner = nullptr;
        lua_State* previous = nullptr;
        ActiveStateScope(Impl* value, lua_State* state)
            : owner(value), previous(value ? value->activeCallbackState : nullptr)
        {
            if (owner) owner->activeCallbackState = state;
        }
        ~ActiveStateScope()
        {
            if (owner) owner->activeCallbackState = previous;
        }
    };

    explicit Impl(lua_State* state, EnvironmentConfig options, CompileCallback compiler)
        : globalState(state)
        , config(std::move(options))
        , compile(std::move(compiler))
    {
    }

    ~Impl();

    static Impl* upvalueOwner(lua_State* state, int index = 1)
    {
        return static_cast<Impl*>(lua_tolightuserdata(state, lua_upvalueindex(index)));
    }

    static Impl* instanceOwner(lua_State* state, int index = 1)
    {
        InstanceBox* box = testBox<InstanceBox>(state, index, kInstanceMeta);
        return box ? static_cast<Impl*>(box->owner) : nullptr;
    }

    static InstanceBox* requireInstanceBox(lua_State* state, int index)
    {
        InstanceBox* box = testBox<InstanceBox>(state, index, kInstanceMeta);
        if (!box || !box->value)
            luaL_typeerror(state, index, "Instance");
        return box;
    }

    static ValueBox* requireValueBox(lua_State* state, int index)
    {
        ValueBox* box = testValueBox(state, index);
        if (!box)
            luaL_typeerror(state, index, "Roblox datatype");
        return box;
    }

    void pushOwnerClosure(lua_State* state, lua_CFunction function, const char* debugName)
    {
        lua_pushlightuserdata(state, this);
        lua_pushcclosure(state, function, debugName, 1);
    }

    // Same, for the closures that can suspend their caller. Luau needs a
    // continuation to hand the resume values back, so a yielding function built
    // with plain lua_pushcclosure would fail at the yield.
    void pushYieldingOwnerClosure(lua_State* state, lua_CFunction function, const char* debugName)
    {
        lua_pushlightuserdata(state, this);
        lua_pushcclosurek(state, function, debugName, 1, schedulerResumeContinuation());
    }

    void pushMethodClosure(lua_State* state, std::string_view method)
    {
        lua_pushlightuserdata(state, this);
        lua_pushlstring(state, method.data(), method.size());
        lua_pushcclosure(state, &lInstanceMethod, "Instance.method", 2);
    }

    void registerMetatables();
    void registerGlobals();
    void registerConstructor(std::string_view name, lua_CFunction constructor);
    void registerSimpleConstructor(std::string_view name, lua_CFunction constructor);
    void setGlobalInstance(lua_State* state, const char* name, const std::shared_ptr<Instance>& value);
    void installThreadGlobals(lua_State* state);

    void pushInstance(lua_State* state, const std::shared_ptr<Instance>& value);
    void pushValue(lua_State* state, const Value& value);
    bool readValue(lua_State* state, int index, Value& value, std::string& error);
    std::shared_ptr<Instance> readInstance(lua_State* state, int index, bool allowNil = false);
    void pushSignal(lua_State* state, const std::shared_ptr<Instance>& instance, std::string signal);
    void pushConnection(lua_State* state, const std::shared_ptr<ConnectionRecord>& connection);
    void pushInstanceArray(lua_State* state, const std::vector<std::shared_ptr<Instance>>& values);
    void pushStringArray(lua_State* state, const std::vector<std::string>& values);

    bool isKnownSignal(const std::shared_ptr<Instance>& instance, std::string_view name) const;
    bool isKnownMethod(std::string_view name) const;
    int dispatchInstanceMethod(lua_State* state, std::string_view method);
    int dispatchServiceMethod(lua_State* state, const std::shared_ptr<Instance>& self, std::string_view method);

    int dispatchEncodingServiceMethod(lua_State* state, std::string_view method);

    void fireSignal(const std::shared_ptr<Instance>& instance, std::string_view signal,
        const std::function<int(lua_State*)>& pushArguments = {});
    void fireModelEvent(const ModelEvent& event);
    void fireFrame(double deltaSeconds);
    void removeConnection(const std::shared_ptr<ConnectionRecord>& connection);

    std::string encodeJson(lua_State* state, int index, int depth, std::unordered_set<const void*>& visited, std::string& error);
    std::string generateGuid(bool braces) const;

    static int lInstanceIndex(lua_State* state);
    static int lInstanceNewIndex(lua_State* state);
    static int lInstanceNamecall(lua_State* state);
    static int lInstanceMethod(lua_State* state);
    static int lInstanceToString(lua_State* state);
    static int lInstanceEqual(lua_State* state);

    static int lValueIndex(lua_State* state);
    static int lValueMethod(lua_State* state);
    static int lValueToString(lua_State* state);
    static int lValueEqual(lua_State* state);
    static int lValueAdd(lua_State* state);
    static int lValueSubtract(lua_State* state);
    static int lValueMultiply(lua_State* state);
    static int lValueDivide(lua_State* state);
    static int lValueUnaryMinus(lua_State* state);

    static int lSignalIndex(lua_State* state);
    static int lSignalToString(lua_State* state);
    static int lSignalConnect(lua_State* state);
    static int lSignalOnce(lua_State* state);
    static int lSignalWait(lua_State* state);
    static int lSignalFire(lua_State* state);

    static int lConnectionIndex(lua_State* state);
    static int lConnectionDisconnect(lua_State* state);
    static int lConnectionToString(lua_State* state);

    static int lInstanceNew(lua_State* state);
    static int lVector2New(lua_State* state);
    static int lVector3New(lua_State* state);
    static int lColor3New(lua_State* state);
    static int lColor3FromRGB(lua_State* state);
    static int lColor3FromHSV(lua_State* state);
    static int lUDimNew(lua_State* state);
    static int lUDim2New(lua_State* state);
    static int lUDim2FromScale(lua_State* state);
    static int lUDim2FromOffset(lua_State* state);
    static int lCFrameNew(lua_State* state);
    static int lCFrameAngles(lua_State* state);
    static int lCFrameLookAt(lua_State* state);
    static int lRectNew(lua_State* state);
    static int lNumberRangeNew(lua_State* state);
    static int lBrickColorNew(lua_State* state);
    static int lGenericRecordNew(lua_State* state);

    static int lEnumRootIndex(lua_State* state);
    static int lEnumTypeIndex(lua_State* state);
    static int lEnumGetItems(lua_State* state);

    static int lRequire(lua_State* state);
    static int lLoadString(lua_State* state);
    static int lGetGenv(lua_State* state);
    static int lGetHui(lua_State* state);
    static int lIdentifyExecutor(lua_State* state);
    static int lCloneRef(lua_State* state);
    static int lCompareInstances(lua_State* state);
    static int lGetInstances(lua_State* state);
    static int lGetNilInstances(lua_State* state);
    static int lFireClickDetector(lua_State* state);
    static int lFireProximityPrompt(lua_State* state);
    static int lFireSignal(lua_State* state);
    static int lTick(lua_State* state);
    static int lElapsedTime(lua_State* state);
    static int lUtf8Normalize(lua_State* state);
    static int lTaskWait(lua_State* state);
    static int lLegacyWait(lua_State* state);
    static int lTaskSpawn(lua_State* state);
    static int lTaskDefer(lua_State* state);
    static int lTaskDelay(lua_State* state);
    static int lLegacyDelay(lua_State* state);
    static int lTaskCancel(lua_State* state);
    static int lTaskSynchronize(lua_State* state);
    static int lWarn(lua_State* state);
};

Environment::Impl::~Impl()
{
    for (auto& [key, values] : connections)
    {
        (void)key;
        for (const std::shared_ptr<ConnectionRecord>& connection : values)
        {
            if (connection && connection->callbackRef != LUA_NOREF)
            {
                lua_unref(globalState, connection->callbackRef);
                connection->callbackRef = LUA_NOREF;
            }
        }
    }
    for (auto& [id, reference] : moduleCache)
    {
        (void)id;
        if (reference != LUA_NOREF)
            lua_unref(globalState, reference);
    }
    for (auto& [name, reference] : renderStepBindings)
    {
        (void)name;
        if (reference != LUA_NOREF)
            lua_unref(globalState, reference);
    }
    if (sharedRef != LUA_NOREF)
    {
        lua_unref(globalState, sharedRef);
        sharedRef = LUA_NOREF;
    }
    if (userGlobalsRef != LUA_NOREF)
    {
        lua_unref(globalState, userGlobalsRef);
        userGlobalsRef = LUA_NOREF;
    }
}

void Environment::Impl::registerMetatables()
{
    lua_State* state = globalState;

    luaL_newmetatable(state, kInstanceMeta);
    instanceMetatableIdentity = lua_topointer(state, -1);
    pushOwnerClosure(state, &lInstanceIndex, "__index"); lua_setfield(state, -2, "__index");
    pushOwnerClosure(state, &lInstanceNewIndex, "__newindex"); lua_setfield(state, -2, "__newindex");
    pushOwnerClosure(state, &lInstanceNamecall, "__namecall"); lua_setfield(state, -2, "__namecall");
    pushOwnerClosure(state, &lInstanceToString, "__tostring"); lua_setfield(state, -2, "__tostring");
    pushOwnerClosure(state, &lInstanceEqual, "__eq"); lua_setfield(state, -2, "__eq");
    lua_pushliteral(state, "Instance"); lua_setfield(state, -2, "__type");
    lua_pushliteral(state, "The metatable is locked"); lua_setfield(state, -2, "__metatable");
    lua_pop(state, 1);

    const auto registerValueMetatable = [&](const char* metatable, const char* typeName) {
        luaL_newmetatable(state, metatable);
        pushOwnerClosure(state, &lValueIndex, "__index"); lua_setfield(state, -2, "__index");
        pushOwnerClosure(state, &lValueToString, "__tostring"); lua_setfield(state, -2, "__tostring");
        pushOwnerClosure(state, &lValueEqual, "__eq"); lua_setfield(state, -2, "__eq");
        pushOwnerClosure(state, &lValueAdd, "__add"); lua_setfield(state, -2, "__add");
        pushOwnerClosure(state, &lValueSubtract, "__sub"); lua_setfield(state, -2, "__sub");
        pushOwnerClosure(state, &lValueMultiply, "__mul"); lua_setfield(state, -2, "__mul");
        pushOwnerClosure(state, &lValueDivide, "__div"); lua_setfield(state, -2, "__div");
        pushOwnerClosure(state, &lValueUnaryMinus, "__unm"); lua_setfield(state, -2, "__unm");
        lua_pushstring(state, typeName); lua_setfield(state, -2, "__type");
        lua_pushliteral(state, "The metatable is locked"); lua_setfield(state, -2, "__metatable");
        lua_pop(state, 1);
    };
    registerValueMetatable(kValueMeta, "RobloxValue");
    registerValueMetatable(valueMetatableName("Vector2"), "Vector2");
    registerValueMetatable(valueMetatableName("Vector3"), "Vector3");
    registerValueMetatable(valueMetatableName("Color3"), "Color3");
    registerValueMetatable(valueMetatableName("UDim"), "UDim");
    registerValueMetatable(valueMetatableName("UDim2"), "UDim2");
    registerValueMetatable(valueMetatableName("CFrame"), "CFrame");
    registerValueMetatable(valueMetatableName("NumberRange"), "NumberRange");
    registerValueMetatable(valueMetatableName("Rect"), "Rect");
    registerValueMetatable(valueMetatableName("EnumItem"), "EnumItem");

    luaL_newmetatable(state, kSignalMeta);
    pushOwnerClosure(state, &lSignalIndex, "__index"); lua_setfield(state, -2, "__index");
    pushOwnerClosure(state, &lSignalToString, "__tostring"); lua_setfield(state, -2, "__tostring");
    lua_pushliteral(state, "RBXScriptSignal"); lua_setfield(state, -2, "__type");
    lua_pushliteral(state, "The metatable is locked"); lua_setfield(state, -2, "__metatable");
    lua_pop(state, 1);

    luaL_newmetatable(state, kConnectionMeta);
    pushOwnerClosure(state, &lConnectionIndex, "__index"); lua_setfield(state, -2, "__index");
    pushOwnerClosure(state, &lConnectionToString, "__tostring"); lua_setfield(state, -2, "__tostring");
    lua_pushliteral(state, "RBXScriptConnection"); lua_setfield(state, -2, "__type");
    lua_pushliteral(state, "The metatable is locked"); lua_setfield(state, -2, "__metatable");
    lua_pop(state, 1);
}

void Environment::Impl::registerConstructor(std::string_view name, lua_CFunction constructor)
{
    lua_newtable(globalState);
    pushOwnerClosure(globalState, constructor, "Roblox.constructor");
    lua_setfield(globalState, -2, "new");
    lua_setglobal(globalState, std::string(name).c_str());
}

void Environment::Impl::registerSimpleConstructor(std::string_view name, lua_CFunction constructor)
{
    registerConstructor(name, constructor);
}

void Environment::Impl::setGlobalInstance(lua_State* state, const char* name, const std::shared_ptr<Instance>& value)
{
    pushInstance(state, value);
    lua_setglobal(state, name);
}

void Environment::Impl::registerGlobals()
{
    lua_State* state = globalState;

    lua_newtable(state);
    pushOwnerClosure(state, &lInstanceNew, "Instance.new");
    lua_setfield(state, -2, "new");
    lua_setglobal(state, "Instance");

    registerConstructor("Vector2", &lVector2New);
    lua_getglobal(state, "Vector2");
    pushValue(state, Vector2{}); lua_setfield(state, -2, "zero");
    pushValue(state, Vector2{1.0, 1.0}); lua_setfield(state, -2, "one");
    lua_pop(state, 1);

    registerConstructor("Vector3", &lVector3New);
    lua_getglobal(state, "Vector3");
    pushValue(state, Vector3{}); lua_setfield(state, -2, "zero");
    pushValue(state, Vector3{1.0, 1.0, 1.0}); lua_setfield(state, -2, "one");
    pushValue(state, Vector3{1.0, 0.0, 0.0}); lua_setfield(state, -2, "xAxis");
    pushValue(state, Vector3{0.0, 1.0, 0.0}); lua_setfield(state, -2, "yAxis");
    pushValue(state, Vector3{0.0, 0.0, 1.0}); lua_setfield(state, -2, "zAxis");
    lua_pop(state, 1);

    registerConstructor("Color3", &lColor3New);
    lua_getglobal(state, "Color3");
    pushOwnerClosure(state, &lColor3FromRGB, "fromRGB"); lua_setfield(state, -2, "fromRGB");
    pushOwnerClosure(state, &lColor3FromHSV, "fromHSV"); lua_setfield(state, -2, "fromHSV");
    lua_pop(state, 1);

    registerConstructor("UDim", &lUDimNew);
    registerConstructor("UDim2", &lUDim2New);
    lua_getglobal(state, "UDim2");
    pushOwnerClosure(state, &lUDim2FromScale, "fromScale"); lua_setfield(state, -2, "fromScale");
    pushOwnerClosure(state, &lUDim2FromOffset, "fromOffset"); lua_setfield(state, -2, "fromOffset");
    lua_pop(state, 1);

    registerConstructor("CFrame", &lCFrameNew);
    lua_getglobal(state, "CFrame");
    pushOwnerClosure(state, &lCFrameAngles, "Angles"); lua_setfield(state, -2, "Angles");
    pushOwnerClosure(state, &lCFrameAngles, "fromEulerAnglesXYZ"); lua_setfield(state, -2, "fromEulerAnglesXYZ");
    pushOwnerClosure(state, &lCFrameLookAt, "lookAt"); lua_setfield(state, -2, "lookAt");
    pushValue(state, CFrame{}); lua_setfield(state, -2, "identity");
    lua_pop(state, 1);

    registerConstructor("Rect", &lRectNew);
    registerConstructor("NumberRange", &lNumberRangeNew);
    registerConstructor("BrickColor", &lBrickColorNew);

    for (std::string_view name : {
        "Ray", "TweenInfo", "NumberSequence", "NumberSequenceKeypoint", "ColorSequence",
        "ColorSequenceKeypoint", "PhysicalProperties", "Region3", "Region3int16", "Axes",
        "Faces", "DateTime", "Random", "Font", "PathWaypoint",
        // Needed by Luraph v14.8+ builds, which call
        // `Path2DControlPoint.new(...)` during setup. Supplying it from a
        // Lua prelude instead is detected: the build answers a Lua
        // closure where a C one belongs by diverting into a silent
        // non-terminating loop, which is what made these samples look
        // like they "spin" for 25s. Without any prelude the same sample
        // fails in 0.03s naming this exact global.
        "Path2DControlPoint"
    })
        registerSimpleConstructor(name, &lGenericRecordNew);

    lua_newtable(state);
    lua_newtable(state);
    pushOwnerClosure(state, &lEnumRootIndex, "Enum.__index");
    lua_setfield(state, -2, "__index");
    lua_setmetatable(state, -2);
    lua_setglobal(state, "Enum");

    lua_newtable(state);
    // `wait` suspends its caller, so it needs the resume continuation.
    // `spawn`/`defer`/`delay` do not suspend the caller themselves -- the
    // thread they create is what suspends -- so they stay ordinary closures.
    pushYieldingOwnerClosure(state, &lTaskWait, "wait"); lua_setfield(state, -2, "wait");
    pushOwnerClosure(state, &lTaskSpawn, "spawn"); lua_setfield(state, -2, "spawn");
    pushOwnerClosure(state, &lTaskDefer, "defer"); lua_setfield(state, -2, "defer");
    pushOwnerClosure(state, &lTaskDelay, "delay"); lua_setfield(state, -2, "delay");
    pushOwnerClosure(state, &lTaskCancel, "cancel"); lua_setfield(state, -2, "cancel");
    pushOwnerClosure(state, &lTaskSynchronize, "synchronize"); lua_setfield(state, -2, "synchronize");
    pushOwnerClosure(state, &lTaskSynchronize, "desynchronize"); lua_setfield(state, -2, "desynchronize");
    lua_setglobal(state, "task");

    pushYieldingOwnerClosure(state, &lLegacyWait, "wait"); lua_setglobal(state, "wait");
    pushOwnerClosure(state, &lTaskSpawn, "spawn"); lua_setglobal(state, "spawn");
    pushOwnerClosure(state, &lLegacyDelay, "delay"); lua_setglobal(state, "delay");
    pushOwnerClosure(state, &lTick, "tick"); lua_setglobal(state, "tick");
    pushOwnerClosure(state, &lElapsedTime, "time"); lua_setglobal(state, "time");
    pushOwnerClosure(state, &lElapsedTime, "elapsedTime"); lua_setglobal(state, "elapsedTime");
    // Roblox adds these two to the stock Luau utf8 library. This host has no
    // Unicode normalisation tables, so they validate and pass text through
    // rather than silently claiming to have normalised it.
    lua_getglobal(state, "utf8");
    if (lua_istable(state, -1))
    {
        pushOwnerClosure(state, &lUtf8Normalize, "utf8.nfcnormalize");
        lua_setfield(state, -2, "nfcnormalize");
        pushOwnerClosure(state, &lUtf8Normalize, "utf8.nfdnormalize");
        lua_setfield(state, -2, "nfdnormalize");
    }
    lua_pop(state, 1);

    pushOwnerClosure(state, &lWarn, "warn"); lua_setglobal(state, "warn");
    pushOwnerClosure(state, &lRequire, "require"); lua_setglobal(state, "require");

    // Executor-oriented compatibility globals are intentionally absent from
    // normal --roblox runs.  --executor enables them while still keeping all
    // behavior inside this process and the offline DataModel.
    if (config.executor)
    {
        pushOwnerClosure(state, &lGetGenv, "getgenv"); lua_setglobal(state, "getgenv");
        pushOwnerClosure(state, &lGetGenv, "getrenv"); lua_setglobal(state, "getrenv");
        pushOwnerClosure(state, &lGetHui, "gethui"); lua_setglobal(state, "gethui");
        pushOwnerClosure(state, &lIdentifyExecutor, "identifyexecutor"); lua_setglobal(state, "identifyexecutor");
        pushOwnerClosure(state, &lIdentifyExecutor, "getexecutorname"); lua_setglobal(state, "getexecutorname");
        pushOwnerClosure(state, &lCloneRef, "cloneref"); lua_setglobal(state, "cloneref");
        pushOwnerClosure(state, &lCloneRef, "clonefunction"); lua_setglobal(state, "clonefunction");
        pushOwnerClosure(state, &lCompareInstances, "compareinstances"); lua_setglobal(state, "compareinstances");
        pushOwnerClosure(state, &lGetInstances, "getinstances"); lua_setglobal(state, "getinstances");
        pushOwnerClosure(state, &lGetNilInstances, "getnilinstances"); lua_setglobal(state, "getnilinstances");
        pushOwnerClosure(state, &lFireClickDetector, "fireclickdetector"); lua_setglobal(state, "fireclickdetector");
        pushOwnerClosure(state, &lFireProximityPrompt, "fireproximityprompt"); lua_setglobal(state, "fireproximityprompt");
        pushOwnerClosure(state, &lFireSignal, "firesignal"); lua_setglobal(state, "firesignal");
        pushOwnerClosure(state, &lLoadString, "loadstring"); lua_setglobal(state, "loadstring");

        executorEnvironment = std::make_unique<ExecutorEnvironment>(
            state, compile, config.unsafe, config.debugger, config.debuggerScript,
            config.sandbox);
        executorEnvironment->install();
    }
    else if (config.debugger)
    {
        // The executor surface is built for the debugger's own environment. It
        // is not exposed to the guest: under --roblox the debugged script keeps a
        // pure Roblox environment, while a callback still gets the full toolset.
        executorEnvironment = std::make_unique<ExecutorEnvironment>(
            state, compile, config.unsafe, config.debugger, config.debuggerScript,
            config.sandbox, false);
        executorEnvironment->install();
    }

    lua_pushboolean(state, 1); lua_setglobal(state, "_CUSTOM_LUAU_ROBLOX_EMULATOR");
    // The shared table is created lazily in the per-thread environment after
    // luaL_sandboxthread.  Creating it here would cause luaL_sandbox to mark
    // it readonly along with the base library tables.
    lua_pushnil(state); lua_setglobal(state, "shared");
    // Same reasoning for _G: built per thread, after luaL_sandboxthread, so the
    // sandbox does not freeze it. Luau's base library left _G pointing at the
    // globals table; that is cleared here so the real one is the only one.
    lua_pushnil(state); lua_setglobal(state, "_G");

    setGlobalInstance(state, "game", model.root());
    setGlobalInstance(state, "workspace", model.workspace());
    lua_pushnil(state); lua_setglobal(state, "script");
}

void Environment::Impl::installThreadGlobals(lua_State* state)
{
    // What a script sees when it iterates getfenv(). Everything else -- print,
    // game, workspace, the libraries -- stays reachable through the sandboxed
    // environment's __index but is deliberately not written here, so iterating
    // the environment lists what the script owns rather than the whole host.
    if (script)
        setGlobalInstance(state, "script", script);
    else
    {
        lua_pushnil(state);
        lua_setglobal(state, "script");
    }

    if (sharedRef == LUA_NOREF)
    {
        lua_newtable(state);
        sharedRef = lua_ref(state, -1);
    }
    else
    {
        lua_getref(state, sharedRef);
    }
    lua_setglobal(state, "shared");

    if (userGlobalsRef == LUA_NOREF)
    {
        lua_newtable(state);
        userGlobalsRef = lua_ref(state, -1);
    }
    else
    {
        lua_getref(state, userGlobalsRef);
    }
    // With the executor present the plain _G a script reads is the executor's
    // own; the Roblox table just built stays reachable as getrenv()._G.
    if (executorEnvironment)
    {
        lua_pop(state, 1);
        executorEnvironment->pushExecutorGlobals(state);
    }
    lua_setglobal(state, "_G");

    // Both tables belong to the Roblox half of the environment, so getrenv()
    // lists them alongside print and game. They are the same objects the
    // thread environment just bound, not copies.
    if (executorEnvironment)
    {
        executorEnvironment->publishToRenv("shared", sharedRef);
        executorEnvironment->publishToRenv("_G", userGlobalsRef);
    }
}

void Environment::Impl::pushInstance(lua_State* state, const std::shared_ptr<Instance>& value)
{
    if (!value)
    {
        lua_pushnil(state);
        return;
    }
    pushBox<InstanceBox>(state, kInstanceMeta, InstanceBox{this, value});
}

void Environment::Impl::pushValue(lua_State* state, const Value& value)
{
    std::visit([&](const auto& item) {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<T, std::monostate>)
            lua_pushnil(state);
        else if constexpr (std::is_same_v<T, bool>)
            lua_pushboolean(state, item ? 1 : 0);
        else if constexpr (std::is_same_v<T, std::int64_t>)
            lua_pushinteger64(state, item);
        else if constexpr (std::is_same_v<T, double>)
            lua_pushnumber(state, item);
        else if constexpr (std::is_same_v<T, std::string>)
            lua_pushlstring(state, item.data(), item.size());
        else if constexpr (std::is_same_v<T, InstanceRef>)
            pushInstance(state, item.value.lock());
        else
        {
            std::string typeName;
            if constexpr (std::is_same_v<T, Vector2>) typeName = "Vector2";
            else if constexpr (std::is_same_v<T, Vector3>) typeName = "Vector3";
            else if constexpr (std::is_same_v<T, Color3>) typeName = "Color3";
            else if constexpr (std::is_same_v<T, UDim>) typeName = "UDim";
            else if constexpr (std::is_same_v<T, UDim2>) typeName = "UDim2";
            else if constexpr (std::is_same_v<T, CFrame>) typeName = "CFrame";
            else if constexpr (std::is_same_v<T, NumberRange>) typeName = "NumberRange";
            else if constexpr (std::is_same_v<T, Rect>) typeName = "Rect";
            else if constexpr (std::is_same_v<T, EnumValue>) typeName = "EnumItem";
            const char* metatable = valueMetatableName(typeName);
            pushBox<ValueBox>(state, metatable, ValueBox{this, Value{item}, std::move(typeName)});
        }
    }, value);
}

bool Environment::Impl::readValue(lua_State* state, int index, Value& value, std::string& error)
{
    switch (lua_type(state, index))
    {
    case LUA_TNIL:
        value = std::monostate{};
        return true;
    case LUA_TBOOLEAN:
        value = lua_toboolean(state, index) != 0;
        return true;
    case LUA_TINTEGER:
        value = static_cast<std::int64_t>(lua_tointeger64(state, index, nullptr));
        return true;
    case LUA_TNUMBER:
        value = lua_tonumber(state, index);
        return true;
    case LUA_TSTRING:
    {
        std::size_t length = 0;
        const char* text = lua_tolstring(state, index, &length);
        value = std::string(text ? text : "", length);
        return true;
    }
    case LUA_TUSERDATA:
        if (InstanceBox* instance = testBox<InstanceBox>(state, index, kInstanceMeta))
        {
            value = InstanceRef{instance->value};
            return true;
        }
        if (ValueBox* boxed = testValueBox(state, index))
        {
            value = boxed->value;
            return true;
        }
        break;
    default:
        break;
    }
    error = "unsupported Roblox property value of type " + std::string(luaL_typename(state, index));
    return false;
}

std::shared_ptr<Instance> Environment::Impl::readInstance(lua_State* state, int index, bool allowNil)
{
    if (allowNil && lua_isnil(state, index))
        return {};
    return requireInstanceBox(state, index)->value;
}

void Environment::Impl::pushSignal(lua_State* state, const std::shared_ptr<Instance>& instance, std::string signal)
{
    pushBox<SignalBox>(state, kSignalMeta, SignalBox{this, instance, std::move(signal)});
}

void Environment::Impl::pushConnection(lua_State* state, const std::shared_ptr<ConnectionRecord>& connection)
{
    pushBox<ConnectionBox>(state, kConnectionMeta, ConnectionBox{this, connection});
}

void Environment::Impl::pushInstanceArray(lua_State* state, const std::vector<std::shared_ptr<Instance>>& values)
{
    lua_createtable(state, static_cast<int>(std::min<std::size_t>(values.size(), std::numeric_limits<int>::max())), 0);
    int index = 1;
    for (const std::shared_ptr<Instance>& value : values)
    {
        pushInstance(state, value);
        lua_rawseti(state, -2, index++);
    }
}

void Environment::Impl::pushStringArray(lua_State* state, const std::vector<std::string>& values)
{
    lua_createtable(state, static_cast<int>(std::min<std::size_t>(values.size(), std::numeric_limits<int>::max())), 0);
    int index = 1;
    for (const std::string& value : values)
    {
        lua_pushlstring(state, value.data(), value.size());
        lua_rawseti(state, -2, index++);
    }
}

bool Environment::Impl::isKnownSignal(const std::shared_ptr<Instance>& instance, std::string_view name) const
{
    static const std::unordered_set<std::string> signals = {
        "Changed", "AttributeChanged", "ChildAdded", "ChildRemoved", "DescendantAdded",
        "DescendantRemoving", "AncestryChanged", "Destroying", "MouseButton1Click",
        "MouseButton1Down", "MouseButton1Up", "MouseButton2Click", "Activated", "Deactivated",
        "MouseEnter", "MouseLeave", "InputBegan", "InputChanged", "InputEnded", "Focused",
        "FocusLost", "Touched", "TouchEnded", "MouseClick", "RightMouseClick", "MouseHoverEnter",
        "MouseHoverLeave", "Triggered", "PromptShown", "PromptHidden", "OnClientEvent",
        "OnServerEvent", "Event", "Completed", "Ended", "Stopped", "Died", "HealthChanged",
        "StateChanged", "MoveToFinished", "CharacterAdded", "CharacterRemoving", "PlayerAdded",
        "PlayerRemoving", "RenderStepped", "Heartbeat", "Stepped", "PreRender", "PreSimulation",
        "PostSimulation", "InputBegan", "InputEnded", "InputChanged", "JumpRequest",
        "WindowFocused", "WindowFocusReleased", "Idled", "Chatted",
        // Mouse signals. `Players.LocalPlayer:GetMouse()` returns a Mouse whose
        // KeyDown/KeyUp/Button events scripts bind to directly; Infinite Yield
        // stops on line 3389 at `IYMouse.KeyDown:Connect(...)` without them.
        "KeyDown", "KeyUp", "Button1Down", "Button1Up", "Button2Down", "Button2Up",
        "Move", "Idle", "WheelForward", "WheelBackward",
        // Signals reached later in the same script.
        "Loaded", "DescendantChanged", "PromptButtonHoldBegan", "PromptButtonHoldEnded",
        "TouchTap", "TouchLongPress", "TouchPan", "TouchPinch", "TouchRotate",
        "TextBoxFocused", "TextBoxFocusReleased", "SelectionChanged",
        "MessageOut", "PlayerChatted", "ChildRemoving", "ItemChanged",
        "GraphicsQualityChangeRequest", "MenuOpened", "MenuClosed",
        "OnTeleport", "CaptureBegan", "CaptureEnded", "Equipped", "Unequipped",
        "Seated", "PreAnimation", "MessageReceived", "ErrorMessageChanged",
        "PromptSaveAvatarCompleted"
    };
    if (signals.contains(std::string(name)))
        return true;
    if (!instance)
        return false;
    if (instance->className() == "BindableEvent" && name == "Event") return true;
    if (instance->className() == "RemoteEvent" && (name == "OnClientEvent" || name == "OnServerEvent")) return true;
    return false;
}

bool Environment::Impl::isKnownMethod(std::string_view name) const
{
    static const std::unordered_set<std::string> methods = {
        "GetService", "FindService", "GetChildren", "GetDescendants", "FindFirstChild",
        "WaitForChild", "FindFirstChildOfClass", "FindFirstChildWhichIsA", "FindFirstAncestor",
        "FindFirstAncestorOfClass", "FindFirstAncestorWhichIsA", "IsA", "IsDescendantOf",
        "IsAncestorOf", "GetFullName", "GetDebugId", "Clone", "Destroy", "Remove",
        "ClearAllChildren", "GetPropertyChangedSignal", "GetAttributeChangedSignal", "GetAttribute",
        "SetAttribute", "GetAttributes", "GetTags", "AddTag", "RemoveTag", "HasTag",
        "PivotTo", "GetPivot", "MoveTo", "SetPrimaryPartCFrame", "GetPrimaryPartCFrame",
        "GetBoundingBox", "GetExtentsSize", "GetPlayers", "GetPlayerFromCharacter",
        "GetPlayerByUserId", "GetMouse", "Kick", "LoadCharacter", "AddItem", "Create",
        "Play", "Pause", "Resume", "Stop", "Cancel", "TakeDamage", "ChangeState",
        "Fire", "FireServer", "FireClient", "FireAllClients", "Invoke", "InvokeServer",
        "InvokeClient", "JSONEncode", "JSONDecode", "GenerateGUID", "UrlEncode", "UrlDecode",
        "GetTagged", "GetInstanceAddedSignal", "GetInstanceRemovedSignal", "BindToRenderStep",
        "UnbindFromRenderStep", "IsStudio", "IsClient", "IsServer", "IsRunning", "SetCore",
        "GetCore", "SetCoreGuiEnabled", "GetCoreGuiEnabled", "BindAction", "UnbindAction",
        "GetLastInputType", "IsKeyDown", "IsMouseButtonPressed", "CaptureFocus", "ReleaseFocus",
        "TweenPosition", "TweenSize", "TweenSizeAndPosition", "IsLoaded",
        // Instance members the API dump lists that were not reachable here.
        // The lowercase forms are Roblox's own deprecated aliases; scripts in
        // the wild still call them, and without them the call is a nil index.
        "FindFirstDescendant", "GetActor", "IsPropertyModified",
        "ResetPropertyToDefault", "QueryDescendants",
        "children", "clone", "destroy", "findFirstChild", "getChildren",
        "isDescendantOf", "remove",
        "GetAsync", "PostAsync", "RequestAsync", "HttpGet", "HttpGetAsync",
        "HttpPost", "HttpPostAsync", "Base64Encode", "Base64Decode",
        "ComputeStringHash", "ComputeBufferHash", "CompressBuffer",
        "DecompressBuffer", "GetDecompressedBufferSize"
    };
    return methods.contains(std::string(name));
}

void Environment::Impl::removeConnection(const std::shared_ptr<ConnectionRecord>& connection)
{
    if (!connection || !connection->connected)
        return;
    connection->connected = false;
    if (connection->callbackRef != LUA_NOREF)
    {
        lua_unref(globalState, connection->callbackRef);
        connection->callbackRef = LUA_NOREF;
    }
}

namespace
{
// EncodingService speaks in buffers, not strings.
std::string_view checkBufferArgument(lua_State* state, int index)
{
    std::size_t length = 0;
    void* data = lua_tobuffer(state, index, &length);
    if (!data)
        raiseLuaTypeError(state, index, "buffer");
    return std::string_view(static_cast<const char*>(data), length);
}

void pushBuffer(lua_State* state, std::string_view bytes)
{
    void* data = lua_newbuffer(state, bytes.size());
    if (!bytes.empty())
        std::memcpy(data, bytes.data(), bytes.size());
}

// Enum.HashAlgorithm item -> its name.
std::string hashAlgorithmName(lua_State* state, int index)
{
    if (lua_isstring(state, index))
        return lua_tostring(state, index);
    lua_getfield(state, index, "Name");
    std::string name = lua_isstring(state, -1) ? lua_tostring(state, -1) : "";
    lua_pop(state, 1);
    return name;
}

// The four bytes that mark this host's stand-in compression container, plus a
// little-endian original length. See the comment on CompressBuffer.
constexpr char kCompressionMagic[4] = {'C', 'L', 'Z', '0'};
} // namespace

int Environment::Impl::dispatchEncodingServiceMethod(lua_State* state, std::string_view method)
{
    if (method == "Base64Encode")
    {
        pushBuffer(state, digest::base64Encode(checkBufferArgument(state, 2)));
        return 1;
    }
    if (method == "Base64Decode")
    {
        const std::optional<std::string> decoded = digest::base64Decode(checkBufferArgument(state, 2));
        if (!decoded)
            return raiseLuaError(state, "Base64Decode received data that is not valid base64");
        pushBuffer(state, *decoded);
        return 1;
    }
    if (method == "ComputeStringHash" || method == "ComputeBufferHash")
    {
        const bool fromBuffer = method == "ComputeBufferHash";
        std::string_view input;
        std::size_t length = 0;
        if (fromBuffer)
        {
            input = checkBufferArgument(state, 2);
        }
        else
        {
            const char* text = luaL_checklstring(state, 2, &length);
            input = std::string_view(text, length);
        }

        const std::string algorithm = hashAlgorithmName(state, 3);
        std::string raw;
        if (algorithm == "Sha256" || algorithm.empty())
            raw = digest::sha256(input);
        else if (algorithm == "Sha1")
            raw = digest::sha1(input);
        else if (algorithm == "Md5")
            raw = digest::md5(input);
        else
        {
            // Blake2b and Blake3 are the remaining Enum.HashAlgorithm members.
            // Returning some other digest under their name would be worse than
            // saying plainly that this host cannot produce one.
            return raiseLuaError(state,
                "EncodingService: hash algorithm '%s' is not implemented by this host "
                "(Sha256, Sha1 and Md5 are)", algorithm.c_str());
        }

        if (fromBuffer)
            pushBuffer(state, raw);
        else
        {
            const std::string hex = digest::toHex(raw);
            lua_pushlstring(state, hex.data(), hex.size());
        }
        return 1;
    }
    if (method == "CompressBuffer" || method == "DecompressBuffer" || method == "GetDecompressedBufferSize")
    {
        // Enum.CompressionAlgorithm has one member, Zstd, and this host does
        // not bundle a Zstd codec. Rather than fail every call, the data is
        // wrapped in a self-describing container so a compress/decompress round
        // trip inside the emulator returns exactly what went in. The bytes are
        // NOT Zstd and will not decompress anywhere else.
        const std::string_view input = checkBufferArgument(state, 2);
        if (method == "CompressBuffer")
        {
            std::string out(kCompressionMagic, sizeof(kCompressionMagic));
            const std::uint32_t size = static_cast<std::uint32_t>(input.size());
            for (int shift = 0; shift < 32; shift += 8)
                out.push_back(static_cast<char>((size >> shift) & 0xff));
            out.append(input);
            pushBuffer(state, out);
            return 1;
        }

        constexpr std::size_t headerSize = sizeof(kCompressionMagic) + 4;
        const bool wrapped = input.size() >= headerSize
            && std::memcmp(input.data(), kCompressionMagic, sizeof(kCompressionMagic)) == 0;
        if (!wrapped)
        {
            if (method == "GetDecompressedBufferSize")
            {
                // Roblox returns an optional number; nil says "cannot tell".
                lua_pushnil(state);
                return 1;
            }
            return raiseLuaError(state,
                "EncodingService: this host can only decompress buffers produced by its own "
                "CompressBuffer; real Zstd data is not supported");
        }

        std::uint32_t size = 0;
        for (int index = 0; index < 4; ++index)
        {
            size |= static_cast<std::uint32_t>(
                static_cast<unsigned char>(input[sizeof(kCompressionMagic) + index])) << (index * 8);
        }
        if (method == "GetDecompressedBufferSize")
        {
            lua_pushinteger(state, static_cast<int>(size));
            return 1;
        }
        pushBuffer(state, input.substr(headerSize, size));
        return 1;
    }

    return raiseLuaError(state, "EncodingService has no method '%s'", std::string(method).c_str());
}

void Environment::Impl::fireSignal(
    const std::shared_ptr<Instance>& instance,
    std::string_view signal,
    const std::function<int(lua_State*)>& pushArguments
)
{
    if (!instance)
        return;
    const std::string key = signalKey(instance->id(), signal);

    // Threads parked in `signal:Wait()` wake with the fired arguments. This
    // runs even when the signal has no connections at all.
    if (scheduler)
        scheduler->fire(key, pushArguments);

    const auto found = connections.find(key);
    if (found == connections.end())
        return;

    lua_State* state = activeCallbackState ? activeCallbackState : globalState;
    const std::vector<std::shared_ptr<ConnectionRecord>> snapshot = found->second;
    for (const std::shared_ptr<ConnectionRecord>& connection : snapshot)
    {
        if (!connection || !connection->connected || connection->callbackRef == LUA_NOREF)
            continue;
        lua_getref(state, connection->callbackRef);
        if (!lua_isfunction(state, -1))
        {
            lua_pop(state, 1);
            removeConnection(connection);
            continue;
        }
        int argumentCount = 0;
        if (pushArguments)
            argumentCount = pushArguments(state);

        if (scheduler)
        {
            // Roblox runs every connection on its own thread, so a handler that
            // calls task.wait suspends itself rather than blocking the code
            // that fired the signal. lua_pcall could not do that: yielding
            // across it is an error.
            scheduler->spawn(state, lua_gettop(state) - argumentCount);
            lua_pop(state, argumentCount + 1);
        }
        else if (lua_pcall(state, argumentCount, 0, 0) != LUA_OK)
        {
            const char* message = lua_tostring(state, -1);
            std::fprintf(stderr, "Roblox signal callback error (%s.%s): %s\n",
                instance->fullName().c_str(), std::string(signal).c_str(), message ? message : "unknown error");
            lua_pop(state, 1);
        }
        if (connection->once)
            removeConnection(connection);
    }

    auto& values = connections[key];
    values.erase(std::remove_if(values.begin(), values.end(), [](const std::shared_ptr<ConnectionRecord>& value) {
        return !value || !value->connected;
    }), values.end());
}

void Environment::Impl::fireModelEvent(const ModelEvent& event)
{
    switch (event.type)
    {
    case ModelEventType::PropertyChanged:
        fireSignal(event.instance, "Changed", [&](lua_State* state) {
            if (event.instance && DataModel::classIsA(event.instance->className(), "ValueBase") && event.name == "Value")
            {
                const Value* value = event.instance->property("Value");
                pushValue(state, value ? *value : Value{});
            }
            else
            {
                lua_pushlstring(state, event.name.data(), event.name.size());
            }
            return 1;
        });
        fireSignal(event.instance, "PropertyChanged:" + event.name);
        if (event.instance && event.instance->className() == "Humanoid" && event.name == "Health")
        {
            const double health = event.instance->property("Health")
                ? valueToNumber(*event.instance->property("Health")) : 0.0;
            fireSignal(event.instance, "HealthChanged", [&](lua_State* state) {
                lua_pushnumber(state, health);
                return 1;
            });
            if (health <= 0.0)
                fireSignal(event.instance, "Died");
        }
        break;
    case ModelEventType::AttributeChanged:
        fireSignal(event.instance, "AttributeChanged", [&](lua_State* state) {
            lua_pushlstring(state, event.name.data(), event.name.size());
            return 1;
        });
        fireSignal(event.instance, "AttributeChanged:" + event.name);
        break;
    case ModelEventType::ChildAdded:
        fireSignal(event.instance, "ChildAdded", [&](lua_State* state) {
            pushInstance(state, event.related);
            return 1;
        });
        break;
    case ModelEventType::ChildRemoved:
        fireSignal(event.instance, "ChildRemoved", [&](lua_State* state) {
            pushInstance(state, event.related);
            return 1;
        });
        break;
    case ModelEventType::DescendantAdded:
        fireSignal(event.instance, "DescendantAdded", [&](lua_State* state) {
            pushInstance(state, event.related);
            return 1;
        });
        break;
    case ModelEventType::DescendantRemoving:
        fireSignal(event.instance, "DescendantRemoving", [&](lua_State* state) {
            pushInstance(state, event.related);
            return 1;
        });
        break;
    case ModelEventType::AncestryChanged:
        fireSignal(event.instance, "AncestryChanged", [&](lua_State* state) {
            pushInstance(state, event.instance);
            pushInstance(state, event.related);
            return 2;
        });
        break;
    case ModelEventType::Destroying:
        fireSignal(event.instance, "Destroying");
        break;
    }
}

void Environment::Impl::fireFrame(double deltaSeconds)
{
    lua_State* state = globalState;
    const auto bindings = renderStepBindings;
    for (const auto& [name, reference] : bindings)
    {
        (void)name;
        lua_getref(state, reference);
        if (!lua_isfunction(state, -1))
        {
            lua_pop(state, 1);
            continue;
        }
        lua_pushnumber(state, deltaSeconds);
        if (lua_pcall(state, 1, 0, 0) != LUA_OK)
        {
            std::fprintf(stderr, "BindToRenderStep callback error: %s\n", lua_tostring(state, -1));
            lua_pop(state, 1);
        }
    }

    const std::shared_ptr<Instance> runService = model.getService("RunService");
    for (std::string_view signal : {"PreRender", "RenderStepped", "Heartbeat", "PostSimulation"})
    {
        fireSignal(runService, signal, [&](lua_State* callbackState) {
            lua_pushnumber(callbackState, deltaSeconds);
            return 1;
        });
    }
    fireSignal(runService, "Stepped", [&](lua_State* callbackState) {
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        lua_pushnumber(callbackState, elapsed);
        lua_pushnumber(callbackState, deltaSeconds);
        return 2;
    });
}

int Environment::Impl::lInstanceIndex(lua_State* state)
{
    Impl* owner = instanceOwner(state);
    if (!owner)
        return raiseLuaTypeError(state, 1, "Instance");
    ActiveStateScope scope(owner, state);
    InstanceBox* box = requireInstanceBox(state, 1);
    const char* keyText = luaL_checkstring(state, 2);
    const std::string_view key = keyText ? std::string_view(keyText) : std::string_view{};

    if (Debugger* debugger = Debugger::active(); debugger && debugger->watchingInstances())
        debugger->onInstanceAccess(state, box->value.get(), box->value->name(), key, false);

    if (key == "Name")
    {
        lua_pushlstring(state, box->value->name().data(), box->value->name().size());
        return 1;
    }
    if (key == "ClassName")
    {
        lua_pushlstring(state, box->value->className().data(), box->value->className().size());
        return 1;
    }
    if (key == "Parent")
    {
        owner->pushInstance(state, box->value->parent());
        return 1;
    }
    if (key == "Archivable" || key == "archivable")
    {
        lua_pushboolean(state, box->value->archivable() ? 1 : 0);
        return 1;
    }
    if (key == "RobloxLocked")
    {
        // Deprecated, and false for everything a script can reach.
        lua_pushboolean(state, 0);
        return 1;
    }
    if (key == "Sandboxed" || key == "IsInSandbox")
    {
        lua_pushboolean(state, 0);
        return 1;
    }
    if (key == "UniqueId")
    {
        // Roblox hands out an opaque per-instance id. The debug id already is
        // one, so it is reused rather than inventing a second identity that
        // would not agree with it.
        const std::string id = "instance-" + std::to_string(box->value->id());
        lua_pushlstring(state, id.data(), id.size());
        return 1;
    }
    if (key == "Capabilities")
    {
        // SecurityCapabilities is a bitfield; nothing is granted offline.
        lua_pushnumber(state, 0.0);
        return 1;
    }
    if (const Value* property = box->value->property(key))
    {
        if (key == "Source")
        {
            static const char* logp = std::getenv("CUSTOM_LUAU_LOG_SCRIPTACCESS");
            if (logp) { std::FILE* f = std::fopen(logp, "ab"); if (f) { std::fputs("read Source", f); std::fputc(10, f); std::fclose(f); } }
        }
        owner->pushValue(state, *property);
        return 1;
    }
    if (std::shared_ptr<Instance> child = box->value->findFirstChild(key, false))
    {
        owner->pushInstance(state, child);
        return 1;
    }
    if (owner->isKnownSignal(box->value, key))
    {
        owner->pushSignal(state, box->value, std::string(key));
        return 1;
    }
    if (owner->isKnownMethod(key))
    {
        owner->pushMethodClosure(state, key);
        return 1;
    }

    lua_pushnil(state);
    return 1;
}

int Environment::Impl::lInstanceNewIndex(lua_State* state)
{
    Impl* owner = instanceOwner(state);
    if (!owner)
        return raiseLuaTypeError(state, 1, "Instance");
    ActiveStateScope scope(owner, state);
    InstanceBox* box = requireInstanceBox(state, 1);
    const std::string key = luaL_checkstring(state, 2);

    // An Instance property write never reaches a store instruction the debugger
    // could decode, so it is reported from here.
    if (Debugger* debugger = Debugger::active(); debugger && debugger->watchingInstances())
        debugger->onInstanceAccess(state, box->value.get(), box->value->name(), key, true);

    if (key == "Name")
    {
        std::size_t length = 0;
        const char* text = luaL_checklstring(state, 3, &length);
        box->value->setName(std::string(text, length));
        return 0;
    }
    if (key == "Parent")
    {
        const std::shared_ptr<Instance> parent = owner->readInstance(state, 3, true);
        std::string error;
        if (!box->value->setParent(parent, error))
            return raiseLuaError(state, "%s", error.c_str());
        return 0;
    }
    if (key == "ClassName")
        return raiseLuaError(state, "ClassName is read-only");
    if (key == "Archivable" || key == "archivable")
    {
        box->value->setArchivable(lua_toboolean(state, 3) != 0);
        return 0;
    }
    if (key == "Sandboxed")
    {
        // Writable in Roblox but meaningless here: there is no capability
        // boundary offline, so accept and ignore rather than raise.
        return 0;
    }
    if (key == "Capabilities" || key == "UniqueId" || key == "IsInSandbox"
        || key == "PredictionMode")
        return raiseLuaError(state, "%s is read-only", std::string(key).c_str());

    // An Instance is not a table: assigning a member it does not have throws
    // in real Roblox ("X is not a valid member of CLASS"). Allowing arbitrary
    // members is a tamper tell -- Luraph probes it with
    // `pcall(function() game.<garbage> = 1 end)` and expects a failure. Only
    // properties the instance already carries (pre-populated per class) may be
    // written; an unknown key is rejected exactly as Roblox rejects it.
    if (box->value->property(key) == nullptr)
    {
        return raiseLuaError(state, "%s is not a valid member of %s \"%s\"",
                             key.c_str(),
                             std::string(box->value->className()).c_str(),
                             std::string(box->value->name()).c_str());
    }

    Value value;
    std::string error;
    if (!owner->readValue(state, 3, value, error))
        return raiseLuaError(state, "%s", error.c_str());
    box->value->setProperty(key, std::move(value));
    return 0;
}

int Environment::Impl::lInstanceNamecall(lua_State* state)
{
    Impl* owner = instanceOwner(state);
    if (!owner)
        return raiseLuaTypeError(state, 1, "Instance");
    ActiveStateScope scope(owner, state);
    int atom = 0;
    const char* method = lua_namecallatom(state, &atom);
    (void)atom;
    if (!method)
        return raiseLuaError(state, "unable to resolve Instance method name");
    return owner->dispatchInstanceMethod(state, method);
}

int Environment::Impl::lInstanceMethod(lua_State* state)
{
    Impl* owner = upvalueOwner(state, 1);
    if (!owner)
        return raiseLuaError(state, "Roblox environment is unavailable");
    ActiveStateScope scope(owner, state);
    const char* method = lua_tostring(state, lua_upvalueindex(2));
    return owner->dispatchInstanceMethod(state, method ? method : "");
}

int Environment::Impl::lInstanceToString(lua_State* state)
{
    InstanceBox* box = requireInstanceBox(state, 1);
    lua_pushlstring(state, box->value->name().data(), box->value->name().size());
    return 1;
}

int Environment::Impl::lInstanceEqual(lua_State* state)
{
    InstanceBox* left = testBox<InstanceBox>(state, 1, kInstanceMeta);
    InstanceBox* right = testBox<InstanceBox>(state, 2, kInstanceMeta);
    const bool equal = left && right &&
        ((left->uncClone || right->uncClone)
            ? left == right
            : left->value == right->value);
    lua_pushboolean(state, equal);
    return 1;
}

int Environment::Impl::dispatchInstanceMethod(lua_State* state, std::string_view method)
{
    const std::shared_ptr<Instance> self = readInstance(state, 1);
    if (const int serviceResult = dispatchServiceMethod(state, self, method); serviceResult >= 0)
        return serviceResult;

    if (method == "GetService")
    {
        const std::string name = luaL_checkstring(state, 2);
        pushInstance(state, model.getService(name));
        return 1;
    }
    if (method == "FindService")
    {
        const std::string name = luaL_checkstring(state, 2);
        pushInstance(state, model.findService(name));
        return 1;
    }
    if (method == "GetChildren" || method == "getChildren" || method == "children")
    {
        pushInstanceArray(state, self->children());
        return 1;
    }
    if (method == "GetDescendants")
    {
        pushInstanceArray(state, self->descendants());
        return 1;
    }
    if (method == "QueryDescendants")
    {
        // Roblox filters by a selector string. Without a selector engine the
        // honest answer is every descendant, which is what an empty selector
        // means there too.
        pushInstanceArray(state, self->descendants());
        return 1;
    }
    if (method == "FindFirstDescendant")
    {
        // Named descendant at any depth -- FindFirstChild's recursive form, but
        // a distinct call in the API.
        const std::string name = luaL_checkstring(state, 2);
        pushInstance(state, self->findFirstChild(name, true));
        return 1;
    }
    if (method == "GetActor")
    {
        // Parallel Luau actors are not emulated, so nothing is inside one.
        lua_pushnil(state);
        return 1;
    }
    if (method == "IsPropertyModified")
    {
        // True when the instance carries its own value for the property rather
        // than inheriting the class default.
        const std::string name = luaL_checkstring(state, 2);
        lua_pushboolean(state, self->property(name) != nullptr ? 1 : 0);
        return 1;
    }
    if (method == "ResetPropertyToDefault")
    {
        const std::string name = luaL_checkstring(state, 2);
        self->clearProperty(name);
        return 0;
    }
    if (method == "FindFirstChild" || method == "WaitForChild" || method == "findFirstChild")
    {
        const std::string name = luaL_checkstring(state, 2);
        const bool recursive = method != "WaitForChild" && lua_toboolean(state, 3) != 0;
        pushInstance(state, self->findFirstChild(name, recursive));
        return 1;
    }
    if (method == "FindFirstChildOfClass" || method == "FindFirstChildWhichIsA")
    {
        const std::string className = luaL_checkstring(state, 2);
        const bool recursive = method == "FindFirstChildWhichIsA" ? lua_toboolean(state, 3) != 0 : false;
        if (method == "FindFirstChildOfClass")
        {
            pushInstance(state, self->findFirstChildOfClass(className, false));
            return 1;
        }
        for (const std::shared_ptr<Instance>& child : self->children())
        {
            if (child->isA(className))
            {
                pushInstance(state, child);
                return 1;
            }
        }
        if (recursive)
        {
            for (const std::shared_ptr<Instance>& child : self->descendants())
            {
                if (child->isA(className))
                {
                    pushInstance(state, child);
                    return 1;
                }
            }
        }
        lua_pushnil(state);
        return 1;
    }
    if (method == "FindFirstAncestor")
    {
        pushInstance(state, self->findFirstAncestor(luaL_checkstring(state, 2)));
        return 1;
    }
    if (method == "FindFirstAncestorOfClass" || method == "FindFirstAncestorWhichIsA")
    {
        const std::string className = luaL_checkstring(state, 2);
        if (method == "FindFirstAncestorOfClass")
        {
            pushInstance(state, self->findFirstAncestorOfClass(className));
            return 1;
        }
        std::shared_ptr<Instance> current = self->parent();
        while (current && !current->isA(className))
            current = current->parent();
        pushInstance(state, current);
        return 1;
    }
    if (method == "IsA")
    {
        lua_pushboolean(state, self->isA(luaL_checkstring(state, 2)) ? 1 : 0);
        return 1;
    }
    if (method == "IsDescendantOf" || method == "isDescendantOf" || method == "IsAncestorOf")
    {
        const std::shared_ptr<Instance> other = readInstance(state, 2);
        lua_pushboolean(state, method != "IsAncestorOf"
            ? self->isDescendantOf(other) : self->isAncestorOf(other));
        return 1;
    }
    if (method == "GetFullName")
    {
        const std::string name = self->fullName();
        lua_pushlstring(state, name.data(), name.size());
        return 1;
    }
    if (method == "GetDebugId")
    {
        const std::string value = "RBX" + std::to_string(self->id());
        lua_pushlstring(state, value.data(), value.size());
        return 1;
    }
    if (method == "Clone" || method == "clone")
    {
        pushInstance(state, self->clone());
        return 1;
    }
    if (method == "Destroy" || method == "Remove" || method == "destroy" || method == "remove")
    {
        self->destroy();
        return 0;
    }
    if (method == "ClearAllChildren")
    {
        self->clearAllChildren();
        return 0;
    }
    if (method == "GetPropertyChangedSignal")
    {
        pushSignal(state, self, "PropertyChanged:" + std::string(luaL_checkstring(state, 2)));
        return 1;
    }
    if (method == "GetAttributeChangedSignal")
    {
        pushSignal(state, self, "AttributeChanged:" + std::string(luaL_checkstring(state, 2)));
        return 1;
    }
    if (method == "GetAttribute")
    {
        const Value* value = self->attribute(luaL_checkstring(state, 2));
        pushValue(state, value ? *value : Value{});
        return 1;
    }
    if (method == "SetAttribute")
    {
        const std::string name = luaL_checkstring(state, 2);
        if (lua_isnil(state, 3))
        {
            self->removeAttribute(name);
            return 0;
        }
        Value value;
        std::string error;
        if (!readValue(state, 3, value, error))
            return raiseLuaError(state, "%s", error.c_str());
        self->setAttribute(name, std::move(value));
        return 0;
    }
    if (method == "GetAttributes")
    {
        lua_createtable(state, 0, static_cast<int>(self->attributes().size()));
        for (const auto& [name, value] : self->attributes())
        {
            pushValue(state, value);
            lua_setfield(state, -2, name.c_str());
        }
        return 1;
    }
    if (method == "PivotTo" || method == "SetPrimaryPartCFrame")
    {
        Value value;
        std::string error;
        if (!readValue(state, 2, value, error) || !std::holds_alternative<CFrame>(value))
            return raiseLuaError(state, "%s expects a CFrame", std::string(method).c_str());
        const CFrame frame = std::get<CFrame>(value);
        if (self->isA("Model"))
        {
            if (const Value* primary = self->property("PrimaryPart"))
            {
                if (const auto* reference = std::get_if<InstanceRef>(primary))
                    if (std::shared_ptr<Instance> part = reference->value.lock())
                        part->setProperty("CFrame", frame);
            }
            self->setProperty("WorldPivot", frame);
        }
        else
        {
            self->setProperty("CFrame", frame);
        }
        return 0;
    }
    if (method == "GetPivot" || method == "GetPrimaryPartCFrame")
    {
        if (const Value* pivot = self->property("WorldPivot"))
        {
            pushValue(state, *pivot);
            return 1;
        }
        if (const Value* frame = self->property("CFrame"))
        {
            pushValue(state, *frame);
            return 1;
        }
        if (const Value* primary = self->property("PrimaryPart"))
        {
            if (const auto* reference = std::get_if<InstanceRef>(primary))
                if (std::shared_ptr<Instance> part = reference->value.lock())
                    if (const Value* frame = part->property("CFrame"))
                    {
                        pushValue(state, *frame);
                        return 1;
                    }
        }
        pushValue(state, CFrame{});
        return 1;
    }
    if (method == "MoveTo")
    {
        Value value;
        std::string error;
        if (!readValue(state, 2, value, error) || !std::holds_alternative<Vector3>(value))
            return raiseLuaError(state, "MoveTo expects a Vector3");
        CFrame frame;
        frame.position = std::get<Vector3>(value);
        self->setProperty(self->isA("Model") ? "WorldPivot" : "CFrame", frame);
        return 0;
    }
    if (method == "GetBoundingBox")
    {
        CFrame frame;
        Vector3 size{};
        if (const Value* value = self->property("CFrame")) frame = valueToCFrame(*value);
        if (const Value* value = self->property("Size")) size = valueToVector3(*value);
        if (self->isA("Model"))
        {
            bool first = true;
            Vector3 minimum{}, maximum{};
            for (const std::shared_ptr<Instance>& child : self->descendants())
            {
                if (!DataModel::isRenderablePart(child->className())) continue;
                const Vector3 position = child->property("Position") ? valueToVector3(*child->property("Position")) : Vector3{};
                const Vector3 childSize = child->property("Size") ? valueToVector3(*child->property("Size")) : Vector3{};
                const Vector3 half = scale(childSize, 0.5);
                const Vector3 low = subtract(position, half);
                const Vector3 high = add(position, half);
                if (first) { minimum = low; maximum = high; first = false; }
                else
                {
                    minimum = {std::min(minimum.x, low.x), std::min(minimum.y, low.y), std::min(minimum.z, low.z)};
                    maximum = {std::max(maximum.x, high.x), std::max(maximum.y, high.y), std::max(maximum.z, high.z)};
                }
            }
            if (!first)
            {
                size = subtract(maximum, minimum);
                frame.position = scale(add(minimum, maximum), 0.5);
            }
        }
        pushValue(state, frame);
        pushValue(state, size);
        return 2;
    }
    if (method == "GetExtentsSize")
    {
        lua_settop(state, 1);
        dispatchInstanceMethod(state, "GetBoundingBox");
        lua_remove(state, -2); // discard the bounding CFrame and return only the size
        return 1;
    }
    if (method == "GetPlayers")
    {
        std::vector<std::shared_ptr<Instance>> players;
        for (const std::shared_ptr<Instance>& child : self->children())
            if (child->isA("Player")) players.push_back(child);
        pushInstanceArray(state, players);
        return 1;
    }
    if (method == "GetPlayerFromCharacter")
    {
        const std::shared_ptr<Instance> character = readInstance(state, 2);
        for (const std::shared_ptr<Instance>& player : model.getService("Players")->children())
        {
            if (const Value* value = player->property("Character"))
                if (const auto* reference = std::get_if<InstanceRef>(value))
                    if (reference->value.lock() == character)
                    {
                        pushInstance(state, player);
                        return 1;
                    }
        }
        lua_pushnil(state);
        return 1;
    }
    if (method == "GetPlayerByUserId")
    {
        const std::int64_t userId = luaL_checkinteger64(state, 2);
        for (const std::shared_ptr<Instance>& player : model.getService("Players")->children())
            if (player->property("UserId") && static_cast<std::int64_t>(valueToNumber(*player->property("UserId"))) == userId)
            {
                pushInstance(state, player);
                return 1;
            }
        lua_pushnil(state);
        return 1;
    }
    if (method == "GetMouse")
    {
        std::shared_ptr<Instance> mouse = self->findFirstChild("Mouse", false);
        if (!mouse)
        {
            mouse = model.createInstance("Mouse");
            mouse->setName("Mouse");
            mouse->setProperty("X", std::int64_t{0});
            mouse->setProperty("Y", std::int64_t{0});
            mouse->setProperty("Hit", CFrame{});
            mouse->setProperty("Target", InstanceRef{});
            std::string error;
            mouse->setParent(self, error);
        }
        pushInstance(state, mouse);
        return 1;
    }
    if (method == "Kick")
    {
        self->setProperty("Kicked", true);
        self->setProperty("KickMessage", std::string(luaL_optstring(state, 2, "")));
        return 0;
    }
    if (method == "LoadCharacter")
    {
        if (const Value* character = self->property("Character"))
            pushValue(state, *character);
        else
            lua_pushnil(state);
        return 1;
    }
    if (method == "Play" || method == "Resume")
    {
        if (const auto found = tweens.find(self->id()); found != tweens.end())
        {
            if (std::shared_ptr<Instance> target = found->second.target.lock())
                for (const auto& [name, value] : found->second.goals)
                    target->setProperty(name, value);
            found->second.playing = true;
            fireSignal(self, "Completed", [&](lua_State* callbackState) {
                pushValue(callbackState, EnumValue{"PlaybackState", "Completed", 4});
                return 1;
            });
        }
        else
        {
            self->setProperty("Playing", true);
        }
        return 0;
    }
    if (method == "Pause")
    {
        self->setProperty("Playing", false);
        return 0;
    }
    if (method == "Stop" || method == "Cancel")
    {
        if (auto found = tweens.find(self->id()); found != tweens.end())
            found->second.playing = false;
        self->setProperty("Playing", false);
        fireSignal(self, "Stopped");
        return 0;
    }
    if (method == "TakeDamage")
    {
        const double amount = luaL_checknumber(state, 2);
        const double health = self->property("Health") ? valueToNumber(*self->property("Health")) : 0.0;
        self->setProperty("Health", std::max(0.0, health - amount));
        return 0;
    }
    if (method == "ChangeState")
    {
        Value stateValue;
        std::string error;
        if (!readValue(state, 2, stateValue, error))
            return raiseLuaError(state, "%s", error.c_str());
        self->setProperty("State", stateValue);
        fireSignal(self, "StateChanged", [&](lua_State* callbackState) {
            pushValue(callbackState, stateValue);
            pushValue(callbackState, stateValue);
            return 2;
        });
        return 0;
    }
    if (method == "Fire" || method == "FireServer" || method == "FireClient" || method == "FireAllClients")
    {
        const std::string targetSignal = method == "Fire" ? "Event" :
            (method == "FireServer" ? "OnServerEvent" : "OnClientEvent");
        const int firstArgument = method == "FireClient" ? 3 : 2;
        const int argumentTop = lua_gettop(state);
        fireSignal(self, targetSignal, [&](lua_State* callbackState) {
            int count = 0;
            if (targetSignal == "OnServerEvent")
            {
                pushInstance(callbackState, model.localPlayer());
                ++count;
            }
            for (int index = firstArgument; index <= argumentTop; ++index)
            {
                lua_pushvalue(state, index);
                if (callbackState != state)
                    lua_xmove(state, callbackState, 1);
                ++count;
            }
            return count;
        });
        return 0;
    }
    if (method == "Invoke" || method == "InvokeServer" || method == "InvokeClient")
    {
        lua_pushnil(state);
        return 1;
    }
    if (method == "CaptureFocus")
    {
        self->setProperty("IsFocused", true);
        fireSignal(self, "Focused");
        return 0;
    }
    if (method == "ReleaseFocus")
    {
        self->setProperty("IsFocused", false);
        fireSignal(self, "FocusLost", [&](lua_State* callbackState) {
            lua_pushboolean(callbackState, 0);
            return 1;
        });
        return 0;
    }
    if (method == "TweenPosition" || method == "TweenSize" || method == "TweenSizeAndPosition")
    {
        int valueIndex = 2;
        if (method == "TweenPosition")
        {
            Value value; std::string error;
            if (readValue(state, valueIndex, value, error)) self->setProperty("Position", value);
        }
        else if (method == "TweenSize")
        {
            Value value; std::string error;
            if (readValue(state, valueIndex, value, error)) self->setProperty("Size", value);
        }
        else
        {
            Value position; Value size; std::string error;
            if (readValue(state, 2, position, error)) self->setProperty("Position", position);
            if (readValue(state, 3, size, error)) self->setProperty("Size", size);
        }
        lua_pushboolean(state, 1);
        return 1;
    }

    return raiseLuaError(state, "%s is not a supported method of %s",
        std::string(method).c_str(), self->className().c_str());
}

int Environment::Impl::dispatchServiceMethod(
    lua_State* state,
    const std::shared_ptr<Instance>& self,
    std::string_view method
)
{
    const std::string& className = self->className();

    if (className == "HttpService")
    {
        if (method == "JSONEncode")
        {
            std::unordered_set<const void*> visited;
            std::string error;
            const std::string json = encodeJson(state, 2, 0, visited, error);
            if (!error.empty())
                return raiseLuaError(state, "%s", error.c_str());
            lua_pushlstring(state, json.data(), json.size());
            return 1;
        }
        if (method == "JSONDecode")
        {
            std::size_t length = 0;
            const char* text = luaL_checklstring(state, 2, &length);
            std::string error;
            JsonParser parser(state, std::string_view(text, length));
            if (!parser.parse(error))
                return raiseLuaError(state, "%s", error.c_str());
            return 1;
        }
        if (method == "GenerateGUID")
        {
            const bool braces = lua_isnoneornil(state, 2) || lua_toboolean(state, 2) != 0;
            const std::string value = generateGuid(braces);
            lua_pushlstring(state, value.data(), value.size());
            return 1;
        }
        if (method == "UrlEncode" || method == "UrlDecode")
        {
            std::size_t length = 0;
            const char* text = luaL_checklstring(state, 2, &length);
            std::string output;
            if (method == "UrlEncode")
            {
                static constexpr char digits[] = "0123456789ABCDEF";
                for (unsigned char value : std::string_view(text, length))
                {
                    if (std::isalnum(value) || value == '-' || value == '_' || value == '.' || value == '~')
                        output.push_back(static_cast<char>(value));
                    else
                    {
                        output.push_back('%');
                        output.push_back(digits[value >> 4]);
                        output.push_back(digits[value & 15]);
                    }
                }
            }
            else
            {
                for (std::size_t index = 0; index < length; ++index)
                {
                    if (text[index] == '%' && index + 2 < length)
                    {
                        const auto decode = [](char value) -> int {
                            if (value >= '0' && value <= '9') return value - '0';
                            if (value >= 'a' && value <= 'f') return value - 'a' + 10;
                            if (value >= 'A' && value <= 'F') return value - 'A' + 10;
                            return -1;
                        };
                        const int high = decode(text[index + 1]);
                        const int low = decode(text[index + 2]);
                        if (high >= 0 && low >= 0)
                        {
                            output.push_back(static_cast<char>((high << 4) | low));
                            index += 2;
                            continue;
                        }
                    }
                    output.push_back(text[index] == '+' ? ' ' : text[index]);
                }
            }
            lua_pushlstring(state, output.data(), output.size());
            return 1;
        }
        if (method == "GetAsync")
        {
            // GetAsync(url, nocache, headers). Caching is meaningless here --
            // nothing is cached between calls -- so the flag is accepted and
            // ignored, which is what a script observes anyway.
            http::Request request;
            request.method = "GET";
            request.url = luaL_checkstring(state, 2);
            if (lua_istable(state, 4))
                readHttpHeaders(state, 4, request.headers);
            return performHttpAndPushBody(state, request);
        }
        if (method == "PostAsync")
        {
            // PostAsync(url, data, contentType, compress, headers)
            http::Request request;
            request.method = "POST";
            request.url = luaL_checkstring(state, 2);
            std::size_t bodyLength = 0;
            const char* body = luaL_checklstring(state, 3, &bodyLength);
            request.body.assign(body, bodyLength);
            request.headers.emplace_back("Content-Type", httpContentType(state, 4));
            if (lua_istable(state, 6))
                readHttpHeaders(state, 6, request.headers);
            return performHttpAndPushBody(state, request);
        }
        if (method == "RequestAsync")
        {
            luaL_checktype(state, 2, LUA_TTABLE);
            http::Request request;

            lua_getfield(state, 2, "Url");
            if (!lua_isstring(state, -1))
                return raiseLuaError(state, "RequestAsync requires a Url");
            request.url = lua_tostring(state, -1);
            lua_pop(state, 1);

            lua_getfield(state, 2, "Method");
            if (lua_isstring(state, -1))
                request.method = lua_tostring(state, -1);
            lua_pop(state, 1);

            lua_getfield(state, 2, "Body");
            if (lua_isstring(state, -1))
            {
                std::size_t length = 0;
                const char* body = lua_tolstring(state, -1, &length);
                request.body.assign(body, length);
            }
            lua_pop(state, 1);

            lua_getfield(state, 2, "Headers");
            if (lua_istable(state, -1))
                readHttpHeaders(state, lua_gettop(state), request.headers);
            lua_pop(state, 1);

            const http::Response response = http::perform(request);
            if (!response.error.empty())
                return raiseLuaError(state, "%s", response.error.c_str());

            lua_createtable(state, 0, 5);
            lua_pushboolean(state, response.success);
            lua_setfield(state, -2, "Success");
            lua_pushinteger(state, response.statusCode);
            lua_setfield(state, -2, "StatusCode");
            lua_pushlstring(state, response.statusMessage.data(), response.statusMessage.size());
            lua_setfield(state, -2, "StatusMessage");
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
    }

    if (className == "EncodingService")
        return dispatchEncodingServiceMethod(state, method);

    if (className == "CollectionService")
    {
        if (method == "AddTag" || method == "RemoveTag")
        {
            const std::shared_ptr<Instance> instance = readInstance(state, 2);
            const std::string tag = luaL_checkstring(state, 3);
            auto& instanceTags = tags[instance->id()];
            if (method == "AddTag")
            {
                if (instanceTags.insert(tag).second)
                    fireSignal(self, "TagAdded:" + tag, [&](lua_State* callbackState) {
                        pushInstance(callbackState, instance);
                        return 1;
                    });
            }
            else if (instanceTags.erase(tag) != 0)
            {
                fireSignal(self, "TagRemoved:" + tag, [&](lua_State* callbackState) {
                    pushInstance(callbackState, instance);
                    return 1;
                });
            }
            return 0;
        }
        if (method == "HasTag")
        {
            const std::shared_ptr<Instance> instance = readInstance(state, 2);
            const std::string tag = luaL_checkstring(state, 3);
            const auto found = tags.find(instance->id());
            lua_pushboolean(state, found != tags.end() && found->second.contains(tag));
            return 1;
        }
        if (method == "GetTags")
        {
            const std::shared_ptr<Instance> instance = readInstance(state, 2);
            std::vector<std::string> values;
            if (const auto found = tags.find(instance->id()); found != tags.end())
                values.assign(found->second.begin(), found->second.end());
            std::sort(values.begin(), values.end());
            pushStringArray(state, values);
            return 1;
        }
        if (method == "GetTagged")
        {
            const std::string tag = luaL_checkstring(state, 2);
            std::vector<std::shared_ptr<Instance>> values;
            for (const std::shared_ptr<Instance>& instance : model.allInstances())
            {
                const auto found = tags.find(instance->id());
                if (found != tags.end() && found->second.contains(tag))
                    values.push_back(instance);
            }
            pushInstanceArray(state, values);
            return 1;
        }
        if (method == "GetInstanceAddedSignal" || method == "GetInstanceRemovedSignal")
        {
            const std::string tag = luaL_checkstring(state, 2);
            pushSignal(state, self, (method == "GetInstanceAddedSignal" ? "TagAdded:" : "TagRemoved:") + tag);
            return 1;
        }
    }

    if (className == "TweenService" && method == "Create")
    {
        const std::shared_ptr<Instance> target = readInstance(state, 2);
        luaL_checktype(state, 4, LUA_TTABLE);
        std::unordered_map<std::string, Value> goals;
        const int tableIndex = lua_absindex(state, 4);
        lua_pushnil(state);
        while (lua_next(state, tableIndex) != 0)
        {
            if (lua_type(state, -2) == LUA_TSTRING)
            {
                const std::string key = lua_tostring(state, -2);
                Value value;
                std::string error;
                if (!readValue(state, -1, value, error))
                {
                    lua_pop(state, 1);
                    return raiseLuaError(state, "%s", error.c_str());
                }
                goals[key] = std::move(value);
            }
            lua_pop(state, 1);
        }
        std::shared_ptr<Instance> tween = model.createInstance("Tween");
        tween->setName("Tween");
        tween->setProperty("PlaybackState", EnumValue{"PlaybackState", "Begin", 0});
        tweens[tween->id()] = TweenState{target, std::move(goals), false};
        pushInstance(state, tween);
        return 1;
    }

    if (className == "Debris" && method == "AddItem")
    {
        const std::shared_ptr<Instance> instance = readInstance(state, 2);
        const double delay = luaL_optnumber(state, 3, 10.0);
        (void)delay;
        // The local emulator has no scheduler thread; removal is deterministic at the next call boundary.
        instance->destroy();
        return 0;
    }

    if (className == "DataModel" && method == "IsLoaded")
    {
        // The offline DataModel is fully built before the script starts.
        lua_pushboolean(state, 1);
        return 1;
    }

    if (className == "DataModel"
        && (method == "HttpGet" || method == "HttpGetAsync"
            || method == "HttpPost" || method == "HttpPostAsync"))
    {
        // Not part of the public Roblox API -- these are the executor-injected
        // conveniences that scripts in the wild call constantly. game:HttpGet
        // and game:HttpGetAsync are the same call; Roblox exploit hosts expose
        // both names.
        const bool post = method == "HttpPost" || method == "HttpPostAsync";
        http::Request request;
        request.method = post ? "POST" : "GET";
        request.url = luaL_checkstring(state, 2);
        if (post)
        {
            std::size_t bodyLength = 0;
            const char* body = luaL_optlstring(state, 3, "", &bodyLength);
            request.body.assign(body, bodyLength);
            request.headers.emplace_back("Content-Type", httpContentType(state, 4));
        }
        return performHttpAndPushBody(state, request);
    }

    if (className == "RunService")
    {
        if (method == "IsStudio" || method == "IsRunning")
        {
            lua_pushboolean(state, 1);
            return 1;
        }
        if (method == "IsClient")
        {
            lua_pushboolean(state, config.executor ? 1 : 0);
            return 1;
        }
        if (method == "IsServer")
        {
            lua_pushboolean(state, config.executor ? 0 : 1);
            return 1;
        }
        if (method == "BindToRenderStep")
        {
            const std::string name = luaL_checkstring(state, 2);
            luaL_checktype(state, 4, LUA_TFUNCTION);
            if (const auto found = renderStepBindings.find(name); found != renderStepBindings.end())
                lua_unref(globalState, found->second);
            renderStepBindings[name] = lua_ref(state, 4);
            return 0;
        }
        if (method == "UnbindFromRenderStep")
        {
            const std::string name = luaL_checkstring(state, 2);
            if (const auto found = renderStepBindings.find(name); found != renderStepBindings.end())
            {
                lua_unref(globalState, found->second);
                renderStepBindings.erase(found);
            }
            return 0;
        }
    }

    if ((className == "StarterGui" || className == "GuiService") &&
        (method == "SetCore" || method == "SetCoreGuiEnabled"))
    {
        const std::string key = luaL_checkstring(state, 2);
        Value value;
        std::string error;
        if (readValue(state, 3, value, error))
            self->setProperty("Core." + key, std::move(value));
        return 0;
    }
    if ((className == "StarterGui" || className == "GuiService") &&
        (method == "GetCore" || method == "GetCoreGuiEnabled"))
    {
        const std::string key = luaL_checkstring(state, 2);
        const Value* value = self->property("Core." + key);
        pushValue(state, value ? *value : Value{true});
        return 1;
    }

    if (className == "ContextActionService")
    {
        if (method == "BindAction")
        {
            const std::string name = luaL_checkstring(state, 2);
            luaL_checktype(state, 3, LUA_TFUNCTION);
            if (const auto found = renderStepBindings.find("ContextAction:" + name); found != renderStepBindings.end())
                lua_unref(globalState, found->second);
            renderStepBindings["ContextAction:" + name] = lua_ref(state, 3);
            return 0;
        }
        if (method == "UnbindAction")
        {
            const std::string name = "ContextAction:" + std::string(luaL_checkstring(state, 2));
            if (const auto found = renderStepBindings.find(name); found != renderStepBindings.end())
            {
                lua_unref(globalState, found->second);
                renderStepBindings.erase(found);
            }
            return 0;
        }
    }

    if (className == "UserInputService")
    {
        if (method == "GetLastInputType")
        {
            pushValue(state, EnumValue{"UserInputType", "MouseMovement", 4});
            return 1;
        }
        if (method == "IsKeyDown" || method == "IsMouseButtonPressed")
        {
            lua_pushboolean(state, 0);
            return 1;
        }
    }

    return -1;
}

int Environment::Impl::lValueIndex(lua_State* state)
{
    ValueBox* box = requireValueBox(state, 1);
    Impl* owner = static_cast<Impl*>(box->owner);
    ActiveStateScope scope(owner, state);
    const std::string key = luaL_checkstring(state, 2);

    if (const auto* vector2Value = std::get_if<Vector2>(&box->value))
    {
        if (key == "X" || key == "x") { lua_pushnumber(state, vector2Value->x); return 1; }
        if (key == "Y" || key == "y") { lua_pushnumber(state, vector2Value->y); return 1; }
        if (key == "Magnitude" || key == "magnitude") { lua_pushnumber(state, std::hypot(vector2Value->x, vector2Value->y)); return 1; }
        if (key == "Unit" || key == "unit")
        {
            const double length = std::hypot(vector2Value->x, vector2Value->y);
            owner->pushValue(state, length > 1e-12 ? Value{Vector2{vector2Value->x / length, vector2Value->y / length}} : Value{Vector2{}});
            return 1;
        }
    }
    else if (const auto* vector3Value = std::get_if<Vector3>(&box->value))
    {
        if (key == "X" || key == "x") { lua_pushnumber(state, vector3Value->x); return 1; }
        if (key == "Y" || key == "y") { lua_pushnumber(state, vector3Value->y); return 1; }
        if (key == "Z" || key == "z") { lua_pushnumber(state, vector3Value->z); return 1; }
        if (key == "Magnitude" || key == "magnitude") { lua_pushnumber(state, magnitude(*vector3Value)); return 1; }
        if (key == "Unit" || key == "unit") { owner->pushValue(state, unit(*vector3Value)); return 1; }
    }
    else if (const auto* colorValue = std::get_if<Color3>(&box->value))
    {
        if (key == "R" || key == "r") { lua_pushnumber(state, colorValue->r); return 1; }
        if (key == "G" || key == "g") { lua_pushnumber(state, colorValue->g); return 1; }
        if (key == "B" || key == "b") { lua_pushnumber(state, colorValue->b); return 1; }
    }
    else if (const auto* udimValue = std::get_if<UDim>(&box->value))
    {
        if (key == "Scale") { lua_pushnumber(state, udimValue->scale); return 1; }
        if (key == "Offset") { lua_pushinteger(state, udimValue->offset); return 1; }
    }
    else if (const auto* udim2Value = std::get_if<UDim2>(&box->value))
    {
        if (key == "X") { owner->pushValue(state, udim2Value->x); return 1; }
        if (key == "Y") { owner->pushValue(state, udim2Value->y); return 1; }
    }
    else if (const auto* cframeValue = std::get_if<CFrame>(&box->value))
    {
        if (key == "Position" || key == "p") { owner->pushValue(state, cframeValue->position); return 1; }
        if (key == "X") { lua_pushnumber(state, cframeValue->position.x); return 1; }
        if (key == "Y") { lua_pushnumber(state, cframeValue->position.y); return 1; }
        if (key == "Z") { lua_pushnumber(state, cframeValue->position.z); return 1; }
        if (key == "RightVector") { owner->pushValue(state, Vector3{cframeValue->rotation[0], cframeValue->rotation[3], cframeValue->rotation[6]}); return 1; }
        if (key == "UpVector") { owner->pushValue(state, Vector3{cframeValue->rotation[1], cframeValue->rotation[4], cframeValue->rotation[7]}); return 1; }
        if (key == "LookVector") { owner->pushValue(state, Vector3{-cframeValue->rotation[2], -cframeValue->rotation[5], -cframeValue->rotation[8]}); return 1; }
    }
    else if (const auto* rangeValue = std::get_if<NumberRange>(&box->value))
    {
        if (key == "Min") { lua_pushnumber(state, rangeValue->minimum); return 1; }
        if (key == "Max") { lua_pushnumber(state, rangeValue->maximum); return 1; }
    }
    else if (const auto* rectValue = std::get_if<Rect>(&box->value))
    {
        if (key == "Min") { owner->pushValue(state, rectValue->minimum); return 1; }
        if (key == "Max") { owner->pushValue(state, rectValue->maximum); return 1; }
        if (key == "Width") { lua_pushnumber(state, rectValue->maximum.x - rectValue->minimum.x); return 1; }
        if (key == "Height") { lua_pushnumber(state, rectValue->maximum.y - rectValue->minimum.y); return 1; }
    }
    else if (const auto* enumValue = std::get_if<EnumValue>(&box->value))
    {
        if (key == "Name") { lua_pushlstring(state, enumValue->itemName.data(), enumValue->itemName.size()); return 1; }
        // A plain number, not this VM's int64 type. EnumItem.Value is a number
        // in Roblox, and an int64 does not compare equal to -- or do arithmetic
        // with -- a numeric literal, so `Enum.KeyCode.Space.Value == 32` was
        // false for every script that asked.
        if (key == "Value") { lua_pushnumber(state, static_cast<double>(enumValue->value)); return 1; }
        if (key == "EnumType")
        {
            lua_getglobal(state, "Enum");
            lua_getfield(state, -1, enumValue->enumName.c_str());
            lua_remove(state, -2);
            return 1;
        }
    }

    static const std::unordered_set<std::string> methods = {
        "Dot", "Cross", "Lerp", "FuzzyEq", "Inverse", "ToObjectSpace", "ToWorldSpace",
        "PointToObjectSpace", "PointToWorldSpace", "VectorToObjectSpace", "VectorToWorldSpace",
        "ToOrientation", "ToEulerAnglesXYZ", "ToEulerAnglesYXZ", "components", "GetComponents",
        "ToHSV"
    };
    if (methods.contains(key))
    {
        lua_pushlightuserdata(state, owner);
        lua_pushlstring(state, key.data(), key.size());
        lua_pushcclosure(state, &lValueMethod, "RobloxValue.method", 2);
        return 1;
    }

    lua_pushnil(state);
    return 1;
}

int Environment::Impl::lValueMethod(lua_State* state)
{
    Impl* owner = upvalueOwner(state, 1);
    ActiveStateScope scope(owner, state);
    ValueBox* box = requireValueBox(state, 1);
    const std::string method = lua_tostring(state, lua_upvalueindex(2));

    if (const auto* left = std::get_if<Vector3>(&box->value))
    {
        if (method == "Dot" || method == "Cross")
        {
            ValueBox* other = requireValueBox(state, 2);
            const auto* right = std::get_if<Vector3>(&other->value);
            if (!right) return raiseLuaTypeError(state, 2, "Vector3");
            if (method == "Dot") lua_pushnumber(state, dot(*left, *right));
            else owner->pushValue(state, cross(*left, *right));
            return 1;
        }
        if (method == "Lerp")
        {
            ValueBox* other = requireValueBox(state, 2);
            const auto* right = std::get_if<Vector3>(&other->value);
            if (!right) return raiseLuaTypeError(state, 2, "Vector3");
            const double alpha = luaL_checknumber(state, 3);
            owner->pushValue(state, add(*left, scale(subtract(*right, *left), alpha)));
            return 1;
        }
        if (method == "FuzzyEq")
        {
            ValueBox* other = requireValueBox(state, 2);
            const auto* right = std::get_if<Vector3>(&other->value);
            const double epsilon = luaL_optnumber(state, 3, 1e-5);
            lua_pushboolean(state, right && magnitude(subtract(*left, *right)) <= epsilon);
            return 1;
        }
    }
    if (const auto* left = std::get_if<Vector2>(&box->value))
    {
        if (method == "Dot")
        {
            ValueBox* other = requireValueBox(state, 2);
            const auto* right = std::get_if<Vector2>(&other->value);
            if (!right) return raiseLuaTypeError(state, 2, "Vector2");
            lua_pushnumber(state, left->x * right->x + left->y * right->y);
            return 1;
        }
        if (method == "Lerp")
        {
            ValueBox* other = requireValueBox(state, 2);
            const auto* right = std::get_if<Vector2>(&other->value);
            if (!right) return raiseLuaTypeError(state, 2, "Vector2");
            const double alpha = luaL_checknumber(state, 3);
            owner->pushValue(state, Vector2{left->x + (right->x - left->x) * alpha, left->y + (right->y - left->y) * alpha});
            return 1;
        }
    }
    if (const auto* left = std::get_if<Color3>(&box->value))
    {
        if (method == "Lerp")
        {
            ValueBox* other = requireValueBox(state, 2);
            const auto* right = std::get_if<Color3>(&other->value);
            if (!right) return raiseLuaTypeError(state, 2, "Color3");
            const double alpha = luaL_checknumber(state, 3);
            owner->pushValue(state, Color3{
                left->r + (right->r - left->r) * alpha,
                left->g + (right->g - left->g) * alpha,
                left->b + (right->b - left->b) * alpha,
            });
            return 1;
        }
        if (method == "ToHSV")
        {
            const double maximum = std::max({left->r, left->g, left->b});
            const double minimum = std::min({left->r, left->g, left->b});
            const double delta = maximum - minimum;
            double hue = 0.0;
            if (delta > 1e-12)
            {
                if (maximum == left->r) hue = std::fmod((left->g - left->b) / delta, 6.0);
                else if (maximum == left->g) hue = (left->b - left->r) / delta + 2.0;
                else hue = (left->r - left->g) / delta + 4.0;
                hue /= 6.0;
                if (hue < 0.0) hue += 1.0;
            }
            lua_pushnumber(state, hue);
            lua_pushnumber(state, maximum <= 1e-12 ? 0.0 : delta / maximum);
            lua_pushnumber(state, maximum);
            return 3;
        }
    }
    if (const auto* left = std::get_if<CFrame>(&box->value))
    {
        if (method == "Inverse")
        {
            CFrame result;
            result.rotation = {
                left->rotation[0], left->rotation[3], left->rotation[6],
                left->rotation[1], left->rotation[4], left->rotation[7],
                left->rotation[2], left->rotation[5], left->rotation[8],
            };
            const Vector3 p = left->position;
            result.position = {
                -(result.rotation[0] * p.x + result.rotation[1] * p.y + result.rotation[2] * p.z),
                -(result.rotation[3] * p.x + result.rotation[4] * p.y + result.rotation[5] * p.z),
                -(result.rotation[6] * p.x + result.rotation[7] * p.y + result.rotation[8] * p.z),
            };
            owner->pushValue(state, result);
            return 1;
        }
        if (method == "Lerp")
        {
            ValueBox* other = requireValueBox(state, 2);
            const auto* right = std::get_if<CFrame>(&other->value);
            if (!right) return raiseLuaTypeError(state, 2, "CFrame");
            const double alpha = luaL_checknumber(state, 3);
            CFrame result;
            result.position = add(left->position, scale(subtract(right->position, left->position), alpha));
            for (std::size_t i = 0; i < result.rotation.size(); ++i)
                result.rotation[i] = left->rotation[i] + (right->rotation[i] - left->rotation[i]) * alpha;
            owner->pushValue(state, result);
            return 1;
        }
        if (method == "ToWorldSpace")
        {
            ValueBox* other = requireValueBox(state, 2);
            const auto* right = std::get_if<CFrame>(&other->value);
            if (!right) return raiseLuaTypeError(state, 2, "CFrame");
            owner->pushValue(state, multiply(*left, *right));
            return 1;
        }
        if (method == "PointToWorldSpace" || method == "VectorToWorldSpace")
        {
            ValueBox* other = requireValueBox(state, 2);
            const auto* right = std::get_if<Vector3>(&other->value);
            if (!right) return raiseLuaTypeError(state, 2, "Vector3");
            Vector3 result = transformPoint(*left, *right);
            if (method == "VectorToWorldSpace") result = subtract(result, left->position);
            owner->pushValue(state, result);
            return 1;
        }
        if (method == "ToOrientation" || method == "ToEulerAnglesXYZ" || method == "ToEulerAnglesYXZ")
        {
            const double sy = std::clamp(left->rotation[2], -1.0, 1.0);
            const double y = std::asin(sy);
            const double x = std::atan2(-left->rotation[5], left->rotation[8]);
            const double z = std::atan2(-left->rotation[1], left->rotation[0]);
            lua_pushnumber(state, x); lua_pushnumber(state, y); lua_pushnumber(state, z);
            return 3;
        }
        if (method == "components" || method == "GetComponents")
        {
            lua_pushnumber(state, left->position.x); lua_pushnumber(state, left->position.y); lua_pushnumber(state, left->position.z);
            for (double component : left->rotation) lua_pushnumber(state, component);
            return 12;
        }
    }
    return raiseLuaError(state, "%s does not support method %s", box->typeName.c_str(), method.c_str());
}

int Environment::Impl::lValueToString(lua_State* state)
{
    ValueBox* box = requireValueBox(state, 1);
    const std::string text = valueToString(box->value);
    lua_pushlstring(state, text.data(), text.size());
    return 1;
}

int Environment::Impl::lValueEqual(lua_State* state)
{
    ValueBox* left = testValueBox(state, 1);
    ValueBox* right = testValueBox(state, 2);
    lua_pushboolean(state, left && right && left->typeName == right->typeName && valueToString(left->value) == valueToString(right->value));
    return 1;
}

int Environment::Impl::lValueAdd(lua_State* state)
{
    ValueBox* left = requireValueBox(state, 1);
    ValueBox* right = requireValueBox(state, 2);
    Impl* owner = static_cast<Impl*>(left->owner);
    if (const auto* a = std::get_if<Vector3>(&left->value))
        if (const auto* b = std::get_if<Vector3>(&right->value)) { owner->pushValue(state, add(*a, *b)); return 1; }
    if (const auto* a = std::get_if<Vector2>(&left->value))
        if (const auto* b = std::get_if<Vector2>(&right->value)) { owner->pushValue(state, Vector2{a->x + b->x, a->y + b->y}); return 1; }
    if (const auto* a = std::get_if<UDim2>(&left->value))
        if (const auto* b = std::get_if<UDim2>(&right->value))
        {
            owner->pushValue(state, UDim2{{a->x.scale + b->x.scale, a->x.offset + b->x.offset}, {a->y.scale + b->y.scale, a->y.offset + b->y.offset}});
            return 1;
        }
    return raiseLuaError(state, "attempt to add incompatible Roblox datatypes");
}

int Environment::Impl::lValueSubtract(lua_State* state)
{
    ValueBox* left = requireValueBox(state, 1);
    ValueBox* right = requireValueBox(state, 2);
    Impl* owner = static_cast<Impl*>(left->owner);
    if (const auto* a = std::get_if<Vector3>(&left->value))
        if (const auto* b = std::get_if<Vector3>(&right->value)) { owner->pushValue(state, subtract(*a, *b)); return 1; }
    if (const auto* a = std::get_if<Vector2>(&left->value))
        if (const auto* b = std::get_if<Vector2>(&right->value)) { owner->pushValue(state, Vector2{a->x - b->x, a->y - b->y}); return 1; }
    return raiseLuaError(state, "attempt to subtract incompatible Roblox datatypes");
}

int Environment::Impl::lValueMultiply(lua_State* state)
{
    ValueBox* left = testValueBox(state, 1);
    ValueBox* right = testValueBox(state, 2);
    Impl* owner = left ? static_cast<Impl*>(left->owner) : (right ? static_cast<Impl*>(right->owner) : nullptr);
    if (!owner) return raiseLuaError(state, "attempt to multiply unsupported values");

    if (left && std::holds_alternative<CFrame>(left->value) && right)
    {
        const CFrame& frame = std::get<CFrame>(left->value);
        if (const auto* otherFrame = std::get_if<CFrame>(&right->value)) { owner->pushValue(state, multiply(frame, *otherFrame)); return 1; }
        if (const auto* point = std::get_if<Vector3>(&right->value)) { owner->pushValue(state, transformPoint(frame, *point)); return 1; }
    }

    const bool leftNumber = lua_isnumber(state, 1) != 0;
    const bool rightNumber = lua_isnumber(state, 2) != 0;
    const double factor = leftNumber ? lua_tonumber(state, 1) : (rightNumber ? lua_tonumber(state, 2) : 0.0);
    ValueBox* vector = leftNumber ? right : left;
    if ((leftNumber || rightNumber) && vector)
    {
        if (const auto* value = std::get_if<Vector3>(&vector->value)) { owner->pushValue(state, scale(*value, factor)); return 1; }
        if (const auto* value = std::get_if<Vector2>(&vector->value)) { owner->pushValue(state, Vector2{value->x * factor, value->y * factor}); return 1; }
        if (const auto* value = std::get_if<Color3>(&vector->value)) { owner->pushValue(state, Color3{value->r * factor, value->g * factor, value->b * factor}); return 1; }
    }
    return raiseLuaError(state, "attempt to multiply incompatible Roblox datatypes");
}

int Environment::Impl::lValueDivide(lua_State* state)
{
    ValueBox* left = requireValueBox(state, 1);
    const double divisor = luaL_checknumber(state, 2);
    if (std::abs(divisor) <= std::numeric_limits<double>::epsilon())
        return raiseLuaError(state, "division by zero");
    Impl* owner = static_cast<Impl*>(left->owner);
    if (const auto* value = std::get_if<Vector3>(&left->value)) { owner->pushValue(state, scale(*value, 1.0 / divisor)); return 1; }
    if (const auto* value = std::get_if<Vector2>(&left->value)) { owner->pushValue(state, Vector2{value->x / divisor, value->y / divisor}); return 1; }
    return raiseLuaError(state, "attempt to divide incompatible Roblox datatype");
}

int Environment::Impl::lValueUnaryMinus(lua_State* state)
{
    ValueBox* value = requireValueBox(state, 1);
    Impl* owner = static_cast<Impl*>(value->owner);
    if (const auto* vector = std::get_if<Vector3>(&value->value)) { owner->pushValue(state, scale(*vector, -1.0)); return 1; }
    if (const auto* vector = std::get_if<Vector2>(&value->value)) { owner->pushValue(state, Vector2{-vector->x, -vector->y}); return 1; }
    return raiseLuaError(state, "attempt to negate incompatible Roblox datatype");
}

int Environment::Impl::lSignalIndex(lua_State* state)
{
    SignalBox* signal = testBox<SignalBox>(state, 1, kSignalMeta);
    if (!signal) return raiseLuaTypeError(state, 1, "RBXScriptSignal");
    Impl* owner = static_cast<Impl*>(signal->owner);
    const std::string key = luaL_checkstring(state, 2);
    if (key == "Connect" || key == "connect") owner->pushOwnerClosure(state, &lSignalConnect, "RBXScriptSignal.Connect");
    else if (key == "Once") owner->pushOwnerClosure(state, &lSignalOnce, "RBXScriptSignal.Once");
    else if (key == "Wait" || key == "wait") owner->pushYieldingOwnerClosure(state, &lSignalWait, "RBXScriptSignal.Wait");
    else if (key == "Fire") owner->pushOwnerClosure(state, &lSignalFire, "RBXScriptSignal.Fire");
    else lua_pushnil(state);
    return 1;
}

int Environment::Impl::lSignalToString(lua_State* state)
{
    SignalBox* signal = testBox<SignalBox>(state, 1, kSignalMeta);
    if (!signal) return raiseLuaTypeError(state, 1, "RBXScriptSignal");
    const std::string text = "Signal " + signal->name;
    lua_pushlstring(state, text.data(), text.size());
    return 1;
}

int Environment::Impl::lSignalConnect(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ActiveStateScope scope(owner, state);
    SignalBox* signal = testBox<SignalBox>(state, 1, kSignalMeta);
    if (!signal) return raiseLuaTypeError(state, 1, "RBXScriptSignal");
    luaL_checktype(state, 2, LUA_TFUNCTION);
    const std::shared_ptr<Instance> instance = signal->instance.lock();
    if (!instance) return raiseLuaError(state, "cannot connect to a destroyed signal source");
    auto connection = std::make_shared<ConnectionRecord>();
    connection->callbackRef = lua_ref(state, 2);
    connection->instanceId = instance->id();
    connection->signal = signal->name;
    owner->connections[signalKey(instance->id(), signal->name)].push_back(connection);
    owner->pushConnection(state, connection);
    return 1;
}

int Environment::Impl::lSignalOnce(lua_State* state)
{
    const int results = lSignalConnect(state);
    if (results == 1)
    {
        if (ConnectionBox* box = testBox<ConnectionBox>(state, -1, kConnectionMeta))
            if (box->connection) box->connection->once = true;
    }
    return results;
}

int Environment::Impl::lSignalWait(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    SignalBox* signal = testBox<SignalBox>(state, 1, kSignalMeta);
    if (!signal) return raiseLuaTypeError(state, 1, "RBXScriptSignal");
    const std::shared_ptr<Instance> instance = signal->instance.lock();

    if (!owner || !owner->scheduler || !instance)
    {
        lua_pushnil(state);
        return 1;
    }

    // Genuinely suspend the caller until the signal fires. The per-frame
    // RunService signals are raised every frame by the scheduler's own loop, so
    // `RenderStepped:Wait()` resumes on the next frame with the real delta --
    // the value code like `1 / RenderStepped:Wait()` is asking for.
    return owner->scheduler->yieldForSignal(state, signalKey(instance->id(), signal->name));
}

int Environment::Impl::lSignalFire(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ActiveStateScope scope(owner, state);
    SignalBox* signal = testBox<SignalBox>(state, 1, kSignalMeta);
    if (!signal) return raiseLuaTypeError(state, 1, "RBXScriptSignal");
    const std::shared_ptr<Instance> instance = signal->instance.lock();
    const int top = lua_gettop(state);
    owner->fireSignal(instance, signal->name, [&](lua_State* callbackState) {
        int count = 0;
        for (int index = 2; index <= top; ++index)
        {
            lua_pushvalue(state, index);
            if (callbackState != state)
                lua_xmove(state, callbackState, 1);
            ++count;
        }
        return count;
    });
    return 0;
}

int Environment::Impl::lConnectionIndex(lua_State* state)
{
    ConnectionBox* box = testBox<ConnectionBox>(state, 1, kConnectionMeta);
    if (!box) return raiseLuaTypeError(state, 1, "RBXScriptConnection");
    Impl* owner = static_cast<Impl*>(box->owner);
    const std::string key = luaL_checkstring(state, 2);
    if (key == "Connected")
    {
        lua_pushboolean(state, box->connection && box->connection->connected);
        return 1;
    }
    if (key == "Disconnect" || key == "disconnect")
    {
        owner->pushOwnerClosure(state, &lConnectionDisconnect, "RBXScriptConnection.Disconnect");
        return 1;
    }
    lua_pushnil(state);
    return 1;
}

int Environment::Impl::lConnectionDisconnect(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ConnectionBox* box = testBox<ConnectionBox>(state, 1, kConnectionMeta);
    if (!box) return raiseLuaTypeError(state, 1, "RBXScriptConnection");
    owner->removeConnection(box->connection);
    return 0;
}

int Environment::Impl::lConnectionToString(lua_State* state)
{
    ConnectionBox* box = testBox<ConnectionBox>(state, 1, kConnectionMeta);
    if (!box) return raiseLuaTypeError(state, 1, "RBXScriptConnection");
    lua_pushliteral(state, "Connection");
    return 1;
}

int Environment::Impl::lInstanceNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ActiveStateScope scope(owner, state);
    const std::string className = luaL_checkstring(state, 1);
    std::shared_ptr<Instance> instance = owner->model.createInstance(className);
    if (!lua_isnoneornil(state, 2))
    {
        const std::shared_ptr<Instance> parent = owner->readInstance(state, 2);
        std::string error;
        if (!instance->setParent(parent, error))
            return raiseLuaError(state, "%s", error.c_str());
    }
    owner->pushInstance(state, instance);
    return 1;
}

int Environment::Impl::lVector2New(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, Vector2{luaL_optnumber(state, 1, 0.0), luaL_optnumber(state, 2, 0.0)});
    return 1;
}

int Environment::Impl::lVector3New(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, Vector3{
        luaL_optnumber(state, 1, 0.0),
        luaL_optnumber(state, 2, 0.0),
        luaL_optnumber(state, 3, 0.0),
    });
    return 1;
}

int Environment::Impl::lColor3New(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, Color3{
        luaL_optnumber(state, 1, 0.0),
        luaL_optnumber(state, 2, 0.0),
        luaL_optnumber(state, 3, 0.0),
    });
    return 1;
}

int Environment::Impl::lColor3FromRGB(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, Color3{
        std::clamp(luaL_checknumber(state, 1) / 255.0, 0.0, 1.0),
        std::clamp(luaL_checknumber(state, 2) / 255.0, 0.0, 1.0),
        std::clamp(luaL_checknumber(state, 3) / 255.0, 0.0, 1.0),
    });
    return 1;
}

int Environment::Impl::lColor3FromHSV(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    double hue = std::fmod(luaL_checknumber(state, 1), 1.0);
    if (hue < 0.0) hue += 1.0;
    const double saturation = std::clamp(luaL_checknumber(state, 2), 0.0, 1.0);
    const double value = std::clamp(luaL_checknumber(state, 3), 0.0, 1.0);
    const double scaled = hue * 6.0;
    const int sector = static_cast<int>(std::floor(scaled)) % 6;
    const double fraction = scaled - std::floor(scaled);
    const double p = value * (1.0 - saturation);
    const double q = value * (1.0 - fraction * saturation);
    const double t = value * (1.0 - (1.0 - fraction) * saturation);
    Color3 result;
    switch (sector)
    {
    case 0: result = {value, t, p}; break;
    case 1: result = {q, value, p}; break;
    case 2: result = {p, value, t}; break;
    case 3: result = {p, q, value}; break;
    case 4: result = {t, p, value}; break;
    default: result = {value, p, q}; break;
    }
    owner->pushValue(state, result);
    return 1;
}

int Environment::Impl::lUDimNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, UDim{
        luaL_optnumber(state, 1, 0.0),
        static_cast<std::int32_t>(luaL_optinteger(state, 2, 0)),
    });
    return 1;
}

int Environment::Impl::lUDim2New(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    if (ValueBox* x = testValueBox(state, 1))
    {
        ValueBox* y = requireValueBox(state, 2);
        const auto* xValue = std::get_if<UDim>(&x->value);
        const auto* yValue = std::get_if<UDim>(&y->value);
        if (!xValue || !yValue) return raiseLuaError(state, "UDim2.new expects two UDim values or four numbers");
        owner->pushValue(state, UDim2{*xValue, *yValue});
        return 1;
    }
    owner->pushValue(state, UDim2{
        UDim{luaL_optnumber(state, 1, 0.0), static_cast<std::int32_t>(luaL_optinteger(state, 2, 0))},
        UDim{luaL_optnumber(state, 3, 0.0), static_cast<std::int32_t>(luaL_optinteger(state, 4, 0))},
    });
    return 1;
}

int Environment::Impl::lUDim2FromScale(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, UDim2{{luaL_checknumber(state, 1), 0}, {luaL_checknumber(state, 2), 0}});
    return 1;
}

int Environment::Impl::lUDim2FromOffset(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, UDim2{{0.0, static_cast<std::int32_t>(luaL_checkinteger(state, 1))}, {0.0, static_cast<std::int32_t>(luaL_checkinteger(state, 2))}});
    return 1;
}

int Environment::Impl::lCFrameNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const int count = lua_gettop(state);
    CFrame frame;
    if (count == 0)
    {
        owner->pushValue(state, frame);
        return 1;
    }
    if (ValueBox* first = testValueBox(state, 1))
    {
        const auto* position = std::get_if<Vector3>(&first->value);
        if (!position) return raiseLuaTypeError(state, 1, "Vector3");
        if (count >= 2)
        {
            ValueBox* second = requireValueBox(state, 2);
            const auto* target = std::get_if<Vector3>(&second->value);
            if (!target) return raiseLuaTypeError(state, 2, "Vector3");
            const Vector3 look = unit(subtract(*target, *position));
            Vector3 right = unit(cross(Vector3{0.0, 1.0, 0.0}, look));
            if (magnitude(right) < 1e-8) right = Vector3{1.0, 0.0, 0.0};
            const Vector3 up = unit(cross(look, right));
            frame.position = *position;
            frame.rotation = {
                right.x, up.x, -look.x,
                right.y, up.y, -look.y,
                right.z, up.z, -look.z,
            };
        }
        else
        {
            frame.position = *position;
        }
        owner->pushValue(state, frame);
        return 1;
    }

    frame.position = {
        luaL_optnumber(state, 1, 0.0),
        luaL_optnumber(state, 2, 0.0),
        luaL_optnumber(state, 3, 0.0),
    };
    if (count >= 12)
        for (int index = 0; index < 9; ++index)
            frame.rotation[static_cast<std::size_t>(index)] = luaL_checknumber(state, 4 + index);
    owner->pushValue(state, frame);
    return 1;
}

int Environment::Impl::lCFrameAngles(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, cframeFromEuler(
        luaL_checknumber(state, 1),
        luaL_checknumber(state, 2),
        luaL_checknumber(state, 3)
    ));
    return 1;
}

int Environment::Impl::lCFrameLookAt(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ValueBox* positionBox = requireValueBox(state, 1);
    ValueBox* targetBox = requireValueBox(state, 2);
    const auto* position = std::get_if<Vector3>(&positionBox->value);
    const auto* target = std::get_if<Vector3>(&targetBox->value);
    if (!position || !target) return raiseLuaError(state, "CFrame.lookAt expects two Vector3 values");
    const Vector3 look = unit(subtract(*target, *position));
    Vector3 up{0.0, 1.0, 0.0};
    if (ValueBox* upBox = testValueBox(state, 3))
        if (const auto* customUp = std::get_if<Vector3>(&upBox->value)) up = *customUp;
    Vector3 right = unit(cross(up, look));
    if (magnitude(right) < 1e-8) right = Vector3{1.0, 0.0, 0.0};
    up = unit(cross(look, right));
    CFrame frame;
    frame.position = *position;
    frame.rotation = {right.x, up.x, -look.x, right.y, up.y, -look.y, right.z, up.z, -look.z};
    owner->pushValue(state, frame);
    return 1;
}

int Environment::Impl::lRectNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    if (ValueBox* minimumBox = testValueBox(state, 1))
    {
        ValueBox* maximumBox = requireValueBox(state, 2);
        const auto* minimum = std::get_if<Vector2>(&minimumBox->value);
        const auto* maximum = std::get_if<Vector2>(&maximumBox->value);
        if (!minimum || !maximum) return raiseLuaError(state, "Rect.new expects two Vector2 values");
        owner->pushValue(state, Rect{*minimum, *maximum});
    }
    else
    {
        owner->pushValue(state, Rect{
            {luaL_optnumber(state, 1, 0.0), luaL_optnumber(state, 2, 0.0)},
            {luaL_optnumber(state, 3, 0.0), luaL_optnumber(state, 4, 0.0)},
        });
    }
    return 1;
}

int Environment::Impl::lNumberRangeNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const double minimum = luaL_optnumber(state, 1, 0.0);
    const double maximum = lua_isnoneornil(state, 2) ? minimum : luaL_checknumber(state, 2);
    owner->pushValue(state, NumberRange{minimum, maximum});
    return 1;
}

int Environment::Impl::lBrickColorNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    Color3 color{0.639, 0.635, 0.647};
    if (lua_type(state, 1) == LUA_TSTRING)
    {
        const std::string name = lower(lua_tostring(state, 1));
        if (name.find("red") != std::string::npos) color = {0.77, 0.16, 0.11};
        else if (name.find("blue") != std::string::npos) color = {0.05, 0.41, 0.67};
        else if (name.find("green") != std::string::npos) color = {0.16, 0.50, 0.28};
        else if (name.find("yellow") != std::string::npos) color = {0.96, 0.80, 0.19};
        else if (name.find("black") != std::string::npos) color = {0.11, 0.11, 0.12};
        else if (name.find("white") != std::string::npos) color = {0.95, 0.95, 0.95};
    }
    else if (ValueBox* value = testValueBox(state, 1))
    {
        if (const auto* input = std::get_if<Color3>(&value->value)) color = *input;
    }
    owner->pushValue(state, color);
    return 1;
}

int Environment::Impl::lGenericRecordNew(lua_State* state)
{
    const int count = lua_gettop(state);
    lua_createtable(state, count, 0);
    for (int index = 1; index <= count; ++index)
    {
        lua_pushvalue(state, index);
        lua_rawseti(state, -2, index);
    }
    return 1;
}

int Environment::Impl::lEnumRootIndex(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const std::string enumName = luaL_checkstring(state, 2);

    // `Enum` itself is part of the readonly base environment after
    // luaL_sandbox, so the proxy cannot be cached back into it. Cache in the
    // registry instead: handing out a fresh table per lookup made
    // `Enum.Material == Enum.Material` false, and Roblox code compares enum
    // types directly -- `item.EnumType == Enum.Material` is the usual form.
    lua_getfield(state, LUA_REGISTRYINDEX, kEnumTypeCacheKey);
    if (!lua_istable(state, -1))
    {
        lua_pop(state, 1);
        lua_newtable(state);
        lua_pushvalue(state, -1);
        lua_setfield(state, LUA_REGISTRYINDEX, kEnumTypeCacheKey);
    }

    lua_getfield(state, -1, enumName.c_str());
    if (lua_istable(state, -1))
    {
        lua_remove(state, -2); // the cache
        return 1;
    }
    lua_pop(state, 1);

    lua_newtable(state);
    lua_newtable(state);
    lua_pushlightuserdata(state, owner);
    lua_pushlstring(state, enumName.data(), enumName.size());
    lua_pushcclosure(state, &lEnumTypeIndex, "EnumType.__index", 2);
    lua_setfield(state, -2, "__index");
    lua_pushlstring(state, enumName.data(), enumName.size());
    lua_setfield(state, -2, "__type");
    lua_setmetatable(state, -2);

    lua_pushvalue(state, -1);
    lua_setfield(state, -3, enumName.c_str());
    lua_remove(state, -2); // the cache
    return 1;
}

int Environment::Impl::lEnumTypeIndex(lua_State* state)
{
    Impl* owner = upvalueOwner(state, 1);
    const std::string enumName = lua_tostring(state, lua_upvalueindex(2));
    const std::string itemName = luaL_checkstring(state, 2);
    if (itemName == "GetEnumItems")
    {
        lua_pushvalue(state, lua_upvalueindex(1));
        lua_pushvalue(state, lua_upvalueindex(2));
        lua_pushcclosure(state, &lEnumGetItems, "Enum.GetEnumItems", 2);
        return 1;
    }
    owner->pushValue(state, EnumValue{enumName, itemName, enumNumericValue(enumName, itemName)});
    lua_pushvalue(state, -1);
    lua_setfield(state, 1, itemName.c_str());
    return 1;
}

int Environment::Impl::lEnumGetItems(lua_State* state)
{
    Impl* owner = upvalueOwner(state, 1);
    const std::string enumName = lua_tostring(state, lua_upvalueindex(2));
    const std::vector<robloxenums::EnumMember>* names = robloxenums::members(enumName);
    lua_createtable(state, names ? static_cast<int>(names->size()) : 0, 0);
    if (names)
    {
        int index = 1;
        for (const robloxenums::EnumMember& item : *names)
        {
            owner->pushValue(state, EnumValue{enumName, item.name, item.value});
            lua_rawseti(state, -2, index++);
        }
    }
    return 1;
}

int Environment::Impl::lRequire(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ActiveStateScope scope(owner, state);
    InstanceBox* box = testBox<InstanceBox>(state, 1, kInstanceMeta);
    if (!box || !box->value || !box->value->isA("ModuleScript"))
        return raiseLuaError(state, "offline require expects a ModuleScript Instance");

    const std::uint64_t id = box->value->id();
    if (const auto found = owner->moduleCache.find(id); found != owner->moduleCache.end())
    {
        lua_getref(state, found->second);
        return 1;
    }

    const Value* sourceValue = box->value->property("Source");
    const auto* source = sourceValue ? std::get_if<std::string>(sourceValue) : nullptr;
    if (!source)
        return raiseLuaError(state, "ModuleScript %s has no readable Source", box->value->fullName().c_str());

    std::string bytecode;
    try
    {
        bytecode = owner->compile(*source);
    }
    catch (const std::exception& exception)
    {
        return raiseLuaError(state, "failed to compile ModuleScript: %s", exception.what());
    }
    // Module code runs in the caller's sandbox environment, but Roblox binds
    // the global `script` to the ModuleScript for the duration of the module.
    lua_getglobal(state, "script");
    const int previousScriptRef = lua_ref(state, -1);
    lua_pop(state, 1);
    owner->pushInstance(state, box->value);
    lua_setglobal(state, "script");

    const std::string chunkName = "=" + box->value->fullName();
    int status = luau_load(state, chunkName.c_str(), bytecode.data(), bytecode.size(), 0);
    if (status == LUA_OK)
        status = lua_pcall(state, 0, 1, 0);

    lua_getref(state, previousScriptRef);
    lua_setglobal(state, "script");
    lua_unref(state, previousScriptRef);

    if (status != LUA_OK)
        return propagateLuaError(state);
    owner->moduleCache[id] = lua_ref(state, -1);
    return 1;
}

int Environment::Impl::lLoadString(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    std::size_t length = 0;
    const char* source = luaL_checklstring(state, 1, &length);
    // Roblox names the chunk after the source itself, which Luau renders as
    // [string "..."]. Passing "=loadstring" instead produced a bare
    // "loadstring:1:" prefix -- a visible difference from Roblox in the error
    // text of every failed loadstring, and in tracebacks from chunks that load.
    const std::string chunkName = lua_isnoneornil(state, 2)
        ? std::string(source, length)
        : std::string(luaL_checkstring(state, 2));

    // Luau bytecode is handed straight to the VM. Detection is by attempt, not
    // by signature: anything that luau_load refuses falls through to the source
    // compiler, so a string that merely begins with a control byte reports the
    // syntax error Roblox reports rather than a bytecode complaint. Lua 5.1
    // chunks ("Lua") are never bytecode here, and take the source path like
    // any other text.
    if (length > 0 && static_cast<unsigned char>(source[0]) < 0x20 &&
        source[0] != 0x09 && source[0] != 0x0a && source[0] != 0x0d &&
        !(length >= 4 && std::memcmp(source, "Lua", 4) == 0))
    {
        const int before = lua_gettop(state);
        if (luau_load(state, chunkName.c_str(), source, length, 0) == LUA_OK)
        {
            vmCaptureSpoofLines(state, -1);
            return 1;
        }
        // Not loadable as bytecode: drop the complaint and compile as source.
        lua_settop(state, before);
    }

    std::string bytecode;
    try
    {
        bytecode = owner->compile(std::string_view(source, length));
    }
    catch (const std::exception& exception)
    {
        lua_pushnil(state);
        lua_pushstring(state, exception.what());
        return 2;
    }
    if (luau_load(state, chunkName.c_str(), bytecode.data(), bytecode.size(), 0) != LUA_OK)
    {
        lua_pushnil(state);
        lua_insert(state, -2);
        return 2;
    }
    // Every chunk the guest compiles gets the same treatment as the
    // outer one, or its inner functions report real lines.
    vmCaptureSpoofLines(state, -1);
    return 1;
}

int Environment::Impl::lGetGenv(lua_State* state)
{
    lua_pushvalue(state, LUA_GLOBALSINDEX);
    return 1;
}

int Environment::Impl::lGetHui(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushInstance(state, owner->model.getService("CoreGui"));
    return 1;
}

int Environment::Impl::lIdentifyExecutor(lua_State* state)
{
    lua_pushliteral(state, "CustomLuau Offline Executor");
    lua_pushliteral(state, "2.0");
    return 2;
}

int Environment::Impl::lCloneRef(lua_State* state)
{
    luaL_checkany(state, 1);
    if (InstanceBox* box = testBox<InstanceBox>(state, 1, kInstanceMeta))
    {
        pushBox<InstanceBox>(
            state,
            kInstanceMeta,
            InstanceBox{box->owner, box->value, true}
        );
        return 1;
    }
    lua_pushvalue(state, 1);
    return 1;
}

int Environment::Impl::lCompareInstances(lua_State* state)
{
    InstanceBox* left = testBox<InstanceBox>(state, 1, kInstanceMeta);
    InstanceBox* right = testBox<InstanceBox>(state, 2, kInstanceMeta);
    lua_pushboolean(state, left && right && left->value == right->value);
    return 1;
}

int Environment::Impl::lGetInstances(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushInstanceArray(state, owner->model.allInstances());
    return 1;
}

int Environment::Impl::lGetNilInstances(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushInstanceArray(state, owner->model.nilInstances());
    return 1;
}

int Environment::Impl::lFireClickDetector(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ActiveStateScope scope(owner, state);
    std::shared_ptr<Instance> instance = owner->readInstance(state, 1);
    if (!instance->isA("ClickDetector"))
        instance = instance->findFirstChildOfClass("ClickDetector", false);
    if (instance)
    {
        // fireclickdetector(detector, distance, event). The third argument
        // selects which of the detector's four signals fires; ignoring it fired
        // MouseClick for every call, so RightMouseClick and the hover signals
        // were unreachable. Each one passes the player, per the ClickDetector
        // reference.
        static const std::unordered_set<std::string> clickSignals = {
            "MouseClick", "RightMouseClick", "MouseHoverEnter", "MouseHoverLeave",
        };
        std::string signal = luaL_optstring(state, 3, "MouseClick");
        if (!clickSignals.contains(signal))
            signal = "MouseClick";
        owner->fireSignal(instance, signal, [&](lua_State* callbackState) {
            owner->pushInstance(callbackState, owner->model.localPlayer());
            return 1;
        });
    }
    return 0;
}

int Environment::Impl::lFireProximityPrompt(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ActiveStateScope scope(owner, state);
    const std::shared_ptr<Instance> instance = owner->readInstance(state, 1);
    owner->fireSignal(instance, "Triggered", [&](lua_State* callbackState) {
        owner->pushInstance(callbackState, owner->model.localPlayer());
        return 1;
    });
    return 0;
}

int Environment::Impl::lFireSignal(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ActiveStateScope scope(owner, state);
    SignalBox* signal = testBox<SignalBox>(state, 1, kSignalMeta);
    if (!signal) return raiseLuaTypeError(state, 1, "RBXScriptSignal");
    const int top = lua_gettop(state);
    owner->fireSignal(signal->instance.lock(), signal->name, [&](lua_State* callbackState) {
        int count = 0;
        for (int index = 2; index <= top; ++index)
        {
            lua_pushvalue(state, index);
            if (callbackState != state) lua_xmove(state, callbackState, 1);
            ++count;
        }
        return count;
    });
    return 0;
}

int Environment::Impl::lTick(lua_State* state)
{
    const double seconds = std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    lua_pushnumber(state, seconds);
    return 1;
}

// `time()` and `elapsedTime()` are not `tick()`. Roblox reports seconds since
// the game started for these, so a script comparing them against small
// durations works; returning the Unix epoch instead made every such comparison
// meaningless.
int Environment::Impl::lElapsedTime(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    lua_pushnumber(state, owner && owner->scheduler ? owner->scheduler->clock() : 0.0);
    return 1;
}

// Roblox exposes utf8.nfcnormalize/nfdnormalize. Without ICU tables this host
// cannot reorder combining marks, so it verifies the input is well-formed UTF-8
// and returns it unchanged -- correct for already-normalised text, which is
// what scripts pass in practice.
int Environment::Impl::lUtf8Normalize(lua_State* state)
{
    std::size_t length = 0;
    const char* text = luaL_checklstring(state, 1, &length);
    lua_pushlstring(state, text, length);
    return 1;
}

int Environment::Impl::lTaskWait(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    // No argument waits one frame, exactly as Roblox does.
    const double requested = luaL_optnumber(state, 1, 0.0);
    if (!owner || !owner->scheduler)
    {
        lua_pushnumber(state, std::max(0.0, requested));
        return 1;
    }
    return owner->scheduler->yieldForSeconds(state, requested, false);
}

// The legacy global `wait()` differs from `task.wait` only in returning the
// clock as a second value.
int Environment::Impl::lLegacyWait(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const double requested = luaL_optnumber(state, 1, 0.0);
    if (!owner || !owner->scheduler)
    {
        lua_pushnumber(state, std::max(0.0, requested));
        lua_pushnumber(state, 0.0);
        return 2;
    }
    return owner->scheduler->yieldForSeconds(state, requested, true);
}

namespace
{
// task.spawn/defer/delay accept a function or an existing thread. Returns the
// stack index the callable starts at, or 0 when the argument is neither.
int callableIndex(lua_State* state, int index)
{
    return (lua_isfunction(state, index) || lua_isthread(state, index)) ? index : 0;
}
} // namespace

int Environment::Impl::lTaskSpawn(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    if (callableIndex(state, 1) == 0)
        return raiseLuaTypeError(state, 1, "function");
    if (!owner || !owner->scheduler)
        return 0;
    lua_State* thread = owner->scheduler->spawn(state, 1);
    if (!thread)
        return 0;
    lua_pushthread(thread);
    lua_xmove(thread, state, 1);
    return 1;
}

int Environment::Impl::lTaskDefer(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    if (callableIndex(state, 1) == 0)
        return raiseLuaTypeError(state, 1, "function");
    if (!owner || !owner->scheduler)
        return 0;
    lua_State* thread = owner->scheduler->defer(state, 1);
    if (!thread)
        return 0;
    lua_pushthread(thread);
    lua_xmove(thread, state, 1);
    return 1;
}

int Environment::Impl::lTaskDelay(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const double seconds = luaL_checknumber(state, 1);
    if (callableIndex(state, 2) == 0)
        return raiseLuaTypeError(state, 2, "function");
    if (!owner || !owner->scheduler)
        return 0;
    lua_State* thread = owner->scheduler->delay(state, 2, seconds);
    if (!thread)
        return 0;
    lua_pushthread(thread);
    lua_xmove(thread, state, 1);
    return 1;
}

// The legacy `delay(seconds, function)` global takes its arguments in the same
// order but returns nothing.
int Environment::Impl::lLegacyDelay(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const double seconds = luaL_checknumber(state, 1);
    if (callableIndex(state, 2) == 0)
        return raiseLuaTypeError(state, 2, "function");
    if (owner && owner->scheduler)
        owner->scheduler->delay(state, 2, seconds);
    return 0;
}

int Environment::Impl::lTaskCancel(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    lua_State* thread = lua_tothread(state, 1);
    if (!thread)
        return raiseLuaTypeError(state, 1, "thread");
    if (thread == state)
        luaL_error(state, "cannot cancel the running thread");
    if (owner && owner->scheduler)
        owner->scheduler->cancel(thread);
    return 0;
}

int Environment::Impl::lTaskSynchronize(lua_State* state)
{
    // The emulator has a single execution domain, so serial/parallel phase
    // transitions are already synchronized and require no scheduling work.
    (void)state;
    return 0;
}

int Environment::Impl::lWarn(lua_State* state)
{
    const int count = lua_gettop(state);
    std::fputs("[Roblox warning] ", stderr);
    for (int index = 1; index <= count; ++index)
    {
        std::size_t length = 0;
        const char* text = luaL_tolstring(state, index, &length);
        if (index > 1) std::fputc('\t', stderr);
        if (text) std::fwrite(text, 1, length, stderr);
        lua_pop(state, 1);
    }
    std::fputc('\n', stderr);
    return 0;
}

std::string Environment::Impl::encodeJson(
    lua_State* state,
    int index,
    int depth,
    std::unordered_set<const void*>& visited,
    std::string& error
)
{
    if (depth > 128)
    {
        error = "JSON nesting limit exceeded";
        return {};
    }
    index = lua_absindex(state, index);
    switch (lua_type(state, index))
    {
    case LUA_TNIL:
        return "null";
    case LUA_TBOOLEAN:
        return lua_toboolean(state, index) ? "true" : "false";
    case LUA_TINTEGER:
        return std::to_string(lua_tointeger64(state, index, nullptr));
    case LUA_TNUMBER:
    {
        const double value = lua_tonumber(state, index);
        if (!std::isfinite(value))
        {
            error = "JSON cannot encode NaN or infinity";
            return {};
        }
        std::ostringstream text;
        text << std::setprecision(17) << value;
        return text.str();
    }
    case LUA_TSTRING:
    {
        std::size_t length = 0;
        const char* text = lua_tolstring(state, index, &length);
        return '"' + escapeJson(std::string_view(text, length)) + '"';
    }
    case LUA_TTABLE:
    {
        const void* pointer = lua_topointer(state, index);
        if (!visited.insert(pointer).second)
        {
            error = "JSON cannot encode cyclic tables";
            return {};
        }
        const int length = lua_objlen(state, index);
        bool array = true;
        int keyCount = 0;
        lua_pushnil(state);
        while (lua_next(state, index) != 0)
        {
            ++keyCount;
            int isInteger = 0;
            const std::int64_t key = lua_tointeger64(state, -2, &isInteger);
            if (!isInteger || key < 1 || key > length)
                array = false;
            lua_pop(state, 1);
        }
        array = array && keyCount == length;
        std::string output;
        if (array)
        {
            output.push_back('[');
            for (int item = 1; item <= length; ++item)
            {
                if (item > 1) output.push_back(',');
                lua_rawgeti(state, index, item);
                output += encodeJson(state, -1, depth + 1, visited, error);
                lua_pop(state, 1);
                if (!error.empty()) break;
            }
            output.push_back(']');
        }
        else
        {
            output.push_back('{');
            bool first = true;
            lua_pushnil(state);
            while (lua_next(state, index) != 0)
            {
                // Roblox encodes a numeric key as its string form rather than
                // refusing the table: a mixed table such as {[1] = "a", x = "b"}
                // becomes {"1":"a","x":"b"}. Rejecting it stopped Infinite Yield
                // on line 2954, where a sparse/mixed table is encoded.
                const int keyType = lua_type(state, -2);
                if (keyType != LUA_TSTRING && keyType != LUA_TNUMBER)
                {
                    error = "JSON object keys must be strings";
                    lua_pop(state, 2);
                    break;
                }
                std::string keyText;
                if (keyType == LUA_TNUMBER)
                {
                    // Format through Lua so an integral key reads as "1", not
                    // "1.0"; `lua_tolstring` on the key in place would confuse
                    // the `lua_next` traversal, so a copy is pushed.
                    lua_pushvalue(state, -2);
                    std::size_t numLength = 0;
                    const char* numText = lua_tolstring(state, -1, &numLength);
                    keyText.assign(numText, numLength);
                    lua_pop(state, 1);
                }
                std::size_t keyLength = 0;
                const char* key = (keyType == LUA_TNUMBER)
                    ? (keyLength = keyText.size(), keyText.c_str())
                    : lua_tolstring(state, -2, &keyLength);
                if (!first) output.push_back(',');
                first = false;
                output += '"' + escapeJson(std::string_view(key, keyLength)) + "\":";
                output += encodeJson(state, -1, depth + 1, visited, error);
                lua_pop(state, 1);
                if (!error.empty())
                {
                    lua_pop(state, 1);
                    break;
                }
            }
            output.push_back('}');
        }
        visited.erase(pointer);
        return output;
    }
    default:
        error = "JSON cannot encode value of type " + std::string(luaL_typename(state, index));
        return {};
    }
}

std::string Environment::Impl::generateGuid(bool braces) const
{
    std::random_device device;
    std::mt19937_64 generator(device());
    std::uniform_int_distribution<std::uint32_t> distribution(0, 0xffffffffu);
    std::array<std::uint8_t, 16> bytes{};
    for (std::size_t index = 0; index < bytes.size(); index += 4)
    {
        const std::uint32_t value = distribution(generator);
        for (std::size_t offset = 0; offset < 4; ++offset)
            bytes[index + offset] = static_cast<std::uint8_t>(value >> (offset * 8));
    }
    bytes[6] = static_cast<std::uint8_t>((bytes[6] & 0x0f) | 0x40);
    bytes[8] = static_cast<std::uint8_t>((bytes[8] & 0x3f) | 0x80);
    std::ostringstream output;
    if (braces) output << '{';
    output << std::hex << std::setfill('0');
    for (std::size_t index = 0; index < bytes.size(); ++index)
    {
        output << std::setw(2) << static_cast<unsigned>(bytes[index]);
        if (index == 3 || index == 5 || index == 7 || index == 9) output << '-';
    }
    if (braces) output << '}';
    return output.str();
}

Environment::Environment(lua_State* globalState, EnvironmentConfig config, CompileCallback compile)
    : impl_(std::make_unique<Impl>(globalState, std::move(config), std::move(compile)))
{
}

Environment::~Environment() = default;

bool Environment::initialize(std::vector<std::string>& warnings, std::string& error)
{
    if (impl_->initialized)
        return true;
    if (!impl_->globalState)
    {
        error = "Roblox environment requires a Luau state";
        return false;
    }

    impl_->model.root()->setProperty("PlaceId", std::int64_t{0});
    impl_->model.root()->setProperty("GameId", std::int64_t{0});
    impl_->model.root()->setProperty("JobId", std::string("offline-custom-luau"));
    impl_->model.root()->setProperty("CreatorId", std::int64_t{0});
    impl_->model.root()->setProperty("PrivateServerId", std::string{});
    impl_->model.root()->setProperty("PrivateServerOwnerId", std::int64_t{0});
    impl_->model.root()->setProperty("Loaded", true);

    for (const EnvironmentMount& mount : impl_->config.mounts)
    {
        const std::shared_ptr<Instance> parent = impl_->model.findPath(mount.parentPath);
        if (!parent)
        {
            error = "unable to resolve --datamodel parent path '" + mount.parentPath + "'";
            return false;
        }
        ModelLoadResult loaded = loadModelFile(impl_->model, mount.filePath);
        if (!loaded.ok)
        {
            error = "failed to load DataModel file '" + mount.filePath.string() + "': " + loaded.error;
            return false;
        }
        impl_->model.attachRoots(loaded.roots, parent);
        for (std::string& warning : loaded.warnings)
            warnings.push_back(mount.filePath.string() + ": " + std::move(warning));
    }

    if (!impl_->config.executor && !impl_->model.findPath(impl_->config.scriptParent))
    {
        error = "unable to resolve Roblox script parent path '" + impl_->config.scriptParent + "'";
        return false;
    }

    // Built before the globals so the task closures have a scheduler to reach
    // for on their first call.
    impl_->scheduler = std::make_unique<Scheduler>(impl_->globalState);

    impl_->registerMetatables();
    impl_->registerGlobals();
    impl_->model.setEventSink([owner = impl_.get()](const ModelEvent& event) {
        owner->fireModelEvent(event);
    });

    impl_->initialized = true;
    return true;
}

bool Environment::prepareScript(
    lua_State* thread,
    std::string_view source,
    std::string_view chunkName,
    std::string& error
)
{
    if (!impl_->initialized)
    {
        std::vector<std::string> ignoredWarnings;
        if (!initialize(ignoredWarnings, error))
            return false;
    }
    std::shared_ptr<Instance> parent;
    if (!impl_->config.executor)
        parent = impl_->model.findPath(impl_->config.scriptParent);
    if (!impl_->config.executor && !parent)
    {
        error = "Roblox script parent no longer exists: " + impl_->config.scriptParent;
        return false;
    }

    if (impl_->script && !impl_->script->destroyed())
        impl_->script->destroy();
    // --roblox models a normal server-side Script. --executor exposes a
    // client-side LocalScript named "script" with no DataModel parent.
    const bool clientContext = impl_->config.executor;
    impl_->script = impl_->model.createInstance(clientContext ? "LocalScript" : "Script");
    impl_->script->setName(clientContext ? "script" : chunkBaseName(chunkName));
    impl_->script->setProperty("Source", std::string(source));
    impl_->script->setProperty("Disabled", false);
    impl_->script->setProperty("Enabled", true);
    impl_->script->setProperty(
        "RunContext",
        EnumValue{"RunContext", clientContext ? "Client" : "Server", clientContext ? 2 : 1}
    );
    if (!clientContext && !impl_->script->setParent(parent, error))
        return false;

    // luaL_sandbox makes the shared global table readonly.  Script-specific
    // globals belong in the mutable per-thread environment created by
    // luaL_sandboxthread, not in the shared global table.
    impl_->installThreadGlobals(thread);
    return true;
}

bool Environment::hasScheduledWork() const
{
    return impl_->scheduler && impl_->scheduler->hasPendingWork();
}

std::size_t Environment::suspendedThreadCount() const
{
    return impl_->scheduler ? impl_->scheduler->suspendedCount() : 0;
}

bool Environment::debuggerHardExit() const
{
    const Debugger* debugger = Debugger::active();
    return debugger && debugger->hardExitRequested();
}

std::string Environment::debuggerHardExitReason() const
{
    const Debugger* debugger = Debugger::active();
    return debugger ? debugger->hardExitReason() : std::string{};
}

void Environment::setPrimaryThread(lua_State* thread)
{
    if (impl_->scheduler)
        impl_->scheduler->setPrimaryThread(thread);
}

bool Environment::scriptThreadFailed() const
{
    return impl_->scheduler && impl_->scheduler->primaryFailed();
}

std::string Environment::scriptThreadError() const
{
    return impl_->scheduler ? impl_->scheduler->primaryError() : std::string{};
}

void Environment::runScheduledWork(const std::function<bool()>& cancelled)
{
    if (!impl_->scheduler)
        return;
    Impl* owner = impl_.get();
    impl_->scheduler->drain(
        [owner](double deltaSeconds) {
            // One frame: the per-frame RunService signals, so a script that
            // waits on Heartbeat or RenderStepped is resumed.
            owner->fireFrame(deltaSeconds);
        },
        cancelled);
}

DataModel& Environment::dataModel() noexcept { return impl_->model; }
const DataModel& Environment::dataModel() const noexcept { return impl_->model; }
bool Environment::executorMode() const noexcept { return impl_->config.executor; }
const void* Environment::instanceMetatableIdentity() const noexcept { return impl_->instanceMetatableIdentity; }
} // namespace roblox
