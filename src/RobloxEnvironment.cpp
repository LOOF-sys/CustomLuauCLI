#include "RobloxEnvironment.hpp"
#include "VmCapture.hpp"
#include "RobloxEnumTable.hpp"
#include "RobloxClassTable.hpp"
#include "UnicodeNormTable.hpp"
#include "GraphemeBreakTable.hpp"

#include "Digest.hpp"
#include "RobloxDebugger.hpp"
#include "ExecutorEnvironment.hpp"
#include "HttpClient.hpp"
#include "RobloxModelLoader.hpp"
#include "RobloxScheduler.hpp"
#include "SymbolicEngine.hpp"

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

// Real Zstd. Already a dependency of this project -- the raw HTTP transport
// decodes zstd content-encoding with it -- so EncodingService can use the same
// codec the real client does instead of a stand-in container.
#include <zstd.h>
#include <deque>
#include <filesystem>
#include <cerrno>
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
constexpr const char* kRandomMeta = "CustomLuau.Roblox.Random";
constexpr const char* kInstanceHandleMeta = "CustomLuau.Roblox.InstanceHandle";
constexpr const char* kSecretMeta = "CustomLuau.Roblox.Secret";
constexpr const char* kConnectionMeta = "CustomLuau.Roblox.Connection";

// Luau 0.731 declares its error helpers as void because they never return.
// Keep callbacks int-valued without relying on the Lua 5.1/LuaJIT-style int
// declarations used by some compatibility headers.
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

// The same, but with no "chunk:line:" in front of it. A few of Roblox's own
// messages carry no position -- the palette one is compared verbatim by a
// sample, so the prefix luaL_error adds would fail the comparison.
[[noreturn]] inline int raiseBareLuaError(lua_State* state, const std::string& message)
{
    if (vmCaptureWantsEnvironmentErrors())
        vmCaptureNoteEnvironmentError(state, message.c_str());
    lua_pushlstring(state, message.data(), message.size());
    lua_error(state);
}

// *** ROBLOX CHECKS THE MEMBER KEY ITSELF, SO THERE IS NO "to '__index'" IN THE
// MESSAGE. *** Measured 2026-08-30 (probe RAWIDX1) across 18 types -- 15
// datatypes, Instance, Enum and EnumItem -- every one of which answers
//
//     invalid argument #2 (string expected, got table)
//
// where luaL_checkstring produces "invalid argument #2 to '__index' (string
// expected, got table)". The trailing metamethod name is a Luau artifact: it
// comes from the debug name of the running C function, and it advertises that
// the member lookup is a Lua metamethod at all. A client's datatypes are
// userdata bound in C++ and never name __index or __newindex.
//
// A NUMBER key splits the types in two, and the split is exactly the quoted /
// bare split of the missing-member message (15/15 in the same capture):
//
//   bare   -- Vector3, Vector2, CFrame, Color3, UDim2, Ray, Region3
//             REFUSE a number: "invalid argument #2 (string expected, got number)"
//   quoted -- UDim, Rect, NumberRange, TweenInfo, PhysicalProperties,
//             NumberSequence, ColorSequence, BrickColor
//             COERCE it and report the miss: "'1' is not a valid member of UDim"
//
// so callers pass usesQuotedMemberError(typeName) as coerceNumber rather than
// keeping a second list that could drift from the first. Instance, Enum and
// EnumItem coerce too, but with their own message shapes, and pass true.
[[nodiscard]] inline std::string checkMemberKey(lua_State* state, int index, bool coerceNumber)
{
    const int type = lua_type(state, index);
    // luaL_checkstring coerces a number to a string in place, which is what the
    // coercing family wants and is how every one of these read before.
    if (type == LUA_TSTRING || (coerceNumber && type == LUA_TNUMBER))
        return luaL_checkstring(state, index);
    raiseBareLuaError(state, "invalid argument #" + std::to_string(index)
        + " (string expected, got " + luaL_typename(state, index) + ")");
}

[[noreturn]] int raiseLuaTypeError(lua_State* state, int argument, const char* expectedType)
{
    luaL_typeerror(state, argument, expectedType);
}

// *** A MISSING INSTANCE-METHOD ARGUMENT HAS ITS OWN WORDING. *** A client does
// not use Luau's "missing argument #2 to 'X' (string expected)" for these: it
// counts the argument WITHOUT self and carries no position prefix. Measured
// across seven methods 2026-08-30 (probe ARGMISS1):
//
//     part:FindFirstChild()          Argument 1 missing or nil
//     part:WaitForChild()            Argument 1 missing or nil
//     part:IsA()                     Argument 1 missing or nil
//     part:FindFirstChildOfClass()   Argument 1 missing or nil
//     game:GetService()              Argument 1 missing or nil
//     part:GetAttribute()            Argument 1 missing or nil
//     part:SetAttribute()            Argument 1 missing or nil
//
// IsA and GetService already answered this way here; the rest used the Luau
// form, so the host was inconsistent with itself as well as with a client.
//
// Instance.new() is deliberately NOT one of these -- it is a static rather than
// an instance method and keeps Luau's wording, which a client also does.
std::string checkMethodString(lua_State* state, int index)
{
    if (lua_isnoneornil(state, index))
        raiseBareLuaError(state,
            "Argument " + std::to_string(index - 1) + " missing or nil");
    return luaL_checkstring(state, index);
}

// Roblox reports these argument errors without the "to '<function>'" clause
// luaL_typeerror adds. Keeping the clause also leaked emulator-internal closure
// names -- 'RobloxValue.method' and '__newindex' -- which do not exist on
// Roblox and are a direct tamper tell. luaL_typename honours the __type
// metafield, so a datatype argument still reports its Roblox type name.
[[noreturn]] int raiseArgumentError(lua_State* state, int argument, const char* expectedType)
{
    raiseLuaError(state, "invalid argument #%d (%s expected, got %s)",
        argument, expectedType, luaL_typename(state, argument));
}

// The ABSENT case of the same convention. Roblox keeps luaL's two sentences --
// "missing" when the argument is not there at all, "invalid" when it is there
// and wrong -- but drops the "to '<function>'" clause from both. Measured
// 2026-08-30 (probe RNDARG1) on Random's methods:
//
//     r:NextInteger()        missing argument #2 (number expected)
//     r:NextInteger(1)       missing argument #3 (number expected)
//     r:NextInteger("a","b") invalid argument #2 (number expected, got string)
//     r:NextNumber(1, "x")   invalid argument #3 (number expected, got string)
//
// The CONSTRUCTOR is the exception and does name itself -- Random.new("x") is
// "invalid argument #1 to 'new' (number expected, got string)", which this host
// already matched -- so the clause is dropped per member, not per type.
[[noreturn]] void raiseMissingArgument(lua_State* state, int argument, const char* expectedType)
{
    raiseLuaError(state, "missing argument #%d (%s expected)", argument, expectedType);
}

// luaL_checknumber/luaL_checkinteger with Roblox's wording. lua_isnumber still
// accepts a numeric string, as luaL_checknumber does, so this changes only the
// message and not what is accepted.
double checkNumberArgumentBare(lua_State* state, int index)
{
    if (lua_type(state, index) == LUA_TNONE)
        raiseMissingArgument(state, index, "number");
    if (!lua_isnumber(state, index))
        raiseArgumentError(state, index, "number");
    return lua_tonumber(state, index);
}

lua_Integer checkIntegerArgumentBare(lua_State* state, int index)
{
    if (lua_type(state, index) == LUA_TNONE)
        raiseMissingArgument(state, index, "number");
    if (!lua_isnumber(state, index))
        raiseArgumentError(state, index, "number");
    return static_cast<lua_Integer>(lua_tointeger(state, index));
}

// FromName/FromValue argument errors carry BOTH a position prefix and the
// "to '<function>'" clause that raiseArgumentError above deliberately drops.
// That looks like an inconsistency and is not one: measured against a client in
// RBX_30, the member errors on these same objects carry NO prefix and NO clause
// while the argument errors carry both. Two conventions genuinely live side by
// side on one object, so do not normalise this onto raiseArgumentError.
//
// A MISSING argument and an explicit nil are different messages, which is why
// callers test the stack height rather than the type for the missing case.
// *** A DIFFERENT SENTENCE, AND A DIFFERENT ARGUMENT NUMBER. *** Several
// datatype constructors do not use the luaL_ wording at all. Measured on eight
// of them, RBX_121, called with NO arguments:
//
//     CFrame.Angles / fromEulerAnglesXYZ / fromEulerAnglesYXZ /
//         fromOrientation                 "Argument 3 missing or nil"
//     CFrame.fromAxisAngle                "Argument 2 missing or nil"
//     Vector3.fromAxis / fromNormalId,
//         BrickColor.palette              "Argument 1 missing or nil"
//
// *** The number is the ARITY, not the first missing slot. *** With nothing
// passed, the first offender is argument 1, and a client still says 3 -- so it
// reports the last REQUIRED argument. This scans backwards, which reproduces
// every measured row and degrades sensibly on the partly-filled calls that
// nothing has measured.
[[noreturn]] void raiseArgumentMissingOrNil(lua_State* state, int index)
{
    raiseBareLuaError(state, "Argument " + std::to_string(index) + " missing or nil");
}

void requireArguments(lua_State* state, int lastRequired)
{
    for (int index = lastRequired; index >= 1; --index)
        if (lua_isnoneornil(state, index))
            raiseArgumentMissingOrNil(state, index);
}

[[noreturn]] void raiseEnumLookupArgError(lua_State* state, bool missing, int argument,
                                          const char* function, const char* expected)
{
    if (missing)
        raiseLuaError(state, "missing argument #%d to '%s' (%s expected)",
            argument, function, expected);
    raiseLuaError(state, "invalid argument #%d to '%s' (%s expected, got %s)",
        argument, function, expected, luaL_typename(state, argument));
}

// Roblox coerces a non-number to 0 in the vector-like constructors instead of
// raising: Vector3.new("x") is "0, 0, 0" there. luaL_optnumber raises, so these
// constructors convert leniently -- numbers and numeric strings pass through,
// anything else becomes 0. Random and NumberRange deliberately keep the strict
// check, because those do error on Roblox.
double coerceNumber(lua_State* state, int index)
{
    return lua_isnumber(state, index) ? lua_tonumber(state, index) : 0.0;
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

struct SecretBox
{
    void* owner = nullptr;
    std::string name;
    std::string prefix;
    std::string suffix;
};

// Roblox's Random is Luau's PCG32 verbatim: multiplier 6364136223846793005,
// increment 105, and a two-step seed schedule. Confirmed against 100 outputs
// of `Random.new(12345):NextInteger(1, 1000000)` captured from a live client;
// all 100 reproduce exactly. std::mt19937_64 produced a valid distribution but
// a different sequence, so any script that seeds a Random and compares against
// known values -- which obfuscators use as an environment check -- could tell
// the two apart.
struct Pcg32
{
    std::uint64_t state = 0;

    std::uint32_t next()
    {
        const std::uint64_t previous = state;
        state = previous * 6364136223846793005ULL + 105ULL;
        const std::uint32_t xorshifted = static_cast<std::uint32_t>(((previous >> 18u) ^ previous) >> 27u);
        const std::uint32_t rot = static_cast<std::uint32_t>(previous >> 59u);
        return static_cast<std::uint32_t>((xorshifted >> rot) | (xorshifted << ((0u - rot) & 31u)));
    }

    void seed(std::uint64_t value)
    {
        state = 0;
        next();
        state += value;
        next();
    }

    // The [0, 1) draw math.random() uses: two 32-bit words, scaled by 2^-64.
    double nextDouble()
    {
        const std::uint32_t low = next();
        const std::uint32_t high = next();
        return std::ldexp(static_cast<double>(low | (static_cast<std::uint64_t>(high) << 32)), -64);
    }

    // NextInteger scales one draw by the span width rather than taking a
    // remainder, so the result stays unbiased and matches Roblox draw-for-draw.
    std::int64_t nextInteger(std::int64_t low, std::int64_t high)
    {
        const std::uint32_t span = static_cast<std::uint32_t>(high) - static_cast<std::uint32_t>(low);
        const std::uint64_t scaled = static_cast<std::uint64_t>(span + 1u) * next();
        return low + static_cast<std::int64_t>(scaled >> 32);
    }
};

struct RandomBox
{
    void* owner = nullptr;
    Pcg32 engine;
};

// *** InstanceHandle: A GLOBAL THIS HOST DID NOT HAVE AT ALL. *** An anti-tamper
// sample reads it, and an absent global made the call "attempt to index nil with
// 'new'" instead of the sentence a client gives. Captured 2026-08-30 (probe
// IHANDLE1) against a real client:
//
//     typeof(h)                       InstanceHandle
//     tostring(h)                     the wrapped instance's NAME
//     h:Get()                         the instance itself (rawequal to it)
//     h == part                       false  -- a handle is not its instance
//     h == InstanceHandle.new(part)   TRUE   -- two handles on one instance
//                                            compare equal, so __eq is by the
//                                            wrapped instance, not by identity
//     h.NoSuchMember                  NoSuchMember is not a valid member of
//                                     InstanceHandle       (unquoted)
//     h.Get = 1                       Get is not a valid member of InstanceHandle
//                                     -- a WRITE to a member that READS fine is
//                                     refused as "not a valid member"
//     InstanceHandle.new(part, 2)     accepted, the extra argument ignored
//     h:Get() after part:Destroy()    still the instance, so the handle keeps
//                                     it alive rather than holding a weak ref
//
// The two constructor refusals use DIFFERENT VERBS, which is the detail a guess
// gets wrong: "requires" when the argument is absent, "expects" when it is the
// wrong type.
// *** THE FONT FAMILY FOR EVERY Enum.Font ITEM, CAPTURED. *** 52 entries,
// measured 2026-08-30 (Studio harness, probe FONT1) by walking
// Enum.Font:GetEnumItems() through Font.fromEnum on a real client.
//
// The paths CANNOT be derived from the enum names, which is the whole reason
// this is a table rather than a rule:
//
//     Gotham         -> GothamSSm.json        (not Gotham.json)
//     SourceSans     -> SourceSansPro.json    (not SourceSans.json)
//     Legacy         -> LegacyArial.json
//     Bodoni         -> AccanthisADFStd.json  (nothing like the name)
//     Garamond       -> Guru.json             (nothing like the name)
//     Cartoon        -> ComicNeueAngular.json
//     Arcade         -> PressStart2P.json
//     Antique        -> RomanAntique.json
//     SciFi          -> Zekton.json
//
// ...and several items SHARE a family, differing only in weight: the four
// Gotham entries are one family at Regular/Medium/Bold/Heavy, and ArialBold is
// Arial at Bold. Enum.Font.Unknown is deliberately absent -- a client refuses
// it, and that refusal is handled at the call site.
struct FontFamilyRow
{
    std::string_view item;
    std::string_view family;
    std::string_view weight;
    std::string_view style;
};
constexpr FontFamilyRow kFontFamilies[] = {
    {"Legacy", "rbxasset://fonts/families/LegacyArial.json", "Regular", "Normal"},
    {"Arial", "rbxasset://fonts/families/Arial.json", "Regular", "Normal"},
    {"ArialBold", "rbxasset://fonts/families/Arial.json", "Bold", "Normal"},
    {"SourceSans", "rbxasset://fonts/families/SourceSansPro.json", "Regular", "Normal"},
    {"SourceSansBold", "rbxasset://fonts/families/SourceSansPro.json", "Bold", "Normal"},
    {"SourceSansLight", "rbxasset://fonts/families/SourceSansPro.json", "Light", "Normal"},
    {"SourceSansItalic", "rbxasset://fonts/families/SourceSansPro.json", "Regular", "Italic"},
    {"Bodoni", "rbxasset://fonts/families/AccanthisADFStd.json", "Regular", "Normal"},
    {"Garamond", "rbxasset://fonts/families/Guru.json", "Regular", "Normal"},
    {"Cartoon", "rbxasset://fonts/families/ComicNeueAngular.json", "Regular", "Normal"},
    {"Code", "rbxasset://fonts/families/Inconsolata.json", "Regular", "Normal"},
    {"Highway", "rbxasset://fonts/families/HighwayGothic.json", "Regular", "Normal"},
    {"SciFi", "rbxasset://fonts/families/Zekton.json", "Regular", "Normal"},
    {"Arcade", "rbxasset://fonts/families/PressStart2P.json", "Regular", "Normal"},
    {"Fantasy", "rbxasset://fonts/families/Balthazar.json", "Regular", "Normal"},
    {"Antique", "rbxasset://fonts/families/RomanAntique.json", "Regular", "Normal"},
    {"SourceSansSemibold", "rbxasset://fonts/families/SourceSansPro.json", "SemiBold", "Normal"},
    {"Gotham", "rbxasset://fonts/families/GothamSSm.json", "Regular", "Normal"},
    {"GothamMedium", "rbxasset://fonts/families/GothamSSm.json", "Medium", "Normal"},
    {"GothamBold", "rbxasset://fonts/families/GothamSSm.json", "Bold", "Normal"},
    {"GothamBlack", "rbxasset://fonts/families/GothamSSm.json", "Heavy", "Normal"},
    {"AmaticSC", "rbxasset://fonts/families/AmaticSC.json", "Regular", "Normal"},
    {"Bangers", "rbxasset://fonts/families/Bangers.json", "Regular", "Normal"},
    {"Creepster", "rbxasset://fonts/families/Creepster.json", "Regular", "Normal"},
    {"DenkOne", "rbxasset://fonts/families/DenkOne.json", "Regular", "Normal"},
    {"Fondamento", "rbxasset://fonts/families/Fondamento.json", "Regular", "Normal"},
    {"FredokaOne", "rbxasset://fonts/families/FredokaOne.json", "Regular", "Normal"},
    {"GrenzeGotisch", "rbxasset://fonts/families/GrenzeGotisch.json", "Regular", "Normal"},
    {"IndieFlower", "rbxasset://fonts/families/IndieFlower.json", "Regular", "Normal"},
    {"JosefinSans", "rbxasset://fonts/families/JosefinSans.json", "Regular", "Normal"},
    {"Jura", "rbxasset://fonts/families/Jura.json", "Regular", "Normal"},
    {"Kalam", "rbxasset://fonts/families/Kalam.json", "Regular", "Normal"},
    {"LuckiestGuy", "rbxasset://fonts/families/LuckiestGuy.json", "Regular", "Normal"},
    {"Merriweather", "rbxasset://fonts/families/Merriweather.json", "Regular", "Normal"},
    {"Michroma", "rbxasset://fonts/families/Michroma.json", "Regular", "Normal"},
    {"Nunito", "rbxasset://fonts/families/Nunito.json", "Regular", "Normal"},
    {"Oswald", "rbxasset://fonts/families/Oswald.json", "Regular", "Normal"},
    {"PatrickHand", "rbxasset://fonts/families/PatrickHand.json", "Regular", "Normal"},
    {"PermanentMarker", "rbxasset://fonts/families/PermanentMarker.json", "Regular", "Normal"},
    {"Roboto", "rbxasset://fonts/families/Roboto.json", "Regular", "Normal"},
    {"RobotoCondensed", "rbxasset://fonts/families/RobotoCondensed.json", "Regular", "Normal"},
    {"RobotoMono", "rbxasset://fonts/families/RobotoMono.json", "Regular", "Normal"},
    {"Sarpanch", "rbxasset://fonts/families/Sarpanch.json", "Regular", "Normal"},
    {"SpecialElite", "rbxasset://fonts/families/SpecialElite.json", "Regular", "Normal"},
    {"TitilliumWeb", "rbxasset://fonts/families/TitilliumWeb.json", "Regular", "Normal"},
    {"Ubuntu", "rbxasset://fonts/families/Ubuntu.json", "Regular", "Normal"},
    {"BuilderSans", "rbxasset://fonts/families/BuilderSans.json", "Regular", "Normal"},
    {"BuilderSansMedium", "rbxasset://fonts/families/BuilderSans.json", "Medium", "Normal"},
    {"BuilderSansBold", "rbxasset://fonts/families/BuilderSans.json", "Bold", "Normal"},
    {"BuilderSansExtraBold", "rbxasset://fonts/families/BuilderSans.json", "ExtraBold", "Normal"},
    {"Arimo", "rbxasset://fonts/families/Arimo.json", "Regular", "Normal"},
    {"ArimoBold", "rbxasset://fonts/families/Arimo.json", "Bold", "Normal"},
};

// *** Font.Bold IS DERIVED FROM Weight, NOT STORED. *** Measured (FONT2):
// SemiBold, Bold, ExtraBold and Heavy all read Bold=true, while Regular and
// Medium read false -- so the threshold is SemiBold (600), not Bold (700),
// which is the value a guess would have picked. Writing Bold moves Weight
// instead: true gives Bold (700), false gives Regular (400).
[[nodiscard]] inline std::int64_t fontWeightValue(std::string_view name) noexcept
{
    if (const auto* list = customluau::robloxenums::members("FontWeight"))
        for (const auto& member : *list)
            if (member.name == name)
                return member.value;
    return 400;
}

[[nodiscard]] inline bool fontWeightIsBold(std::int64_t weight) noexcept
{
    return weight >= 600;
}

struct InstanceHandleBox
{
    void* owner = nullptr;
    std::shared_ptr<Instance> value;
};

// Datatypes that are plain records: a fixed set of named fields with no
// arithmetic. They were tables, which made `typeof` answer "table" and `type`
// answer "table" where Roblox answers the datatype name and "userdata".
struct RecordField
{
    std::string name;
    Value value;
};

struct RecordBox
{
    void* owner = nullptr;
    std::string typeName;
    std::vector<RecordField> fields;
    // Only used by the record types that are still placeholders, so that
    // constructor arguments remain readable by index as they were before.
    std::vector<Value> positional;
    // ColorSequence and NumberSequence hold an array of keypoint records.
    // Those are records, not model Values, so they cannot live in `fields`.
    std::string childTypeName;
    std::vector<std::vector<RecordField>> children;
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
    // The Tween instance itself, so the frame step can set PlaybackState and
    // fire Completed on it without a lookup by id.
    std::weak_ptr<Instance> self;
    std::unordered_map<std::string, Value> goals;
    // Where each property started, captured at Play. A tween interpolates from
    // the value the property had when it began, not from wherever it is now.
    std::unordered_map<std::string, Value> origins;
    bool playing = false;
    // Roblox applies the goal gradually over TweenInfo.Time; this host used to
    // assign it at Play and fire Completed immediately, so a script sampling a
    // one-second tween half a second in read the end value. That is a one-line
    // detection: read the property mid-flight and see whether it moved.
    double duration = 1.0;
    double delay = 0.0;
    double elapsed = 0.0;
    std::string easingStyle = "Quad";
    std::string easingDirection = "Out";
    bool completed = false;
};

// Roblox's easing curves, as a normalised 0..1 -> 0..1 map. Only the styles a
// script is likely to sample are shaped; anything unrecognised eases linearly,
// which is at least monotonic and reaches the goal on time.
double easeFraction(double t, std::string_view style, std::string_view direction)
{
    t = std::clamp(t, 0.0, 1.0);
    const auto in = [&](double x) -> double {
        if (style == "Linear") return x;
        if (style == "Quad") return x * x;
        if (style == "Cubic") return x * x * x;
        if (style == "Quart") return x * x * x * x;
        if (style == "Quint") return x * x * x * x * x;
        if (style == "Sine") return 1.0 - std::cos((x * 3.14159265358979323846) / 2.0);
        if (style == "Exponential") return x <= 0.0 ? 0.0 : std::pow(2.0, 10.0 * (x - 1.0));
        if (style == "Circular") return 1.0 - std::sqrt(std::max(0.0, 1.0 - x * x));
        if (style == "Back") return x * x * (2.70158 * x - 1.70158);
        return x;
    };
    if (direction == "In")
        return in(t);
    if (direction == "Out")
        return 1.0 - in(1.0 - t);
    // InOut
    return t < 0.5 ? in(2.0 * t) / 2.0 : 1.0 - in(2.0 - 2.0 * t) / 2.0;
}

// Interpolate the value types a tween can drive. Anything else snaps at the end,
// which is what Roblox does for a non-animatable property.
Value tweenValue(const Value& from, const Value& to, double alpha)
{
    const auto mix = [alpha](double a, double b) { return a + (b - a) * alpha; };
    if (const auto* a = std::get_if<double>(&from))
        if (const auto* b = std::get_if<double>(&to))
            return mix(*a, *b);
    if (const auto* a = std::get_if<Vector3>(&from))
        if (const auto* b = std::get_if<Vector3>(&to))
            return Vector3{mix(a->x, b->x), mix(a->y, b->y), mix(a->z, b->z)};
    if (const auto* a = std::get_if<Vector2>(&from))
        if (const auto* b = std::get_if<Vector2>(&to))
            return Vector2{mix(a->x, b->x), mix(a->y, b->y)};
    if (const auto* a = std::get_if<Color3>(&from))
        if (const auto* b = std::get_if<Color3>(&to))
            return Color3{mix(a->r, b->r), mix(a->g, b->g), mix(a->b, b->b)};
    if (const auto* a = std::get_if<UDim>(&from))
        if (const auto* b = std::get_if<UDim>(&to))
            return UDim{mix(a->scale, b->scale),
                        static_cast<std::int32_t>(mix(a->offset, b->offset))};
    if (const auto* a = std::get_if<UDim2>(&from))
        if (const auto* b = std::get_if<UDim2>(&to))
            return UDim2{{mix(a->x.scale, b->x.scale),
                          static_cast<std::int32_t>(mix(a->x.offset, b->x.offset))},
                         {mix(a->y.scale, b->y.scale),
                          static_cast<std::int32_t>(mix(a->y.offset, b->y.offset))}};
    return alpha >= 1.0 ? to : from;
}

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


// The capability names a client prints, in the order it prints them. Captured
// from SecurityCapabilities.fromCurrent() at real LocalScript security level
// (studio-harness SECCAP1, 2026-08-30); the identical 592-byte string came back
// at plugin level, so the list is not context-dependent in the place tested.
//
// Used for two things: the ORDER of a tostring, and the contents of
// fromCurrent(). Both are measured values, not a policy this host invented.
inline constexpr std::array<std::string_view, 42> kSecurityCapabilityOrder = {{
    "RunClientScript", "RunServerScript", "AccessOutsideWrite", "Unassigned",
    "LoadUnownedAsset", "LoadString", "ScriptGlobals", "CreateInstances",
    "Basic", "Audio", "DataStore", "Network", "Physics", "UI", "CSG", "Chat",
    "Animation", "AvatarAppearance", "Input", "Environment", "RemoteEvent",
    "LegacySound", "Players", "CapabilityControl", "AssetRead",
    "AssetManagement", "DynamicGeneration", "PlatformAvatarEditing",
    "AssetCreateUpdate", "Capture", "SensitiveInput", "Monetization",
    "LoadOwnedAsset", "Social", "ServerCommunication", "Logging",
    "PromptExternalPurchase", "Groups", "Teleport", "Consequences", "Material",
    "AvatarBehavior",
}};

// Where a capability sorts. Names outside the measured list sort after all of
// it, keeping their relative enum order; that case is unmeasured.
[[nodiscard]] inline std::size_t securityCapabilityRank(std::string_view name)
{
    for (std::size_t index = 0; index < kSecurityCapabilityOrder.size(); ++index)
        if (kSecurityCapabilityOrder[index] == name)
            return index;
    return kSecurityCapabilityOrder.size();
}

// The BrickColor palette, in a client's own order -- index 0 is 141 Earth green,
// not 1 White. Both the ORDER and the COLOURS are measured: palette(0..127) was
// dumped from a client with its Number, Name and rgb, and is reproduced here
// entry for entry. That is what makes palette(15) answer "Camo" and palette(23)
// differ from palette(12).
//
// The channels are stored as the integers a client reports and divided by 255 on
// the way out, because every channel it gives is exactly n/255 -- Camo reads
// 0.22745099663734436, 0.4901961088180542, 0.08235294371843338, which is exactly
// 58/255, 125/255, 21/255. Storing the floats instead would round twice.
struct BrickColorEntry { int number; const char* name; int r; int g; int b; };

inline constexpr std::array<BrickColorEntry, 128> kBrickColors = {{
    {141, "Earth green", 39, 70, 45},
    {301, "Slime green", 80, 109, 84},
    {107, "Bright bluish green", 0, 143, 156},
    {26, "Black", 27, 42, 53},
    {1012, "Deep blue", 33, 84, 185},
    {303, "Dark blue", 0, 16, 176},
    {1011, "Navy blue", 0, 32, 96},
    {304, "Parsley green", 44, 101, 29},
    {28, "Dark green", 40, 127, 71},
    {1018, "Teal", 18, 238, 212},
    {302, "Smoky grey", 91, 93, 105},
    {305, "Steel blue", 82, 124, 174},
    {306, "Storm blue", 51, 88, 130},
    {307, "Lapis", 16, 42, 220},
    {308, "Dark indigo", 61, 21, 133},
    {1021, "Camo", 58, 125, 21},
    {309, "Sea green", 52, 142, 64},
    {310, "Shamrock", 91, 154, 76},
    {1019, "Toothpaste", 0, 255, 255},
    {135, "Sand blue", 116, 134, 157},
    {102, "Medium blue", 110, 153, 202},
    {23, "Bright blue", 13, 105, 172},
    {1010, "Really blue", 0, 0, 255},
    {312, "Mulberry", 89, 34, 89},
    {313, "Forest green", 31, 128, 29},
    {37, "Bright green", 75, 151, 75},
    {1022, "Grime", 127, 142, 100},
    {1020, "Lime green", 0, 255, 0},
    {1027, "Pastel blue-green", 159, 243, 233},
    {311, "Fossil", 159, 161, 172},
    {315, "Electric blue", 9, 137, 207},
    {1023, "Lavender", 140, 91, 159},
    {1031, "Royal purple", 98, 37, 209},
    {316, "Eggplant", 123, 0, 123},
    {151, "Sand green", 120, 144, 130},
    {317, "Moss", 124, 156, 107},
    {318, "Artichoke", 138, 171, 133},
    {319, "Sage green", 185, 196, 177},
    {1024, "Pastel light blue", 175, 221, 255},
    {314, "Cadet blue", 159, 173, 192},
    {1013, "Cyan", 4, 175, 236},
    {1006, "Alder", 180, 128, 255},
    {321, "Lilac", 167, 94, 155},
    {322, "Plum", 123, 47, 123},
    {104, "Bright violet", 107, 50, 124},
    {1008, "Olive", 193, 190, 66},
    {119, "Br. yellowish green", 164, 189, 71},
    {323, "Olivine", 148, 190, 129},
    {324, "Laurel green", 168, 189, 153},
    {325, "Quill grey", 223, 223, 222},
    {320, "Ghost grey", 202, 203, 209},
    {11, "Pastel Blue", 128, 187, 219},
    {1026, "Pastel violet", 177, 167, 255},
    {1016, "Pink", 255, 102, 204},
    {1032, "Hot pink", 255, 0, 191},
    {1015, "Magenta", 170, 0, 170},
    {327, "Crimson", 151, 0, 0},
    {1005, "Deep orange", 255, 176, 0},
    {1009, "New Yeller", 255, 255, 0},
    {29, "Medium green", 161, 196, 140},
    {328, "Mint", 177, 229, 166},
    {1028, "Pastel green", 204, 255, 204},
    {208, "Light stone grey", 229, 228, 223},
    {45, "Light blue", 180, 210, 228},
    {329, "Baby blue", 152, 194, 219},
    {330, "Carnation pink", 255, 152, 220},
    {331, "Persimmon", 255, 89, 89},
    {1004, "Really red", 255, 0, 0},
    {21, "Bright red", 196, 40, 28},
    {332, "Maroon", 117, 0, 0},
    {333, "Gold", 239, 184, 56},
    {24, "Bright yellow", 245, 205, 48},
    {334, "Daisy orange", 248, 217, 109},
    {226, "Cool yellow", 253, 234, 141},
    {1029, "Pastel yellow", 255, 255, 204},
    {335, "Pearl", 231, 231, 236},
    {336, "Fog", 199, 212, 228},
    {342, "Mauve", 224, 178, 208},
    {343, "Sunrise", 212, 144, 189},
    {338, "Terra Cotta", 190, 104, 98},
    {1007, "Dusty Rose", 163, 75, 75},
    {339, "Cocoa", 86, 36, 36},
    {133, "Neon orange", 213, 115, 61},
    {106, "Bright orange", 218, 133, 65},
    {340, "Wheat", 241, 231, 199},
    {341, "Buttermilk", 254, 243, 187},
    {1001, "Institutional white", 248, 248, 248},
    {1, "White", 242, 243, 243},
    {9, "Light reddish violet", 232, 186, 200},
    {1025, "Pastel orange", 255, 201, 201},
    {337, "Salmon", 255, 148, 148},
    {344, "Tawny", 150, 85, 85},
    {345, "Rust", 143, 76, 42},
    {1014, "CGA brown", 170, 85, 0},
    {105, "Br. yellowish orange", 226, 155, 64},
    {346, "Cashmere", 211, 190, 150},
    {347, "Khaki", 226, 220, 188},
    {348, "Lily white", 237, 234, 234},
    {349, "Seashell", 233, 218, 218},
    {1030, "Pastel brown", 255, 204, 153},
    {125, "Light orange", 234, 184, 146},
    {101, "Medium red", 218, 134, 122},
    {350, "Burgundy", 136, 62, 62},
    {192, "Reddish brown", 105, 64, 40},
    {351, "Cork", 188, 155, 93},
    {352, "Burlap", 199, 172, 120},
    {353, "Beige", 202, 191, 163},
    {354, "Oyster", 187, 179, 178},
    {1002, "Mid gray", 205, 205, 205},
    {5, "Brick yellow", 215, 197, 154},
    {18, "Nougat", 204, 142, 105},
    {217, "Brown", 124, 92, 70},
    {355, "Pine Cone", 108, 88, 75},
    {356, "Fawn brown", 160, 132, 79},
    {153, "Sand red", 149, 121, 119},
    {357, "Hurricane grey", 149, 137, 136},
    {358, "Cloudy grey", 171, 168, 158},
    {359, "Linen", 175, 148, 131},
    {360, "Copper", 150, 103, 102},
    {38, "Dark orange", 160, 95, 53},
    {361, "Medium brown", 86, 66, 54},
    {362, "Bronze", 126, 104, 63},
    {199, "Dark stone grey", 99, 95, 98},
    {194, "Medium stone grey", 163, 162, 165},
    {363, "Flint", 105, 102, 92},
    {364, "Dark taupe", 90, 76, 66},
    {365, "Burnt Sienna", 106, 57, 9},
    {1003, "Really black", 17, 17, 17},
}};


// *** THE OTHER 80 BRICKCOLOURS. *** The palette above is 128 entries in a
// client's PALETTE ORDER, which BrickColor.palette(n) indexes directly -- so it
// must not be reordered or extended. But a client resolves 208 BrickColor
// NUMBERS, not 128, and the missing ones were not merely absent: because
// brickColorByName falls back to the default when a name is not found,
// BrickColor.new("Earth orange") silently answered "Medium stone grey".
//
// A silently WRONG colour is worse than a refusal -- nothing in the script goes
// wrong, the colour is just quietly different. Found while seeding constraint
// defaults, where SpringConstraint.Color came out Medium stone grey instead of
// Lemon metalic and the table looked right.
//
// Captured 2026-08-31 (probe PALETTE1) by walking BrickColor.new(0..1050) on a
// real client and keeping every number that resolved to itself. These are
// looked up by name and number ONLY; palette(n) still sees just the 128.
inline constexpr std::array<BrickColorEntry, 80> kBrickColorsExtra = {{
    {2, "Grey", 161, 165, 162},
    {3, "Light yellow", 249, 233, 153},
    {6, "Light green (Mint)", 194, 218, 184},
    {12, "Light orange brown", 203, 132, 66},
    {22, "Med. reddish violet", 196, 112, 160},
    {25, "Earth orange", 98, 71, 50},
    {27, "Dark grey", 109, 110, 108},
    {36, "Lig. Yellowich orange", 243, 207, 155},
    {39, "Light bluish violet", 193, 202, 222},
    {40, "Transparent", 236, 236, 236},
    {41, "Tr. Red", 205, 84, 75},
    {42, "Tr. Lg blue", 193, 223, 240},
    {43, "Tr. Blue", 123, 182, 232},
    {44, "Tr. Yellow", 247, 241, 141},
    {47, "Tr. Flu. Reddish orange", 217, 133, 108},
    {48, "Tr. Green", 132, 182, 141},
    {49, "Tr. Flu. Green", 248, 241, 132},
    {50, "Phosph. White", 236, 232, 222},
    {100, "Light red", 238, 196, 182},
    {103, "Light grey", 199, 193, 183},
    {108, "Earth yellow", 104, 92, 67},
    {110, "Bright bluish violet", 67, 84, 147},
    {111, "Tr. Brown", 191, 183, 177},
    {112, "Medium bluish violet", 104, 116, 172},
    {113, "Tr. Medi. reddish violet", 229, 173, 200},
    {115, "Med. yellowish green", 199, 210, 60},
    {116, "Med. bluish green", 85, 165, 175},
    {118, "Light bluish green", 183, 215, 213},
    {120, "Lig. yellowish green", 217, 228, 167},
    {121, "Med. yellowish orange", 231, 172, 88},
    {123, "Br. reddish orange", 211, 111, 76},
    {124, "Bright reddish violet", 146, 57, 120},
    {126, "Tr. Bright bluish violet", 165, 165, 203},
    {127, "Gold", 220, 188, 129},
    {128, "Dark nougat", 174, 122, 89},
    {131, "Silver", 156, 163, 168},
    {134, "Neon green", 216, 221, 86},
    {136, "Sand violet", 135, 124, 144},
    {137, "Medium orange", 224, 152, 100},
    {138, "Sand yellow", 149, 138, 115},
    {140, "Earth blue", 32, 58, 86},
    {143, "Tr. Flu. Blue", 207, 226, 247},
    {145, "Sand blue metallic", 121, 136, 161},
    {146, "Sand violet metallic", 149, 142, 163},
    {147, "Sand yellow metallic", 147, 135, 103},
    {148, "Dark grey metallic", 87, 88, 87},
    {149, "Black metallic", 22, 29, 50},
    {150, "Light grey metallic", 171, 173, 172},
    {154, "Dark red", 123, 46, 47},
    {157, "Tr. Flu. Yellow", 255, 246, 123},
    {158, "Tr. Flu. Red", 225, 164, 194},
    {168, "Gun metallic", 117, 108, 98},
    {176, "Red flip/flop", 151, 105, 91},
    {178, "Yellow flip/flop", 180, 132, 85},
    {179, "Silver flip/flop", 137, 135, 136},
    {180, "Curry", 215, 169, 75},
    {190, "Fire Yellow", 249, 214, 46},
    {191, "Flame yellowish orange", 232, 171, 45},
    {193, "Flame reddish orange", 207, 96, 36},
    {195, "Royal blue", 70, 103, 164},
    {196, "Dark Royal blue", 35, 71, 139},
    {198, "Bright reddish lilac", 142, 66, 133},
    {200, "Lemon metalic", 130, 138, 93},
    {209, "Dark Curry", 176, 142, 68},
    {210, "Faded green", 112, 149, 120},
    {211, "Turquoise", 121, 181, 181},
    {212, "Light Royal blue", 159, 195, 233},
    {213, "Medium Royal blue", 108, 129, 183},
    {216, "Rust", 144, 76, 42},
    {218, "Reddish lilac", 150, 112, 159},
    {219, "Lilac", 107, 98, 155},
    {220, "Light lilac", 167, 169, 206},
    {221, "Bright purple", 205, 98, 152},
    {222, "Light purple", 228, 173, 200},
    {223, "Light pink", 220, 144, 149},
    {224, "Light brick yellow", 240, 213, 160},
    {225, "Warm yellowish orange", 235, 184, 127},
    {232, "Dove blue", 125, 187, 221},
    {268, "Medium lilac", 52, 43, 117},
    {1017, "Deep orange", 255, 175, 0},
}};

constexpr int kDefaultBrickColor = 194; // Medium stone grey, palette index 123

const BrickColorEntry& brickColorByNumber(int number)
{
    for (const BrickColorEntry& entry : kBrickColors)
        if (entry.number == number)
            return entry;
    // ...and the 80 a client resolves that are not in the palette-ordered 128.
    for (const BrickColorEntry& entry : kBrickColorsExtra)
        if (entry.number == number)
            return entry;
    for (const BrickColorEntry& entry : kBrickColors)
        if (entry.number == kDefaultBrickColor)
            return entry;
    return kBrickColors[0];
}

const BrickColorEntry& brickColorByName(std::string_view name)
{
    for (const BrickColorEntry& entry : kBrickColors)
        if (name == entry.name)
            return entry;
    for (const BrickColorEntry& entry : kBrickColorsExtra)
        if (name == entry.name)
            return entry;
    return brickColorByNumber(kDefaultBrickColor);
}

// Roblox snaps a colour to the nearest palette entry rather than storing it.
const BrickColorEntry& brickColorNearest(double r, double g, double b)
{
    const BrickColorEntry* best = &kBrickColors[0];
    double bestDistance = -1.0;
    for (const BrickColorEntry& entry : kBrickColors)
    {
        const double dr = r - entry.r / 255.0;
        const double dg = g - entry.g / 255.0;
        const double db = b - entry.b / 255.0;
        const double distance = dr * dr + dg * dg + db * db;
        if (bestDistance < 0.0 || distance < bestDistance)
        {
            bestDistance = distance;
            best = &entry;
        }
    }
    return *best;
}

// Every datatype that gets its OWN value metatable. Kept beside
// valueMetatableName so the two cannot drift: anything listed here must resolve
// there, and anything registered there must be listed here or the environment
// log will not be able to name it.
inline constexpr std::array<const char*, 9> kNamedValueTypes = {{
    "Vector2", "Vector3", "Color3", "UDim", "UDim2", "CFrame",
    "NumberRange", "Rect", "EnumItem",
}};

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
// Font's weight and style arguments. Absent means the default; an EnumItem of
// the right enum is taken; anything else raises the bare "Invalid value for
// enum 'FontWeight'" a client gives -- measured (FONT2), where f.Weight = 5
// answered exactly that.
[[nodiscard]] inline EnumValue fontEnumArgument(lua_State* state, int index,
                                                const char* enumName,
                                                const char* defaultItem,
                                                std::int64_t defaultValue)
{
    if (lua_isnoneornil(state, index))
        return EnumValue{enumName, defaultItem, defaultValue};
    if (ValueBox* box = testValueBox(state, index))
        if (const EnumValue* item = std::get_if<EnumValue>(&box->value))
            if (item->enumName == enumName)
                return *item;
    raiseBareLuaError(state,
        std::string("Invalid value for enum '") + enumName + "'");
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

// Every datatype modelled as a record. Each gets its own metatable so that
// `typeof` reports the datatype name and two records of different types never
// compare equal.
constexpr std::array<const char*, 28> kRecordTypeNames = {
    "Ray", "TweenInfo", "NumberSequence", "NumberSequenceKeypoint", "ColorSequence",
    "ColorSequenceKeypoint", "PhysicalProperties", "Region3", "Region3int16", "Axes",
    "Faces", "DateTime", "Font", "PathWaypoint", "Path2DControlPoint", "BrickColor",
    "FloatCurveKey", "RaycastResult",
    "Vector2int16", "Vector3int16", "OverlapParams", "RaycastParams",
    // *** SIX DATATYPE TABLES A CLIENT HAS AND THIS HOST DID NOT. *** Measured
    // as `table` on a client, RBX_123; only the TYPE is captured, so they get
    // the ordinary record treatment and their CONTENTS are unverified.
    // DockWidgetPluginGuiInfo is plugin-only, but a LocalScript still sees the
    // table, so it is present here for the same reason as the rest.
    "CatalogSearchParams", "Content", "DockWidgetPluginGuiInfo",
    "RotationCurveKey", "SecurityCapabilities", "SharedTable",
};

// Roblox's int16 vector components wrap rather than saturate or raise:
// Vector2int16.new(6767676, ...).X is 17468, which is 6767676 modulo 65536.
// Anti-tamper code checks exactly that identity against vector.create, so the
// wrap is the observable behaviour, not an implementation detail.
[[nodiscard]] double wrapToInt16(double value)
{
    if (!std::isfinite(value))
        return 0.0;
    const std::int64_t truncated = static_cast<std::int64_t>(std::trunc(value));
    const std::int32_t wrapped = static_cast<std::int32_t>(
        static_cast<std::uint16_t>(static_cast<std::uint64_t>(truncated) & 0xFFFFu));
    return wrapped >= 32768 ? wrapped - 65536 : wrapped;
}

// A BrickColor's stored channel becomes a float by being SCALED by a float32
// 1/255, not by being divided by 255 -- Color3.fromRGB does the division, and
// the two are different code paths on a client. Measured on its own palette: 58
// reads 0.22745099663734436, where dividing and rounding gives
// 0.22745098173618317 -- one ulp lower. The two agree for most values and part
// company at 58, 125 and 248 among others, so it is the operation that has to
// match, not just the result.
[[nodiscard]] inline double channelFrom255(double value)
{
    const double inverse = static_cast<double>(static_cast<float>(1.0 / 255.0));
    return static_cast<double>(static_cast<float>(value * inverse));
}

std::string recordMetatableName(std::string_view typeName)
{
    return "CustomLuau.Roblox.Record." + std::string(typeName);
}

RecordBox* testRecordBox(lua_State* state, int index)
{
    for (const char* name : kRecordTypeNames)
        if (RecordBox* record = testBox<RecordBox>(state, index, recordMetatableName(name).c_str()))
            return record;
    return nullptr;
}

// Roblox renders datatype components with %g -- six significant digits, no
// trailing zeros. std::to_string is %f, which turned Vector3.new(1, 2, 3) into
// "1.000000, 2.000000, 3.000000".
// NINE significant digits, and the value is printed AS STORED -- not narrowed.
//
// It was "%g", six digits, which is wrong on every value that needs more:
//
//     GetBoundingRect   a client  -13.0648785, -5.27312899, 88.5, 111.203522
//                       six-digit -13.0649, -5.27313, 88.5, 111.204
//     empty bounds      a client  -3.40282347e+38     six-digit -3.40282e+38
//
// *** ONE FORMATTER COVERS EVERY MEASURED ROW, 12 of 12. *** The apparent split
// -- PhysicalProperties showing "1.10000002" where NumberSequence shows "0.1" --
// is a STORAGE width difference, not a formatting one. PhysicalProperties holds
// float32s, so nine digits of f32(1.1) is 1.10000002; a NumberSequence keypoint
// holds the double 0.1, and nine digits of that is 0.1.
//
// So do NOT narrow here. Narrowing to float32 first would print a sequence
// keypoint as "0.100000001" and break the four sequence rows that pass.
// Measured, RBX_116 and RBX_18.
// *** Rect.new SORTS ITS CORNERS, PER COMPONENT. *** A client never stores a
// Rect whose Min exceeds its Max on either axis; it takes the componentwise min
// and max of the two points given. Measured 2026-08-31 (probe RECTNORM):
//
//     Rect.new(5, 2, 1, 6)    ->  1, 2, 5, 6
//     Rect.new(1, 6, 5, 2)    ->  1, 2, 5, 6
//     Rect.new(-3, 4, -9, 1)  ->  -9, 1, -3, 4
//
// The third row is what rules out a whole-point swap: the corners it answers,
// (-9, 1) and (-3, 4), are neither of the points passed in. Width and Height
// follow from the sorted corners, not the arguments. Both overloads sort --
// the Vector2 one was checked too.
Rect normaliseRect(const Vector2& a, const Vector2& b)
{
    return Rect{{std::min(a.x, b.x), std::min(a.y, b.y)},
                {std::max(a.x, b.x), std::max(a.y, b.y)}};
}

std::string formatComponent(double value)
{
    // *** THE NON-FINITE SPELLING IS UPPERCASE HERE, AND ONLY HERE. *** Measured
    // 2026-08-31 (probes INFFMT / NANFMT, a real client). tostring splits the
    // spelling of infinity and NaN by DATATYPE, along the same seam as the digit
    // count:
    //
    //     Vector2, UDim, UDim2, Rect, CFrame   INF   -INF   NAN     <- this one
    //     Vector3, plain numbers               inf   -inf   nan
    //     Color3, NumberRange                  inf   -inf   -nan(ind)
    //
    // *** Color3 AND NumberRange REALLY DO PRINT "-nan(ind)". *** That is an
    // MSVC spelling and it looks exactly like a platform artifact leaking out of
    // this host -- it is not. A real client prints it too, because Roblox is
    // built with MSVC as well, and the host already matched. It was nearly
    // "fixed" into a divergence.
    //
    // NaN carries no sign in any of them: tostring(-(0/0)) is "nan", and
    // Vector2.new(0/0, -(0/0)) is "NAN, NAN".
    if (std::isnan(value))
        return "NAN";
    if (std::isinf(value))
        return value < 0.0 ? "-INF" : "INF";
    char buffer[64];
    const int written = std::snprintf(buffer, sizeof(buffer), "%.9g", value);
    return written > 0 ? std::string(buffer, static_cast<std::size_t>(written)) : std::string();
}

// *** NOT ONE FORMATTER AFTER ALL. *** The note above says a single %.9g covers
// every measured row, and on the twelve rows it was checked against it does. A
// wider capture (studio-harness/NUMFMT1.txt, a real client) shows the surface is
// split FOUR ways, and the split matters because a v14.8 sample DIGESTS these
// strings -- a wrong character is a wrong key, exactly like the Path2D floats.
//
//     Vector2, UDim, UDim2, CFrame, Rect   %.9g          (unchanged)
//     Color3, NumberRange                  %g, 6 digits
//     Vector3                              Luau's own NUMBER formatting
//
// Vector3 is the odd one: a client prints its components the way tostring(number)
// does, not the way the other datatypes do.
//     client   tostring(Vector3.new(1/3,0,0))  0.3333333432674408, 0, 0
//     %.9g                                     0.333333343, 0, 0
// and for 1e10 it prints 10000000000 where %g would give 1e+10.
//
// The rule is the shortest %.Ng, N from 14 to 17, that ROUND-TRIPS -- which is
// what Luau's tostring does. Checked against every row in the capture: 1e10 needs
// 14, f32(1/3) needs 16, f32(1e16) needs 17.
std::string formatLuauNumber(double value)
{
    if (std::isnan(value))
        return "nan";           // a client prints "nan" for -nan too, not "-nan(ind)"
    if (std::isinf(value))
        return value < 0.0 ? "-inf" : "inf";
    char buffer[64];
    for (int precision = 14; precision <= 17; ++precision)
    {
        const int written = std::snprintf(buffer, sizeof(buffer), "%.*g", precision, value);
        if (written <= 0)
            break;
        const std::string text(buffer, static_cast<std::size_t>(written));
        if (std::strtod(text.c_str(), nullptr) == value)
            return text;
    }
    const int written = std::snprintf(buffer, sizeof(buffer), "%.17g", value);
    return written > 0 ? std::string(buffer, static_cast<std::size_t>(written)) : std::string();
}

// Six significant digits, for the two datatypes a client prints that way.
std::string formatShortComponent(double value)
{
    char buffer[64];
    const int written = std::snprintf(buffer, sizeof(buffer), "%g", value);
    return written > 0 ? std::string(buffer, static_cast<std::size_t>(written)) : std::string();
}

std::string join(std::initializer_list<double> values)
{
    std::string text;
    for (const double value : values)
    {
        if (!text.empty())
            text += ", ";
        text += formatComponent(value);
    }
    return text;
}

// tostring for datatypes, matching Roblox exactly. The model layer's
// valueToString is a serializer for .rbxm round-tripping and formats
// differently on purpose, so it is deliberately not reused here.
std::string robloxValueToString(const Value& value)
{
    return std::visit([](const auto& item) -> std::string {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<T, std::monostate>) return "nil";
        else if constexpr (std::is_same_v<T, bool>) return item ? "true" : "false";
        else if constexpr (std::is_same_v<T, std::int64_t>) return std::to_string(item);
        else if constexpr (std::is_same_v<T, double>) return formatComponent(item);
        else if constexpr (std::is_same_v<T, std::string>) return item;
        else if constexpr (std::is_same_v<T, Vector2>) return join({item.x, item.y});
        else if constexpr (std::is_same_v<T, Vector3>)
            return formatLuauNumber(item.x) + ", " + formatLuauNumber(item.y) + ", "
                 + formatLuauNumber(item.z);
        else if constexpr (std::is_same_v<T, Color3>)
            return formatShortComponent(item.r) + ", " + formatShortComponent(item.g)
                 + ", " + formatShortComponent(item.b);
        else if constexpr (std::is_same_v<T, UDim>) return join({item.scale, static_cast<double>(item.offset)});
        else if constexpr (std::is_same_v<T, UDim2>)
            return "{" + join({item.x.scale, static_cast<double>(item.x.offset)}) + "}, {" +
                join({item.y.scale, static_cast<double>(item.y.offset)}) + "}";
        else if constexpr (std::is_same_v<T, CFrame>)
        {
            // Position first, then the rotation matrix in row-major order:
            // twelve components, not the three the serializer emits.
            std::string text = join({item.position.x, item.position.y, item.position.z});
            for (const double component : item.rotation)
                text += ", " + formatComponent(component);
            return text;
        }
        else if constexpr (std::is_same_v<T, NumberRange>)
            // Trailing space, like the sequence forms: measured "5 10 ", not "5 10".
            return formatShortComponent(item.minimum) + " "
                 + formatShortComponent(item.maximum) + " ";
        else if constexpr (std::is_same_v<T, Rect>)
            return join({item.minimum.x, item.minimum.y, item.maximum.x, item.maximum.y});
        else if constexpr (std::is_same_v<T, EnumValue>) return "Enum." + item.enumName + "." + item.itemName;
        else if constexpr (std::is_same_v<T, InstanceRef>)
        {
            if (std::shared_ptr<Instance> instance = item.value.lock())
                return instance->fullName();
            return "NULL";
        }
        else return {};
    }, value);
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

// Describe a userdata for the environment log.
//
// "userdata: 0x1234" is true and useless: an Instance, a Vector3 and a
// RaycastParams all render identically, so a log full of them says only that
// something opaque was passed. What a reader needs is WHICH object, and for an
// Instance that means its class and where it sits in the tree.
//
// Fills only what applies, and reports whether it recognised the value at all:
//
//   an Instance  name, class (its ClassName) and path (its full name)
//   a datatype   class only -- Vector3, CFrame, RaycastParams and the rest have
//                no name and no place in the tree
//   anything else  nothing; the caller keeps the plain rendering
//
// The path is the instance's own fullName(), which is what GetFullName answers,
// so a reader can paste it back into a script.
bool describeRobloxUserdata(lua_State* state, int index, std::string& name,
                            std::string& className, std::string& path) noexcept
{
    name.clear();
    className.clear();
    path.clear();
    if (InstanceBox* box = testBox<InstanceBox>(state, index, kInstanceMeta))
    {
        if (!box->value)
            return false;
        name = box->value->name();
        className = box->value->className();
        path = box->value->fullName();
        return true;
    }
    // Each datatype has its OWN value metatable, so the generic one matches
    // almost nothing -- checking only kValueMeta left CFrame, Vector2, Color3
    // and the rest rendering as a bare address. The box carries its own
    // typeName, so once any of them matches the name comes from the value
    // itself rather than from the list.
    if (ValueBox* box = testBox<ValueBox>(state, index, kValueMeta))
    {
        className = box->typeName;
        return !className.empty();
    }
    for (const char* candidate : kNamedValueTypes)
    {
        if (ValueBox* box = testBox<ValueBox>(state, index, valueMetatableName(candidate)))
        {
            className = box->typeName.empty() ? std::string(candidate) : box->typeName;
            return true;
        }
    }
    if (RecordBox* box = testRecordBox(state, index))
    {
        className = box->typeName;
        return !className.empty();
    }
    return false;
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

// Registry slot for the instance-wrapper cache; see pushInstance.
constexpr const char* kInstanceCacheKey = "customluau.instances";
constexpr const char* kEnumItemCacheKey = "customluau.enumitems";
// Registry slot for the shared per-name method closures; see pushMethodClosure.
constexpr const char* kMethodCacheKey = "customluau.methods";
// Lets the EXECUTOR side read a callback member. Reading one through the normal
// path raises ("you can only set the callback value"), which is right for a
// script but wrong for getcallbackvalue, whose whole job is to return the bound
// callback. The lookup lives here because only this translation unit knows the
// instance box; the executor fetches it from the registry and calls it.
constexpr const char* kCallbackLookupKey = "customluau.callbacklookup";
// Table-valued fields on a params object -- the Instance filter lists -- which
// no datatype value can hold. Weak keys, so a collected record drops its entry.
constexpr const char* kRecordTableFieldsKey = "customluau.recordtables";


// ---------------------------------------------------------------------------
// Instance:QueryDescendants selectors.
//
// Roblox publishes the signature and no grammar at all, so this follows a
// measurement of a live client rather than a specification. The forms that were
// exercised there, and are implemented here:
//
//   Name              a class, matched with IsA and case-SENSITIVELY; an
//                     unknown class matches nothing rather than erroring
//   #Name             instance name          .Tag   CollectionService tag
//   [Prop=Value]      a property comparison
//   AB                adjacent filters are ANDed, in any order
//   A > B             B is a direct child of an A; a leading > means a direct
//                     child of the instance being queried
//   A , B             union
//   :not(...)         negation, nestable, and a comma inside it unions
//   :has(...)         selects ancestors that contain a match
//
// A space is NOT a descendant combinator there: "Model Part" matches nothing
// and does not error, so it is not one here either. `*`, `~` and `+` are
// rejected, with the wording a client uses.
struct SelectorFilter
{
    enum class Kind { Class, Name, Tag, Property, Not, Has } kind = Kind::Class;
    std::string text;        // class/name/tag, or property name
    std::string value;       // property value, as written
    std::vector<std::vector<std::vector<SelectorFilter>>> sub; // for Not / Has
};

// A branch is a chain of compounds, each preceded by a combinator. The grammar
// has BOTH ">" (direct child) and ">>" (any descendant) -- which is why a space
// is not a descendant combinator and matches nothing without erroring.
enum class SelectorCombinator { None, Child, Descendant };

struct SelectorStep
{
    SelectorCombinator combinator = SelectorCombinator::None;
    std::vector<SelectorFilter> compound;
};

struct SelectorBranch
{
    std::vector<SelectorStep> steps;
    // "Model Part" matches nothing on a client and does not error, so a
    // space-separated branch parses and then never matches.
    bool inert = false;
};

struct SelectorParseError
{
    std::string message;
};

class SelectorParser
{
public:
    explicit SelectorParser(std::string_view text) : text_(text) {}

    std::vector<SelectorBranch> parse()
    {
        std::vector<SelectorBranch> branches;
        skipSpace();
        if (at_ >= text_.size())
            return branches; // an empty selector matches nothing
        while (true)
        {
            branches.push_back(parseBranch());
            skipSpace();
            if (at_ < text_.size() && text_[at_] == ',')
            {
                ++at_;
                skipSpace();
                // A TRAILING comma leaves nothing to parse. A client reports the
                // combinator message there, not the filter one. Measured, RBX_20.
                if (at_ >= text_.size())
                    throw SelectorParseError{
                        "Expected at least one combinator or a filter"};
                continue;
            }
            break;
        }
        skipSpace();
        if (at_ < text_.size())
            throw SelectorParseError{"Unexpected trailing character: '"
                + std::string(1, text_[at_]) + "'"};
        return branches;
    }

private:
    void skipSpace()
    {
        while (at_ < text_.size() && (text_[at_] == ' ' || text_[at_] == '\t'))
            ++at_;
    }

    static bool identifierChar(char c)
    {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
    }

    std::string parseIdentifier()
    {
        const std::size_t start = at_;
        while (at_ < text_.size() && identifierChar(text_[at_]))
            ++at_;
        return std::string(text_.substr(start, at_ - start));
    }

    SelectorCombinator parseCombinator()
    {
        if (at_ < text_.size() && text_[at_] == '>')
        {
            ++at_;
            if (at_ < text_.size() && text_[at_] == '>')
            {
                ++at_;
                return SelectorCombinator::Descendant;
            }
            return SelectorCombinator::Child;
        }
        return SelectorCombinator::None;
    }

    SelectorBranch parseBranch()
    {
        SelectorBranch branch;
        skipSpace();
        SelectorCombinator pending = parseCombinator();
        skipSpace();
        while (true)
        {
            SelectorStep step;
            step.combinator = pending;
            step.compound = parseCompound();
            branch.steps.push_back(std::move(step));
            const bool hadSpace = at_ < text_.size()
                && (text_[at_] == ' ' || text_[at_] == '	');
            skipSpace();
            if (at_ < text_.size() && text_[at_] == '>')
            {
                pending = parseCombinator();
                skipSpace();
                continue;
            }
            // Another compound after a space: parse the rest so the whole
            // selector is still validated, but the branch can never match.
            if (hadSpace && at_ < text_.size() && text_[at_] != ',')
            {
                branch.inert = true;
                while (at_ < text_.size() && text_[at_] != ',')
                {
                    SelectorStep extra;
                    extra.compound = parseCompound();
                    branch.steps.push_back(std::move(extra));
                    skipSpace();
                    if (at_ < text_.size() && text_[at_] == '>')
                    {
                        parseCombinator();
                        skipSpace();
                    }
                }
            }
            break;
        }
        return branch;
    }

    std::vector<SelectorFilter> parseCompound()
    {
        std::vector<SelectorFilter> filters;
        while (at_ < text_.size())
        {
            const char c = text_[at_];
            if (c == ',' || c == '>' || c == ' ' || c == '\t')
                break;
            // '*' TERMINATES the filter list rather than being a trailing-character
            // error. A bare "*" then falls through to "Expected at least one
            // filter", which is what a client says; "Part*" still reports the
            // trailing character from parse(). Measured, RBX_20.
            if (c == '*')
                break;
            if (c == '~' || c == '+')
                throw SelectorParseError{"Unexpected trailing character: '"
                    + std::string(1, c) + "'"};
            filters.push_back(parseFilter());
        }
        if (filters.empty())
            throw SelectorParseError{"Expected at least one filter"};
        return filters;
    }

    SelectorFilter parseFilter()
    {
        SelectorFilter filter;
        const char c = text_[at_];
        if (c == '#')
        {
            ++at_;
            filter.kind = SelectorFilter::Kind::Name;
            filter.text = parseIdentifier();
            // A bare "#" is an error on a client, not a name filter matching
            // everything. Measured, RBX_20.
            if (filter.text.empty())
                throw SelectorParseError{"Expected identifier for a name"};
            return filter;
        }
        if (c == '.')
        {
            ++at_;
            filter.kind = SelectorFilter::Kind::Tag;
            filter.text = parseIdentifier();
            if (filter.text.empty())
                throw SelectorParseError{"Expected identifier for a tag name"};
            return filter;
        }
        if (c == '[')
        {
            ++at_;
            skipSpace();
            filter.kind = SelectorFilter::Kind::Property;
            filter.text = parseIdentifier();
            if (filter.text.empty())
                throw SelectorParseError{"Expected identifier for a property name"};
            skipSpace();
            if (at_ >= text_.size() || text_[at_] != '=')
                throw SelectorParseError{"'=' expected after property name"};
            ++at_;
            skipSpace();
            // A value is a bare identifier or a DOUBLE-quoted string. Single
            // quotes are not valid, a number must be a whole integer, and an
            // enum is written by its bare item name -- the qualified
            // Enum.Material.Plastic form is rejected by a client.
            if (at_ < text_.size() && text_[at_] == '"')
            {
                ++at_;
                const std::size_t start = at_;
                while (at_ < text_.size() && text_[at_] != '"')
                    ++at_;
                filter.value = std::string(text_.substr(start, at_ - start));
                if (at_ < text_.size())
                    ++at_;
            }
            else
            {
                const std::size_t start = at_;
                while (at_ < text_.size() && (identifierChar(text_[at_]) || text_[at_] == '-'))
                    ++at_;
                filter.value = std::string(text_.substr(start, at_ - start));
                if (filter.value.empty())
                    throw SelectorParseError{"Expected identifier for a property value"};
            }
            skipSpace();
            if (at_ >= text_.size() || text_[at_] != ']')
                throw SelectorParseError{"Expected ']' to complete a property filter"};
            ++at_;
            return filter;
        }
        if (c == ':')
        {
            ++at_;
            // A SECOND colon is a pseudo-INSTANCE selector, which a client rejects
            // with its own message rather than reporting an empty pseudo-class.
            // Measured, RBX_20.
            if (at_ < text_.size() && text_[at_] == ':')
                throw SelectorParseError{"Pseudo-instance selectors are not allowed"};
            // Pseudo-class names are HYPHENATED -- first-child, nth-child. The plain
            // identifier reader stops at the hyphen, so ":first-child" was reported
            // as pseudo-class 'first'. Measured, RBX_20.
            const std::size_t nameStart = at_;
            while (at_ < text_.size() && (identifierChar(text_[at_]) || text_[at_] == '-'))
                ++at_;
            const std::string name(text_.substr(nameStart, at_ - nameStart));
            if (name.empty())
                throw SelectorParseError{"Expected identifier for a pseudo-class name"};
            if (name != "not" && name != "has")
                throw SelectorParseError{"Pseudo-class '" + name
                    + "' filter is not supported"};
            filter.kind = name == "not" ? SelectorFilter::Kind::Not
                                        : SelectorFilter::Kind::Has;
            if (at_ >= text_.size() || text_[at_] != '(')
                throw SelectorParseError{"Expected at least one combinator or a filter"};
            ++at_;
            const std::size_t start = at_;
            int depth = 1;
            while (at_ < text_.size() && depth > 0)
            {
                if (text_[at_] == '(') ++depth;
                else if (text_[at_] == ')') --depth;
                if (depth > 0) ++at_;
            }
            const std::string inner(text_.substr(start, at_ - start));
            // Whether the ")" was actually found is what tells ":not()" from
            // ":not(" -- a client reports them differently. Measured, RBX_20.
            const bool closed = at_ < text_.size();
            if (closed)
                ++at_; // the ')'
            SelectorParser nested(inner);
            std::vector<SelectorBranch> parsed = nested.parse();
            if (parsed.empty())
                throw SelectorParseError{closed
                    ? "Expected at least one filter"
                    : "Expected at least one combinator or a filter"};
            for (const SelectorBranch& branch : parsed)
            {
                std::vector<std::vector<SelectorFilter>> compounds;
                for (const SelectorStep& step : branch.steps)
                    compounds.push_back(step.compound);
                filter.sub.push_back(std::move(compounds));
            }
            return filter;
        }
        // A character that starts no filter -- a backslash, say -- is not an
        // empty CLASS filter matching nothing; a client rejects the selector.
        // Measured, RBX_20.
        if (!identifierChar(c))
            throw SelectorParseError{"Expected at least one filter"};
        filter.kind = SelectorFilter::Kind::Class;
        filter.text = parseIdentifier();
        if (filter.text.empty())
            throw SelectorParseError{"Expected at least one filter"};
        return filter;
    }

    std::string_view text_;
    std::size_t at_ = 0;
};


// A point in a parent rectangle's pixels. Path2D resolves every UDim2 into this
// space before doing any curve maths.
struct Point2 { double x = 0.0, y = 0.0; };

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
    // Owns every coroutine the task library and signal waits create.
    std::unique_ptr<Scheduler> scheduler;
    // *** THE GAME FINISHES LOADING 100 MS INTO THE SCRIPT. *** A client runs
    // an early script before its DataModel has loaded: game:IsLoaded() is
    // false and game.Loaded fires once loading ends. Offline nothing loads, so
    // the moment is fixed -- 100 ms of scheduler clock after the script starts,
    // at the first scheduler step past it (a script that never yields cannot
    // see it, as on a client). It used to be loaded from the start and
    // Loaded never fired, so `game.Loaded:Wait()` hung forever.
    bool gameLoaded = false;
    bool gameLoadScheduled = false;
    std::shared_ptr<Instance> script;
    std::unordered_map<std::string, std::vector<std::shared_ptr<ConnectionRecord>>> connections;
    // How deep each signal is being fired inside its own handlers (fireSignal).
    std::unordered_map<std::string, int> signalDepth;
    std::unordered_map<std::uint64_t, std::unordered_set<std::string>> tags;
    std::unordered_map<std::uint64_t, TweenState> tweens;
    // Humanoids walking to a point. Humanoid:MoveTo does not teleport on
    // Roblox: the character walks there at WalkSpeed over several frames, so
    // AssemblyLinearVelocity is non-zero while it moves and MoveDirection
    // points at the goal. Teleporting left the velocity at zero forever, which
    // a probe detects by watching it across a few Heartbeats.
    struct WalkState
    {
        std::weak_ptr<Instance> humanoid;
        Vector3 goal;
        double elapsed = 0.0;
        double speed = 0.0;   // current, not the target: a character accelerates
        bool active = false;
    };
    std::unordered_map<std::uint64_t, WalkState> walks;
    std::unordered_map<std::uint64_t, int> moduleCache;
    std::unordered_map<std::string, int> renderStepBindings;
    int sharedRef = LUA_NOREF;
    // Roblox's _G is a plain table scripts use to pass values between
    // themselves. Luau's base library instead points _G at the globals table,
    // so `_G.print` resolved and iterating it walked the whole environment.
    int userGlobalsRef = LUA_NOREF;
    // settings(), stats(), UserSettings() and friends return the same object
    // on every call, as they do on Roblox.
    std::unordered_map<std::string, std::shared_ptr<Instance>> singletons;
    // Callback members hold a Lua FUNCTION, which Value cannot represent, so the
    // function lives in the registry and this maps "<instance id>:<member>" to
    // its ref. Same mechanism connections use for their handlers.
    std::unordered_map<std::string, int> callbackRefs;
    // xdebug.set_readonly_property: "<instance id>:<member>" -> the value a
    // script reads there, held in the debugger's ref table (an explicit nil
    // included), until the script assigns the member itself.
    struct PropertyOverride
    {
        int ref = LUA_NOREF;
        bool isNil = false;
    };
    std::unordered_map<std::string, PropertyOverride> propertyOverrides;

    // *** MEMBERS THE HOST ADDS: xdebug.add_method, add_property, add_class. ***
    // (owner, 2026-10-14) By member name, each class it was added to: an
    // instance has the one of the most derived class it IsA ("Instance": every
    // instance). They are answered before anything the instance would answer
    // otherwise -- a property, a child, a built-in method -- so a host can also
    // stand in for a member that exists. Values and callbacks live in the
    // debugger's ref table.
    struct AddedMethod
    {
        std::string className;
        int callbackRef = LUA_NOREF;
    };
    struct AddedProperty
    {
        std::string className;
        PropertyOverride value; // the default every instance starts with
        bool readOnly = false;
    };
    std::unordered_map<std::string, std::vector<AddedMethod>> addedMethods;
    std::unordered_map<std::string, std::vector<AddedProperty>> addedProperties;
    // what a script assigned to an added property: instance id -> name -> value
    std::unordered_map<std::uint64_t, std::unordered_map<std::string, PropertyOverride>> addedValues;
    // classes xdebug.add_class made: Instance.new creates them, and they are
    // Instances with no superclass in between
    std::unordered_set<std::string> customClasses;
    // the environment xdebug's routines act on (one per run)
    static inline Impl* active = nullptr;

    // *** WHAT THE SYMBOLIC ENGINE ASKS ABOUT INSTANCES. *** (owner,
    // 2026-10-16: instance tracing, SC-symbolic events) Answered for the
    // active environment; instances go to the engine as opaque pointers.
    static inline symbolic::InstanceOracle oracle{};
    static std::shared_ptr<void> oracleInstanceOf(void* block)
    {
        const auto* box = static_cast<const InstanceBox*>(block);
        return box && box->value ? std::static_pointer_cast<void>(box->value) : std::shared_ptr<void>();
    }
    static std::shared_ptr<void> oracleSignalOf(void* block, std::string* name)
    {
        const auto* box = static_cast<const SignalBox*>(block);
        if (!box)
            return {};
        if (name)
            *name = box->name;
        return std::static_pointer_cast<void>(box->instance.lock());
    }
    static std::uint64_t oracleIdOf(const void* instance)
    {
        return static_cast<const Instance*>(instance)->id();
    }
    static std::uint64_t oracleNextId()
    {
        return active ? active->model.nextInstanceId() : 0;
    }
    static bool oracleUnderGame(const void* instance)
    {
        if (!active || !instance)
            return false;
        const std::shared_ptr<Instance> root = active->model.root();
        if (instance == root.get())
            return true;
        // each ancestor held while it is looked at: a detached chain is
        // owned only from below
        for (std::shared_ptr<Instance> at = static_cast<const Instance*>(instance)->parent(); at; at = at->parent())
            if (at == root)
                return true;
        return false;
    }
    static bool oracleWithin(const void* instance, const void* ancestor)
    {
        if (!instance || !ancestor)
            return false;
        if (instance == ancestor)
            return true;
        for (std::shared_ptr<Instance> at = static_cast<const Instance*>(instance)->parent(); at; at = at->parent())
            if (at.get() == ancestor)
                return true;
        return false;
    }
    static bool oracleConnected(lua_State* state, const void* instance, const std::string& member, bool signal, const void* function)
    {
        if (!active || !instance || !function)
            return false;
        const std::uint64_t id = static_cast<const Instance*>(instance)->id();
        const auto same = [&](int ref) {
            if (ref == LUA_NOREF)
                return false;
            lua_checkstack(state, 1);
            lua_getref(state, ref);
            const bool equal = lua_topointer(state, -1) == function;
            lua_pop(state, 1);
            return equal;
        };
        if (signal)
        {
            const auto found = active->connections.find(signalKey(id, member));
            if (found == active->connections.end())
                return false;
            for (const std::shared_ptr<ConnectionRecord>& connection : found->second)
                if (connection && connection->connected && same(connection->callbackRef))
                    return true;
            return false;
        }
        const auto found = active->callbackRefs.find(std::to_string(id) + ":" + member);
        return found != active->callbackRefs.end() && same(found->second);
    }

    // The definition an instance has for an added member: the most derived of
    // the classes it was added to that the instance IsA.
    template<class T>
    static const T* addedFor(const std::vector<T>& list, const Instance& instance)
    {
        const T* best = nullptr;
        for (const T& entry : list)
            if (instance.isA(entry.className) && (!best || DataModel::classIsA(entry.className, best->className)))
                best = &entry;
        return best;
    }
    const AddedMethod* addedMethod(const Instance& instance, std::string_view name) const
    {
        if (addedMethods.empty())
            return nullptr;
        const auto found = addedMethods.find(std::string(name));
        return found == addedMethods.end() ? nullptr : addedFor(found->second, instance);
    }
    const AddedProperty* addedProperty(const Instance& instance, std::string_view name) const
    {
        if (addedProperties.empty())
            return nullptr;
        const auto found = addedProperties.find(std::string(name));
        return found == addedProperties.end() ? nullptr : addedFor(found->second, instance);
    }
    // While set, the model's writes fire nothing (set_readonly_property).
    int muteModelEvents = 0;
    std::string memoryCategory;
    // MemStorageService is a real service that was present but had no methods,
    // so SetItem/GetItem threw "not a valid member". It is a flat string store.
    std::unordered_map<std::string, std::string> memStorage;
    // DataStoreService. GetDataStore was absent, so every call raised "not a
    // valid member of DataStoreService". Keyed by name + scope, exactly as
    // Roblox partitions them, and the instances are cached so two calls with
    // the same name answer the same object rather than a fresh one each time.
    // Values are held as registry REFS rather than model Values: a DataStore
    // takes any Luau value a script cares to store, including tables, and the
    // Value variant has no table alternative. The registry is shared across all
    // threads of one lua_State, so a ref taken on any coroutine reads back on
    // every other.
    std::unordered_map<std::string, std::unordered_map<std::string, int>> dataStores;
    std::unordered_map<std::string, std::shared_ptr<Instance>> dataStoreObjects;
    // Which bucket each store instance owns. This was briefly a PROPERTY on the
    // instance, which a script could read: ds.__StoreKey answered "testglobal"
    // where a client raises "__StoreKey is not a valid member of DataStore". An
    // emulator-internal member is exactly the tell everything else here works to
    // remove, so the mapping lives beside the store rather than on it.
    std::unordered_map<const Instance*, std::string> dataStoreKeys;
    // PhysicsService collision groups. "Default" always exists on a client and
    // cannot be unregistered; the cap is 32 including it.
    std::vector<std::string> collisionGroups{"Default"};
    std::unordered_map<std::string, bool> collisionGroupPairs;
    int threadIdentity = 2;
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

    // `expected` names the type in the message. lookAt and lookAlong say
    // "Vector3 expected" on a client, not the generic form. Measured, RBX_121.
    static ValueBox* requireValueBox(lua_State* state, int index,
                                     const char* expected = "Roblox datatype")
    {
        ValueBox* box = testValueBox(state, index);
        if (!box)
            luaL_typeerror(state, index, expected);
        return box;
    }

    // debug.info(f, "n") reports a C closure's debug name, and Roblox reports
    // the bare member name -- "Connect", not "RBXScriptSignal.Connect". The
    // dotted forms were an emulator-internal tell. Dynamic names have to be
    // interned because lua_pushcclosure keeps the pointer without copying.
    std::deque<std::string> debugNames;
    const char* internName(std::string_view name)
    {
        for (const std::string& existing : debugNames)
            if (existing == name)
                return existing.c_str();
        debugNames.emplace_back(name);
        return debugNames.back().c_str();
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

    // One closure per method NAME, shared by every instance.
    //
    // Roblox compares member functions by method rather than by instance:
    // a.IsA == b.IsA is true even across classes, and a method used as a table
    // key occupies one slot however many instances it was read from. Minting a
    // closure per read made a method unequal to itself and put two keys in a
    // table. The receiver is argument 1 at call time, never an upvalue, so a
    // single shared closure per name is exactly right.
    void pushMethodClosure(lua_State* state, std::string_view method)
    {
        lua_getfield(state, LUA_REGISTRYINDEX, kMethodCacheKey);
        if (!lua_istable(state, -1))
        {
            lua_pop(state, 1);
            lua_newtable(state);
            lua_pushvalue(state, -1);
            lua_setfield(state, LUA_REGISTRYINDEX, kMethodCacheKey);
        }
        const int cache = lua_gettop(state);

        lua_pushlstring(state, method.data(), method.size());
        lua_rawget(state, cache);
        if (!lua_isnil(state, -1))
        {
            lua_remove(state, cache);
            return;
        }
        lua_pop(state, 1);

        lua_pushlightuserdata(state, this);
        lua_pushlstring(state, method.data(), method.size());
        lua_pushcclosure(state, &lInstanceMethod, internName(method), 2);
        lua_pushlstring(state, method.data(), method.size());
        lua_pushvalue(state, -2);
        lua_rawset(state, cache);
        lua_remove(state, cache);
    }

    void registerMetatables();
    void registerGlobals();
    void registerConstructor(std::string_view name, lua_CFunction constructor);
    void setGlobalInstance(lua_State* state, const char* name, const std::shared_ptr<Instance>& value);
    void installThreadGlobals(lua_State* state);

    void pushInstance(lua_State* state, const std::shared_ptr<Instance>& value);
    void pushValue(lua_State* state, const Value& value);
    void pushRecord(lua_State* state, std::string_view typeName,
        std::vector<RecordField> fields, std::vector<Value> positional = {});
    void pushSequenceRecord(lua_State* state, std::string_view typeName,
        std::string_view childTypeName, std::vector<std::vector<RecordField>> children);
    void registerRecordConstructor(std::string_view name);
    void registerDateTime();
    void pushRecordMethod(lua_State* state, std::string_view method);
    void registerRecordMetatable(std::string_view typeName);
    bool readValue(lua_State* state, int index, Value& value, std::string& error);
    std::shared_ptr<Instance> readInstance(lua_State* state, int index, bool allowNil = false);
    void pushSignal(lua_State* state, const std::shared_ptr<Instance>& instance, std::string signal);
    void pushConnection(lua_State* state, const std::shared_ptr<ConnectionRecord>& connection);
    void pushInstanceArray(lua_State* state, const std::vector<std::shared_ptr<Instance>>& values);
    void pushStringArray(lua_State* state, const std::vector<std::string>& values);

// Path2D control points. They are Path2DControlPoint records rather than
    // model Values, so they cannot live in the instance property map.
    struct Path2DPoint
    {
        UDim2 position;
        UDim2 leftTangent;
        UDim2 rightTangent;
    };
    std::unordered_map<const Instance*, std::vector<Path2DPoint>> path2dPoints;
    // FloatCurve keys, for the same reason: a FloatCurveKey is a record, not a
    // model Value, so it cannot live in the instance property map.
    struct FloatCurveKeyData
    {
        double time = 0.0;
        double value = 0.0;
        EnumValue interpolation;
        double leftTangent = 0.0;
        double rightTangent = 0.0;
    };
    std::unordered_map<const Instance*, std::vector<FloatCurveKeyData>> floatCurveKeys;
    // Metadata set on a DataStore*Options instance, by instance id.
    std::unordered_map<std::uint64_t, int> optionMetadata;
    int dispatchPath2DMethod(lua_State* state, const std::shared_ptr<Instance>& self, std::string_view method);
    int dispatchFloatCurveMethod(lua_State* state, const std::shared_ptr<Instance>& self, std::string_view method);
    // The rectangle a Path2D is measured in: its parent GuiObject's AbsoluteSize.
    Point2 path2dParentSize(const std::shared_ptr<Instance>& self) const;
    // AbsoluteSize for a GuiObject, resolved up the chain the way Roblox does.
    Point2 guiAbsoluteSize(const Instance* instance) const;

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
    // Step every playing tween forward by one frame.
    void advanceTweens(double deltaSeconds);
    // Step every walking humanoid forward by one frame.
    void advanceWalks(double deltaSeconds);
    // QueryDescendants matching. `queried` is the instance the call was made
    // on, which a leading '>' is relative to and which never matches itself.
    [[nodiscard]] bool selectorMatches(const std::shared_ptr<Instance>& candidate,
        const std::vector<SelectorFilter>& compound);
    [[nodiscard]] bool selectorChainMatches(const std::shared_ptr<Instance>& candidate,
        const SelectorBranch& branch, const std::shared_ptr<Instance>& queried);

    std::string encodeJson(lua_State* state, int index, int depth, std::unordered_set<const void*>& visited, std::string& error);
    std::string generateGuid(bool braces) const;

    static int lInstanceIndex(lua_State* state);
    static int lInstanceNewIndex(lua_State* state);
    static int lInstanceNamecall(lua_State* state);
    static int lInstanceMethod(lua_State* state);
    static int lCallbackLookup(lua_State* state);
    static int lInstanceToString(lua_State* state);
    static int lInstanceEqual(lua_State* state);
    static int lSignalEqual(lua_State* state);
    static int lConnectionEqual(lua_State* state);

    static int lValueIndex(lua_State* state);
    static int lValueNewIndex(lua_State* state);
    static int lValueMethod(lua_State* state);
    static int lValueToString(lua_State* state);
    static int lValueEqual(lua_State* state);
    static int lValueAdd(lua_State* state);
    static int lValueSubtract(lua_State* state);
    static int lValueMultiply(lua_State* state);
    static int lValueDivide(lua_State* state);
    // An operand that may be a boxed datatype OR the native vector type.
    Value requireOperand(lua_State* state, int index);
    [[nodiscard]] static Impl* operandOwner(lua_State* state);
    static int lValueFloorDivide(lua_State* state);
    static int lValueDivideBy(lua_State* state, bool floored);
    static int lValueUnaryMinus(lua_State* state);

    static int lSignalIndex(lua_State* state);
    static int lSignalToString(lua_State* state);
    static int lSignalConnect(lua_State* state);
    static int lSignalConnectParallel(lua_State* state);
    static int lSignalOnce(lua_State* state);
    static int lSignalWait(lua_State* state);
    static int lSignalFire(lua_State* state);

    static int lConnectionIndex(lua_State* state);
    static int lConnectionNewIndex(lua_State* state);
    static int lConnectionDisconnect(lua_State* state);
    static int lConnectionToString(lua_State* state);

    static int lInstanceNew(lua_State* state);
    static int lVector2New(lua_State* state);
    static int lVector3New(lua_State* state);
    static int lColor3New(lua_State* state);
    static int lColor3FromRGB(lua_State* state);
    static int lColor3FromHSV(lua_State* state);
    static int lColor3ToHSV(lua_State* state);
    static int lFontFromEnum(lua_State* state);
    static int lFontFromName(lua_State* state);
    static int lFontFromId(lua_State* state);
    static int lInstanceHandleNew(lua_State* state);
    static int lInstanceHandleIndex(lua_State* state);
    static int lInstanceHandleGet(lua_State* state);
    static int lInstanceHandleToString(lua_State* state);
    static int lInstanceHandleEqual(lua_State* state);
    static int lColor3FromHex(lua_State* state);
    static int lUDimNew(lua_State* state);
    static int lUDim2New(lua_State* state);
    static int lUDim2FromScale(lua_State* state);
    static int lUDim2FromOffset(lua_State* state);
    static int lCFrameNew(lua_State* state);
    static int lCFrameAngles(lua_State* state);
    static int lCFrameFromEulerAngles(lua_State* state);
    static int lCFrameLookAt(lua_State* state);
    static int lRectNew(lua_State* state);
    static int lNumberRangeNew(lua_State* state);
    static int lBrickColorNew(lua_State* state);
    static int lSecurityCapabilitiesFromCurrent(lua_State* state);
    static int lContentStatic(lua_State* state);
    void pushBrickColorNearest(lua_State* state, double r, double g, double b);
    static int lRecordNew(lua_State* state);
    static int lRecordIndex(lua_State* state);
    static int lRecordNewIndex(lua_State* state);
    static int lRecordToString(lua_State* state);
    static int lRecordEqual(lua_State* state);
    // Component-wise arithmetic, for the int16 vectors only.
    static int lRecordAdd(lua_State* state);
    static int lRecordSubtract(lua_State* state);
    static int lRecordMultiply(lua_State* state);
    static int lRecordDivide(lua_State* state);
    static int lRecordUnaryMinus(lua_State* state);
    static int int16Arithmetic(lua_State* state, char op);
    static int lRecordMethod(lua_State* state);
    static int lDateTimeStatic(lua_State* state);
    static int lCFrameFromAxisAngle(lua_State* state);
    static int lCFrameFromMatrix(lua_State* state);
    static int lCFrameFromRotationBetweenVectors(lua_State* state);
    static int lCFrameLookAlong(lua_State* state);
    static int lCFrameFromEulerAnglesYXZ(lua_State* state);
    static int lVector3FromNormalId(lua_State* state);
    static int lVector3FromAxis(lua_State* state);

    static int lVectorIndex(lua_State* state);
    static int lVectorToString(lua_State* state);

    static int lVectorMethod(lua_State* state);
    static int lVectorNewIndex(lua_State* state);
    static int lVector2Max(lua_State* state);
    static int lVector2Min(lua_State* state);
    static int lVector3Max(lua_State* state);
    static int lVector3Min(lua_State* state);
    static int lSecretIndex(lua_State* state);
    static int lSecretToString(lua_State* state);
    static int lSecretAffix(lua_State* state);
    static int lRandomNew(lua_State* state);
    static int lRandomIndex(lua_State* state);
    static int lRandomToString(lua_State* state);
    static int lRandomNextInteger(lua_State* state);
    static int lRandomNextNumber(lua_State* state);
    static int lRandomNextUnitVector(lua_State* state);
    static int lRandomClone(lua_State* state);
    static int lRandomShuffle(lua_State* state);

    static int lEnumRootIndex(lua_State* state);
    static void pushEnumType(lua_State* state, Impl* owner, const std::string& enumName);
    static int lEnumsGetEnums(lua_State* state);
    static int lEnumTypeIndex(lua_State* state);
    static int lEnumFromLookup(lua_State* state);
    static int lEnumItemIsA(lua_State* state);
    static int lEnumTypeToString(lua_State* state);
    static int lEnumsToString(lua_State* state);
    static int lEnumGetItems(lua_State* state);

    static int lRequire(lua_State* state);
    static int lLoadString(lua_State* state);
    static int lProfileBegin(lua_State* state);
    static int lGetMemoryCategory(lua_State* state);
    static int lSetMemoryCategory(lua_State* state);
    static int lResetMemoryCategory(lua_State* state);
    static int lDumpCodeSize(lua_State* state);
    static int lProfileEnd(lua_State* state);
    static int lSingletonGlobal(lua_State* state);
    static int lVersion(lua_State* state);
    static int lPrintIdentity(lua_State* state);
    static int lGetHui(lua_State* state);
    static int lIdentifyExecutor(lua_State* state);
    static int lGetHwid(lua_State* state);
    static int lCloneRef(lua_State* state);
    static int lCompareInstances(lua_State* state);
    static int lGetInstances(lua_State* state);
    static int lGetNilInstances(lua_State* state);
    static int lFireClickDetector(lua_State* state);
    static int lFireProximityPrompt(lua_State* state);
    static int lFireSignal(lua_State* state);
    static int lTick(lua_State* state);
    static int lCollectGarbage(lua_State* state);
    static int lGcInfo(lua_State* state);
    static std::size_t guestHeapBytes(lua_State* state);
    static int lElapsedTime(lua_State* state);
    static int lUtf8NormalizeNFC(lua_State* state);
    static int lUtf8NormalizeNFD(lua_State* state);
    static int lUtf8Graphemes(lua_State* state);
    static int lUtf8GraphemesIterator(lua_State* state);
    static int lTaskWait(lua_State* state);
    static int lLegacyWait(lua_State* state);
    static int lTaskSpawn(lua_State* state);
    static int lLegacySpawn(lua_State* state);
    static int lTaskDefer(lua_State* state);
    static int lTaskDelay(lua_State* state);
    static int lLegacyDelay(lua_State* state);
    static int lTaskCancel(lua_State* state);
    static int lTaskSynchronize(lua_State* state);
    static int lTaskDesynchronize(lua_State* state);
    static int lWarn(lua_State* state);
    static int lDumpHeap(lua_State* state);
    static int lLoadModule(lua_State* state);
    static int lTraceRefs(lua_State* state);
    static int lDumpRefs(lua_State* state);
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

namespace
{
// *** A WRITE TO ANY OF THESE ANSWERS "is not a valid member", EXISTING MEMBER
// OR NOT. *** Measured 2026-08-30 (probes SIGNAL1 / WRITELEAK2) against a real
// client:
//
//     signal.NoSuch   = 1   NoSuch is not a valid member of RBXScriptSignal
//     signal.Connect  = 1   Connect is not a valid member of RBXScriptSignal
//     rng.NextNumber  = 1   NextNumber is not a valid member of Random
//
// Note the second and third: the member EXISTS and reads fine, and the write
// still says "not a valid member" -- Roblox does not distinguish read-only from
// unknown on these types, unlike the value datatypes, which answer
// "... is read-only and cannot be assigned to".
//
// Without a __newindex the write fell through to the raw userdata and Luau
// reported "attempt to index RBXScriptSignal with 'NoSuch'", naming no Roblox
// type a script would recognise. That leak is the whole reason this exists: a
// metatable with an __index and no __newindex looks complete until something
// writes to it.
int rejectWriteNamingType(lua_State* state)
{
    // A non-string key is refused the same way a read refuses it, rather than
    // being rendered as the literal "?" this host used to print.
    const std::string keyStorage = checkMemberKey(state, 2, true);
    const char* key = keyStorage.c_str();
    const char* typeName = lua_tostring(state, lua_upvalueindex(1));
    return raiseLuaError(state, "%s is not a valid member of %s",
        key ? key : "?", typeName ? typeName : "?");
}
} // namespace

namespace
{
// *** THE PER-MATERIAL PROPERTIES, MEASURED. *** PhysicalProperties.new(Material)
// used to answer PLASTIC's numbers for every material -- the comment here said
// so outright ("the per-material table is not modelled here"), which made it a
// documented lie rather than a hidden one, and it survived because nothing ever
// checked a second material. Ice alone disproves it: density 0.919 against
// plastic's 0.7, friction 0.02 against 0.3, and a friction WEIGHT of 3 against 1.
//
// All 45 materials captured from a real Roblox client 2026-08-30 (Studio
// harness, probe MATPROPS1) by walking Enum.Material:GetEnumItems(). The digits
// are the client's own %.9g rendering of its float32 values, so narrowing them
// with asFloat32 reproduces the client's stored value exactly -- writing the
// "clean" decimal instead (0.7 for 0.699999988) would round-trip to the same
// float32, but keeping the measured digits means the table can be diffed against
// a fresh capture without a conversion step in between.
struct MaterialProperties
{
    std::string_view material;
    double density;
    double friction;
    double elasticity;
    double frictionWeight;
    double elasticityWeight;
    // The SIXTH value a client prints and exposes as .AcousticAbsorption. The
    // note here used to say "the sixth is 1 and this host has no member for it
    // ... one capture of the field name would settle it" -- so it is settled:
    // the member is AcousticAbsorption, it is readable, and it FOLLOWS THE
    // MATERIAL rather than being the constant 1 this host emitted.
    // Measured 2026-08-30 (probe ACOUSTIC1/ACOUSTIC2).
    double acousticAbsorption;
};

[[nodiscard]] const MaterialProperties* physicalPropertiesFor(std::string_view material)
{
    static constexpr std::array<MaterialProperties, 45> kTable = {{
            {"Plastic", 0.699999988, 0.300000012, 0.5, 1, 1, 0.300000012},
            {"SmoothPlastic", 0.699999988, 0.200000003, 0.5, 1, 1, 0.200000003},
            {"Neon", 0.699999988, 0.300000012, 0.200000003, 1, 1, 0.300000012},
            {"Wood", 0.349999994, 0.479999989, 0.200000003, 1, 1, 0.25},
            {"WoodPlanks", 0.349999994, 0.479999989, 0.200000003, 1, 1, 0.25},
            {"Marble", 2.56299996, 0.200000003, 0.170000002, 1, 1, 0.00999999978},
            {"Basalt", 2.69099998, 0.699999988, 0.150000006, 0.300000012, 1, 0.200000003},
            {"Slate", 2.69099998, 0.400000006, 0.200000003, 1, 1, 0.0299999993},
            {"CrackedLava", 2.69099998, 0.649999976, 0.150000006, 1, 1, 0.349999994},
            {"Concrete", 2.40300012, 0.699999988, 0.200000003, 0.300000012, 1, 0.0500000007},
            {"Limestone", 2.69099998, 0.5, 0.150000006, 1, 1, 0.150000006},
            {"Granite", 2.69099998, 0.400000006, 0.200000003, 1, 1, 0.200000003},
            {"Pavement", 2.69099998, 0.5, 0.170000002, 0.300000012, 1, 0.600000024},
            {"Brick", 1.92200005, 0.800000012, 0.150000006, 0.300000012, 1, 0.349999994},
            {"Pebble", 2.40300012, 0.400000006, 0.170000002, 1, 1.5, 0.400000006},
            {"Cobblestone", 2.69099998, 0.5, 0.170000002, 1, 1, 0.449999988},
            {"Rock", 2.69099998, 0.5, 0.170000002, 1, 1, 0.150000006},
            {"Sandstone", 2.69099998, 0.5, 0.150000006, 5, 1, 0.200000003},
            {"CorrodedMetal", 7.8499999, 0.699999988, 0.200000003, 1, 1, 0.150000006},
            {"DiamondPlate", 7.8499999, 0.349999994, 0.25, 1, 1, 0.0500000007},
            {"Foil", 2.70000005, 0.400000006, 0.25, 1, 1, 0.100000001},
            {"Metal", 7.8499999, 0.400000006, 0.25, 1, 1, 0.100000001},
            {"Grass", 0.899999976, 0.400000006, 0.100000001, 1, 1.5, 0.699999988},
            {"LeafyGrass", 0.899999976, 0.400000006, 0.100000001, 2, 2, 0.75},
            {"Sand", 1.602, 0.5, 0.0500000007, 5, 2.5, 0.550000012},
            {"Fabric", 0.699999988, 0.349999994, 0.0500000007, 1, 1, 0.649999976},
            {"Snow", 0.899999976, 0.300000012, 0.0299999993, 3, 4, 0.800000012},
            {"Mud", 0.899999976, 0.300000012, 0.0700000003, 3, 4, 0.649999976},
            {"Ground", 0.899999976, 0.449999988, 0.100000001, 1, 1, 0.600000024},
            {"Asphalt", 2.3599999, 0.800000012, 0.200000003, 0.300000012, 1, 0.400000006},
            {"Salt", 2.16499996, 0.5, 0.0500000007, 1, 1, 0.150000006},
            {"Ice", 0.91900003, 0.0199999996, 0.150000006, 3, 1, 0.200000003},
            {"Glacier", 0.91900003, 0.0500000007, 0.150000006, 2, 1, 0.699999988},
            {"Glass", 2.40300012, 0.25, 0.200000003, 1, 1, 0.100000001},
            {"ForceField", 2.40300012, 0.25, 0.200000003, 1, 1, 0},
            {"Air", 0.00999999978, 0.00999999978, 0.00999999978, 1, 1, 0.00999999978},
            {"Water", 1, 0.00499999989, 0.00999999978, 1, 1, 0.00999999978},
            {"Cardboard", 0.699999988, 0.5, 0.0500000007, 1, 2, 0.550000012},
            {"Carpet", 1.10000002, 0.400000006, 0.25, 1, 2, 0.649999976},
            {"CeramicTiles", 2.4000001, 0.50999999, 0.200000003, 1, 1, 0.0399999991},
            {"ClayRoofTiles", 2, 0.50999999, 0.200000003, 1, 1, 0.300000012},
            {"RoofShingles", 2.3599999, 0.800000012, 0.200000003, 0.300000012, 1, 0.300000012},
            {"Leather", 0.860000014, 0.349999994, 0.25, 1, 1, 0.649999976},
            {"Plaster", 0.75, 0.600000024, 0.200000003, 0.300000012, 1, 0.300000012},
            {"Rubber", 1.29999995, 1.5, 0.949999988, 3, 2, 0.5},
    }};
    for (const MaterialProperties& row : kTable)
        if (row.material == material)
            return &row;
    return nullptr;
}
} // namespace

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
        pushOwnerClosure(state, &lValueNewIndex, "__newindex"); lua_setfield(state, -2, "__newindex");
        pushOwnerClosure(state, &lValueToString, "__tostring"); lua_setfield(state, -2, "__tostring");
        pushOwnerClosure(state, &lValueEqual, "__eq"); lua_setfield(state, -2, "__eq");
        pushOwnerClosure(state, &lValueAdd, "__add"); lua_setfield(state, -2, "__add");
        pushOwnerClosure(state, &lValueSubtract, "__sub"); lua_setfield(state, -2, "__sub");
        pushOwnerClosure(state, &lValueMultiply, "__mul"); lua_setfield(state, -2, "__mul");
        pushOwnerClosure(state, &lValueDivide, "__div"); lua_setfield(state, -2, "__div");
        pushOwnerClosure(state, &lValueFloorDivide, "__idiv"); lua_setfield(state, -2, "__idiv");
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

    luaL_newmetatable(state, kSecretMeta);
    pushOwnerClosure(state, &lSecretIndex, "__index"); lua_setfield(state, -2, "__index");
    pushOwnerClosure(state, &lSecretToString, "__tostring"); lua_setfield(state, -2, "__tostring");
    lua_pushliteral(state, "Secret"); lua_setfield(state, -2, "__type");
    lua_pushliteral(state, "The metatable is locked"); lua_setfield(state, -2, "__metatable");
    lua_pop(state, 1);

    luaL_newmetatable(state, kRandomMeta);
    pushOwnerClosure(state, &lRandomIndex, "__index"); lua_setfield(state, -2, "__index");
    lua_pushliteral(state, "Random");
    lua_pushcclosure(state, &rejectWriteNamingType, "__newindex", 1);
    lua_setfield(state, -2, "__newindex");
    pushOwnerClosure(state, &lRandomToString, "__tostring"); lua_setfield(state, -2, "__tostring");
    lua_pushliteral(state, "Random"); lua_setfield(state, -2, "__type");
    lua_pushliteral(state, "The metatable is locked"); lua_setfield(state, -2, "__metatable");
    lua_pop(state, 1);

    luaL_newmetatable(state, kInstanceHandleMeta);
    pushOwnerClosure(state, &lInstanceHandleIndex, "__index");
    lua_setfield(state, -2, "__index");
    lua_pushliteral(state, "InstanceHandle");
    lua_pushcclosure(state, &rejectWriteNamingType, "__newindex", 1);
    lua_setfield(state, -2, "__newindex");
    pushOwnerClosure(state, &lInstanceHandleToString, "__tostring");
    lua_setfield(state, -2, "__tostring");
    pushOwnerClosure(state, &lInstanceHandleEqual, "__eq");
    lua_setfield(state, -2, "__eq");
    lua_pushliteral(state, "InstanceHandle"); lua_setfield(state, -2, "__type");
    lua_pushliteral(state, "The metatable is locked"); lua_setfield(state, -2, "__metatable");
    lua_pop(state, 1);

    luaL_newmetatable(state, kSignalMeta);
    pushOwnerClosure(state, &lSignalIndex, "__index"); lua_setfield(state, -2, "__index");
    lua_pushliteral(state, "RBXScriptSignal");
    lua_pushcclosure(state, &rejectWriteNamingType, "__newindex", 1);
    lua_setfield(state, -2, "__newindex");
    pushOwnerClosure(state, &lSignalToString, "__tostring"); lua_setfield(state, -2, "__tostring");
    pushOwnerClosure(state, &lSignalEqual, "__eq"); lua_setfield(state, -2, "__eq");
    lua_pushliteral(state, "RBXScriptSignal"); lua_setfield(state, -2, "__type");
    lua_pushliteral(state, "The metatable is locked"); lua_setfield(state, -2, "__metatable");
    lua_pop(state, 1);

    luaL_newmetatable(state, kConnectionMeta);
    pushOwnerClosure(state, &lConnectionIndex, "__index"); lua_setfield(state, -2, "__index");
    pushOwnerClosure(state, &lConnectionNewIndex, "__newindex"); lua_setfield(state, -2, "__newindex");
    pushOwnerClosure(state, &lConnectionToString, "__tostring"); lua_setfield(state, -2, "__tostring");
    pushOwnerClosure(state, &lConnectionEqual, "__eq"); lua_setfield(state, -2, "__eq");
    lua_pushliteral(state, "RBXScriptConnection"); lua_setfield(state, -2, "__type");
    lua_pushliteral(state, "The metatable is locked"); lua_setfield(state, -2, "__metatable");
    lua_pop(state, 1);
    for (const char* name : kRecordTypeNames)
        registerRecordMetatable(name);
}


void Environment::Impl::registerRecordMetatable(std::string_view typeName)
{
    lua_State* state = globalState;
    luaL_newmetatable(state, recordMetatableName(typeName).c_str());
    pushOwnerClosure(state, &lRecordIndex, "__index"); lua_setfield(state, -2, "__index");
    pushOwnerClosure(state, &lRecordNewIndex, "__newindex"); lua_setfield(state, -2, "__newindex");
    pushOwnerClosure(state, &lRecordToString, "__tostring"); lua_setfield(state, -2, "__tostring");
    pushOwnerClosure(state, &lRecordEqual, "__eq"); lua_setfield(state, -2, "__eq");
    pushOwnerClosure(state, &lRecordAdd, "__add"); lua_setfield(state, -2, "__add");
    pushOwnerClosure(state, &lRecordSubtract, "__sub"); lua_setfield(state, -2, "__sub");
    pushOwnerClosure(state, &lRecordMultiply, "__mul"); lua_setfield(state, -2, "__mul");
    pushOwnerClosure(state, &lRecordDivide, "__div"); lua_setfield(state, -2, "__div");
    pushOwnerClosure(state, &lRecordUnaryMinus, "__unm"); lua_setfield(state, -2, "__unm");
    lua_pushlstring(state, typeName.data(), typeName.size()); lua_setfield(state, -2, "__type");
    lua_pushliteral(state, "The metatable is locked"); lua_setfield(state, -2, "__metatable");
    lua_pop(state, 1);
}

void Environment::Impl::registerConstructor(std::string_view name, lua_CFunction constructor)
{
    lua_newtable(globalState);
    // debug.info(X.new, "n") answers "new" on Roblox for every datatype.
    pushOwnerClosure(globalState, constructor, "new");
    lua_setfield(globalState, -2, "new");
    lua_setglobal(globalState, std::string(name).c_str());
}

namespace
{
// Defined with the other civil-calendar helpers further down; all the unnamed
// namespace blocks in this file are the same namespace.
std::int64_t millisFromCivil(std::int64_t year, unsigned month, unsigned day,
                             unsigned hour, unsigned minute, unsigned second, unsigned milli);
} // namespace

int Environment::Impl::lDateTimeStatic(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const std::string which = lua_tostring(state, lua_upvalueindex(2));
    ActiveStateScope scope(owner, state);

    std::int64_t millis = 0;
    if (which == "now")
    {
        millis = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }
    else if (which == "fromUnixTimestamp")
    {
        millis = static_cast<std::int64_t>(luaL_checknumber(state, 1) * 1000.0);
    }
    else if (which == "fromUnixTimestampMillis")
    {
        millis = static_cast<std::int64_t>(luaL_checknumber(state, 1));
    }
    else if (which == "fromIsoDate")
    {
        const char* text = luaL_checkstring(state, 1);
        int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0, fraction = 0;
        const int parsed = std::sscanf(text, "%d-%d-%dT%d:%d:%d.%dZ",
            &year, &month, &day, &hour, &minute, &second, &fraction);
        if (parsed < 6)
        {
            lua_pushnil(state);
            return 1; // Roblox answers nil for an unparseable ISO string
        }
        millis = millisFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day),
            static_cast<unsigned>(hour), static_cast<unsigned>(minute),
            static_cast<unsigned>(second), static_cast<unsigned>(parsed >= 7 ? fraction : 0));
    }
    else // fromUniversalTime / fromLocalTime; offline there is no timezone, so
    {    // both are UTC.
        millis = millisFromCivil(
            static_cast<std::int64_t>(luaL_optinteger(state, 1, 1970)),
            static_cast<unsigned>(luaL_optinteger(state, 2, 1)),
            static_cast<unsigned>(luaL_optinteger(state, 3, 1)),
            static_cast<unsigned>(luaL_optinteger(state, 4, 0)),
            static_cast<unsigned>(luaL_optinteger(state, 5, 0)),
            static_cast<unsigned>(luaL_optinteger(state, 6, 0)),
            static_cast<unsigned>(luaL_optinteger(state, 7, 0)));
    }

    owner->pushRecord(state, "DateTime", {
        {"UnixTimestampMillis", millis},
        {"UnixTimestamp", static_cast<std::int64_t>(millis / 1000)},
    });
    return 1;
}

void Environment::Impl::registerDateTime()
{
    lua_State* state = globalState;
    lua_newtable(state);
    for (const char* name : {"now", "fromUnixTimestamp", "fromUnixTimestampMillis",
                             "fromIsoDate", "fromUniversalTime", "fromLocalTime"})
    {
        lua_pushlightuserdata(state, this);
        lua_pushstring(state, name);
        lua_pushcclosure(state, &lDateTimeStatic, name, 2);
        lua_setfield(state, -2, name);
    }
    lua_setglobal(state, "DateTime");
}

void Environment::Impl::registerRecordConstructor(std::string_view name)
{
    lua_newtable(globalState);
    lua_pushlightuserdata(globalState, this);
    lua_pushlstring(globalState, name.data(), name.size());
    lua_pushcclosure(globalState, &lRecordNew, "new", 2);
    lua_setfield(globalState, -2, "new");
    lua_setglobal(globalState, std::string(name).c_str());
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
    pushOwnerClosure(state, &lInstanceNew, "new");
    lua_setfield(state, -2, "new");
    lua_setglobal(state, "Instance");

    // Registry, not a global: the guest must not see it. See kCallbackLookupKey.
    pushOwnerClosure(state, &lCallbackLookup, "callbacklookup");
    lua_setfield(state, LUA_REGISTRYINDEX, kCallbackLookupKey);

    registerConstructor("Vector2", &lVector2New);
    lua_getglobal(state, "Vector2");
    pushValue(state, Vector2{}); lua_setfield(state, -2, "zero");
    pushValue(state, Vector2{1.0, 1.0}); lua_setfield(state, -2, "one");
    // Roblox's Vector2 also carries the axis unit vectors and the component-wise
    // max/min helpers. A build that enumerates the table sees the difference.
    pushValue(state, Vector2{1.0, 0.0}); lua_setfield(state, -2, "xAxis");
    pushValue(state, Vector2{0.0, 1.0}); lua_setfield(state, -2, "yAxis");
    pushOwnerClosure(state, &lVector2Max, "max"); lua_setfield(state, -2, "max");
    pushOwnerClosure(state, &lVector2Min, "min"); lua_setfield(state, -2, "min");
    lua_pop(state, 1);

    registerConstructor("Vector3", &lVector3New);
    lua_getglobal(state, "Vector3");
    pushValue(state, Vector3{}); lua_setfield(state, -2, "zero");
    pushValue(state, Vector3{1.0, 1.0, 1.0}); lua_setfield(state, -2, "one");
    pushValue(state, Vector3{1.0, 0.0, 0.0}); lua_setfield(state, -2, "xAxis");
    pushValue(state, Vector3{0.0, 1.0, 0.0}); lua_setfield(state, -2, "yAxis");
    pushValue(state, Vector3{0.0, 0.0, 1.0}); lua_setfield(state, -2, "zAxis");
    pushOwnerClosure(state, &lVector3FromNormalId, "FromNormalId");
    lua_setfield(state, -2, "FromNormalId");
    pushOwnerClosure(state, &lVector3FromAxis, "FromAxis");
    lua_setfield(state, -2, "FromAxis");
    // Roblox carries both capitalisations of these two, and max/min besides.
    pushOwnerClosure(state, &lVector3FromNormalId, "fromNormalId");
    lua_setfield(state, -2, "fromNormalId");
    pushOwnerClosure(state, &lVector3FromAxis, "fromAxis");
    lua_setfield(state, -2, "fromAxis");
    pushOwnerClosure(state, &lVector3Max, "max"); lua_setfield(state, -2, "max");
    pushOwnerClosure(state, &lVector3Min, "min"); lua_setfield(state, -2, "min");
    lua_pop(state, 1);

    registerConstructor("Color3", &lColor3New);
    lua_getglobal(state, "Color3");
    pushOwnerClosure(state, &lColor3FromRGB, "fromRGB"); lua_setfield(state, -2, "fromRGB");
    pushOwnerClosure(state, &lColor3FromHSV, "fromHSV"); lua_setfield(state, -2, "fromHSV");
    pushOwnerClosure(state, &lColor3FromHex, "fromHex"); lua_setfield(state, -2, "fromHex");
    // Color3.toHSV was absent, so the call was a nil index rather than the
    // argument error a client gives. Both spellings exist on a client: the
    // library function Color3.toHSV(c) and the method c:ToHSV().
    pushOwnerClosure(state, &lColor3ToHSV, "toHSV"); lua_setfield(state, -2, "toHSV");
    lua_pop(state, 1);

    // InstanceHandle is a plain table carrying only `new` -- measured: its only
    // key is "new", and Random is the same shape, so the methods live on the
    // instance metatable rather than on the library table.
    lua_newtable(state);
    pushOwnerClosure(state, &lInstanceHandleNew, "new");
    lua_setfield(state, -2, "new");
    lua_setglobal(state, "InstanceHandle");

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
    // fromOrientation is the YXZ pair of ToOrientation, NOT an alias for
    // Angles/XYZ. Aliasing it meant fromOrientation and ToOrientation used two
    // different rotation orders and could not round-trip through each other.
    pushOwnerClosure(state, &lCFrameFromEulerAnglesYXZ, "fromOrientation");
    lua_setfield(state, -2, "fromOrientation");
    pushOwnerClosure(state, &lCFrameFromEulerAngles, "fromEulerAngles");
    lua_setfield(state, -2, "fromEulerAngles");
    pushOwnerClosure(state, &lCFrameFromEulerAnglesYXZ, "fromEulerAnglesYXZ");
    lua_setfield(state, -2, "fromEulerAnglesYXZ");
    pushOwnerClosure(state, &lCFrameFromAxisAngle, "fromAxisAngle");
    lua_setfield(state, -2, "fromAxisAngle");
    pushOwnerClosure(state, &lCFrameFromMatrix, "fromMatrix");
    lua_setfield(state, -2, "fromMatrix");
    pushOwnerClosure(state, &lCFrameFromRotationBetweenVectors, "fromRotationBetweenVectors");
    lua_setfield(state, -2, "fromRotationBetweenVectors");
    pushOwnerClosure(state, &lCFrameLookAlong, "lookAlong");
    lua_setfield(state, -2, "lookAlong");
    pushValue(state, CFrame{}); lua_setfield(state, -2, "identity");
    lua_pop(state, 1);

    registerConstructor("Rect", &lRectNew);
    registerConstructor("NumberRange", &lNumberRangeNew);
    registerConstructor("Random", &lRandomNew);

    // Datatypes modelled as records. Path2DControlPoint is needed by Luraph
    // v14.8+ builds, which call `Path2DControlPoint.new(...)` during setup.
    // Supplying it from a Lua prelude instead is detected: the build answers a
    // Lua closure where a C one belongs by diverting into a silent
    // non-terminating loop, which is what made these samples look like they
    // "spin" for 25s. Without any prelude the same sample fails in 0.03s
    // naming this exact global.
    for (const char* name : kRecordTypeNames)
        registerRecordConstructor(name);
    // Font's three extra constructors. The library table carried only `new`,
    // so fromEnum/fromName/fromId were nil calls. This has to run AFTER the
    // record constructors above create the Font global -- placed before them,
    // it silently did nothing because lua_getglobal("Font") was still nil.
    lua_getglobal(state, "Font");
    if (lua_istable(state, -1))
    {
        pushOwnerClosure(state, &lFontFromEnum, "fromEnum");
        lua_setfield(state, -2, "fromEnum");
        pushOwnerClosure(state, &lFontFromName, "fromName");
        lua_setfield(state, -2, "fromName");
        pushOwnerClosure(state, &lFontFromId, "fromId");
        lua_setfield(state, -2, "fromId");
    }
    lua_pop(state, 1);

    // DateTime is the exception: Roblox gives it static constructors and no
    // `new` at all, so its table is rebuilt rather than taking the default.
    registerDateTime();

    // *** Content's table is REPLACED, not extended. *** A client has exactly
    // none / fromUri / fromAssetId / fromObject and NO `new`; the generic record
    // constructor gave this host a `new` and none of the four, so keeping the
    // old table would leave a static a client does not have sitting next to the
    // ones it does. `Content.new` is a reverse-direction tamper tell: a probe
    // that expects it to be absent finds it here.
    lua_newtable(state);
    for (const char* name : {"fromUri", "fromAssetId", "fromObject"})
    {
        lua_pushlightuserdata(state, this);
        lua_pushstring(state, name);
        lua_pushcclosure(state, &lContentStatic, name, 2);
        lua_setfield(state, -2, name);
    }
    // `none` is a VALUE, not a function -- Content.none is indexed, never
    // called. Componentwise equality makes it compare equal to any other empty
    // Content, which is what a client does (none == none is true).
    pushRecord(state, "Content", {
        {"SourceType", EnumValue{"ContentSourceType", "None", 0}},
        {"Uri", Value{std::monostate{}}},
        {"Object", Value{std::monostate{}}},
    });
    lua_setfield(state, -2, "none");
    lua_setglobal(state, "Content");

    // SecurityCapabilities carries a second static a client has and the generic
    // record table does not: fromCurrent(). Measured to return the SAME 42-name
    // set at LocalScript level and at plugin level, so it is not gated on the
    // caller's context in the place tested.
    lua_getglobal(state, "SecurityCapabilities");
    if (lua_istable(state, -1))
    {
        pushOwnerClosure(state, &lSecurityCapabilitiesFromCurrent, "fromCurrent");
        lua_setfield(state, -2, "fromCurrent");
    }
    lua_pop(state, 1);

    // BrickColor keeps `new` but also carries palette lookups and the named
    // shorthands, which the generic record constructor does not provide.
    lua_getglobal(state, "BrickColor");
    if (lua_istable(state, -1))
    {
        for (const char* name : {"palette", "random", "Red", "Green", "Blue", "Yellow",
                                 "White", "Black", "Gray", "DarkGray"})
        {
            lua_pushlightuserdata(state, this);
            lua_pushstring(state, name);
            lua_pushcclosure(state, &lBrickColorNew, name, 2);
            lua_setfield(state, -2, name);
        }
    }
    lua_pop(state, 1);

    // Enum is a userdata on Roblox, not a table: type(Enum) is "userdata" and
    // typeof(Enum) is "Enums". A plain table answered "table" to both.
    lua_newuserdata(state, 1);
    lua_newtable(state);
    pushOwnerClosure(state, &lEnumRootIndex, "Enum.__index");
    lua_setfield(state, -2, "__index");
    // *** A WRITE NAMES THE TYPE; A READ QUOTES THE PATH. *** Measured
    // 2026-08-30 (probe ENUM1) against a real client:
    //
    //   read   Enum.Axis.NoSuchItem   NoSuchItem is not a valid member of "Enum.Axis"
    //   write  Enum.Axis = 1          Axis is not a valid member of Enums
    //   write  Enum.Axis.X = 1        X is not a valid member of Enum
    //
    // Neither the Enums root nor an enum type had a __newindex, so both fell
    // through to Luau's raw "attempt to index Enums with 'Axis'", which names
    // no Roblox type at all. EnumItem already had one and was already right.
    lua_pushliteral(state, "Enums");
    lua_pushcclosure(state, [](lua_State* L) -> int {
        // A non-string key is refused with the bare argument error, not printed
        // as the literal "?". Measured RAWIDX1.
        const std::string keyStorage = checkMemberKey(L, 2, true);
        const char* typeName = lua_tostring(L, lua_upvalueindex(1));
        return raiseLuaError(L, "%s is not a valid member of %s",
            keyStorage.c_str(), typeName ? typeName : "?");
    }, "__newindex", 1);
    lua_setfield(state, -2, "__newindex");
    lua_pushliteral(state, "Enums");
    lua_setfield(state, -2, "__type");
    pushOwnerClosure(state, &lEnumsToString, "__tostring");
    lua_setfield(state, -2, "__tostring");
    lua_pushliteral(state, "The metatable is locked");
    lua_setfield(state, -2, "__metatable");
    lua_setmetatable(state, -2);
    lua_setglobal(state, "Enum");

    // Roblox's `vector` library produces real Vector3 values: typeof answers
    // "Vector3" where stock Luau answers "vector". Luau keeps one metatable per
    // type for everything except tables and userdata, and a __type on it
    // overrides the reported name globally -- which is how Roblox does it.
    // Arithmetic and field access on vectors are handled by the VM before any
    // metamethod lookup, so a name-only metatable changes nothing else.
    lua_pushvector(state, 0.0f, 0.0f, 0.0f);
    lua_newtable(state);
    lua_pushliteral(state, "Vector3");
    lua_setfield(state, -2, "__type");
    lua_pushliteral(state, "The metatable is locked");
    lua_setfield(state, -2, "__metatable");
    // X/Y/Z are answered by the VM itself; everything else a Vector3 carries --
    // Magnitude, Unit and the methods -- comes through here.
    // Without this the NATIVE Luau conversion runs and prints a float32 at full
    // double width -- Vector3.new(1.1, 0, 0) came out "1.100000023841858, 0, 0"
    // where the boxed Vector2 answers "1.1, 0" for the same number. Two
    // datatypes in one host rendering one value differently is wrong whichever
    // is right, and 16 digits for a float32 component matches nothing a client
    // does.
    //
    // *** MEASURED 2026-08-30 (probe FMT1), and the answer was NEITHER option
    // this note offered. *** It asked whether Vector3 renders like Vector2
    // ("1.1, 0, 0") or like PhysicalProperties ("1.10000002, 0, 0"). A client
    // does neither:
    //
    //     tostring(Vector3.new(0.1, 1/3, -2.5))
    //       0.10000000149011612, 0.3333333432674408, -2.5
    //
    // That is Luau's own NUMBER formatting -- wider than the %.9g the other
    // vector datatypes use and far wider than %g -- which is why formatLuauNumber
    // exists. A bare Vector3 is the only datatype that renders this way; the SAME
    // vector embedded in a Ray or a Region3 prints at %.9g. Both are pinned in
    // tests/tostring_formatting_runtime.cmake.
    pushOwnerClosure(state, &lVectorToString, "__tostring");
    lua_setfield(state, -2, "__tostring");
    pushOwnerClosure(state, &lVectorIndex, "__index");
    lua_setfield(state, -2, "__index");
    // Without this, `v.X = 5` reports "attempt to index Vector3 with 'X'";
    // Roblox says the member cannot be assigned to.
    pushOwnerClosure(state, &lVectorNewIndex, "__newindex");
    lua_setfield(state, -2, "__newindex");
    lua_setmetatable(state, -2);
    lua_pop(state, 1);

    // The rest of the documented debug library. Roblox has these in every
    // context, so they live here rather than in the executor half.
    lua_getglobal(state, "debug");
    if (lua_istable(state, -1))
    {
        const int debugTable = lua_gettop(state);
        // Roblox's debug table has twelve members and a build can enumerate it.
        // Both the set and the order are observable, and the order follows the
        // hash layout, which follows insertion order -- so this sequence is
        // chosen to reproduce the order a live client reports, not for looks.
        // What dumpheap/loadmodule/tracerefs/dumprefs return has not been
        // harvested from a client; they accept their arguments and report
        // nothing rather than invent an answer.
        pushOwnerClosure(state, &lResetMemoryCategory, "resetmemorycategory");
        lua_setfield(state, debugTable, "resetmemorycategory");
        pushOwnerClosure(state, &lGetMemoryCategory, "getmemorycategory");
        lua_setfield(state, debugTable, "getmemorycategory");
        pushOwnerClosure(state, &lProfileEnd, "profileend");
        lua_setfield(state, debugTable, "profileend");
        pushOwnerClosure(state, &lDumpHeap, "dumpheap");
        lua_setfield(state, debugTable, "dumpheap");
        pushOwnerClosure(state, &lDumpCodeSize, "dumpcodesize");
        lua_setfield(state, debugTable, "dumpcodesize");
        pushOwnerClosure(state, &lProfileBegin, "profilebegin");
        lua_setfield(state, debugTable, "profilebegin");
        pushOwnerClosure(state, &lDumpRefs, "dumprefs");
        lua_setfield(state, debugTable, "dumprefs");
        pushOwnerClosure(state, &lLoadModule, "loadmodule");
        lua_setfield(state, debugTable, "loadmodule");
        pushOwnerClosure(state, &lSetMemoryCategory, "setmemorycategory");
        lua_setfield(state, debugTable, "setmemorycategory");
        pushOwnerClosure(state, &lTraceRefs, "tracerefs");
        lua_setfield(state, debugTable, "tracerefs");
    }
    lua_pop(state, 1);

    lua_newtable(state);
    // `wait` suspends its caller, so it needs the resume continuation.
    // `spawn`/`defer`/`delay` do not suspend the caller themselves -- the
    // thread they create is what suspends -- so they stay ordinary closures.
    // The insertion order is deliberate. `pairs` over a Luau table follows the
    // hash layout, which depends on the order the keys went in, and a build that
    // enumerates `task` sees that order. This sequence reproduces the order a
    // live Roblox client reports; changing it changes observable behaviour.
    pushOwnerClosure(state, &lTaskSpawn, "spawn"); lua_setfield(state, -2, "spawn");
    pushYieldingOwnerClosure(state, &lTaskWait, "wait"); lua_setfield(state, -2, "wait");
    pushOwnerClosure(state, &lTaskDefer, "defer"); lua_setfield(state, -2, "defer");
    pushOwnerClosure(state, &lTaskDelay, "delay"); lua_setfield(state, -2, "delay");
    pushOwnerClosure(state, &lTaskCancel, "cancel"); lua_setfield(state, -2, "cancel");
    pushOwnerClosure(state, &lTaskDesynchronize, "desynchronize"); lua_setfield(state, -2, "desynchronize");
    pushOwnerClosure(state, &lTaskSynchronize, "synchronize"); lua_setfield(state, -2, "synchronize");
    lua_setglobal(state, "task");

    // *** LUAU'S SANDBOX REMOVES collectgarbage AND ROBLOX PUTS IT BACK. *** It
    // is a base Lua global, present in every other Lua and Luau environment, so
    // its absence is a cheap early tell. Measured as a function on a client,
    // RBX_123 -- the TYPE is all that was captured, so the option handling below
    // is documented behaviour rather than measured.
    pushOwnerClosure(state, &lCollectGarbage, "collectgarbage");
    lua_setglobal(state, "collectgarbage");
    pushOwnerClosure(state, &lGcInfo, "gcinfo");
    lua_setglobal(state, "gcinfo");
    pushYieldingOwnerClosure(state, &lLegacyWait, "wait"); lua_setglobal(state, "wait");
    pushOwnerClosure(state, &lLegacySpawn, "spawn"); lua_setglobal(state, "spawn");
    pushOwnerClosure(state, &lLegacyDelay, "delay"); lua_setglobal(state, "delay");
    pushOwnerClosure(state, &lTick, "tick"); lua_setglobal(state, "tick");
    pushOwnerClosure(state, &lElapsedTime, "time"); lua_setglobal(state, "time");
    pushOwnerClosure(state, &lElapsedTime, "elapsedTime"); lua_setglobal(state, "elapsedTime");
    pushOwnerClosure(state, &lElapsedTime, "ElapsedTime"); lua_setglobal(state, "ElapsedTime");
    // The capitalised aliases exist too. Version and ElapsedTime already had
    // theirs; Wait, Spawn and Delay did not, so `Spawn()` answered "attempt to
    // call a nil value" where a client answers "Spawn function requires 1
    // argument" -- a message a sample harvests, so the alias has to be there for
    // the text to be reachable at all.
    pushYieldingOwnerClosure(state, &lLegacyWait, "Wait"); lua_setglobal(state, "Wait");
    pushOwnerClosure(state, &lLegacySpawn, "Spawn"); lua_setglobal(state, "Spawn");
    pushOwnerClosure(state, &lLegacyDelay, "Delay"); lua_setglobal(state, "Delay");
    // Roblox adds nfcnormalize, nfdnormalize and graphemes to the stock Luau
    // utf8 library. This host has no Unicode normalisation tables, so the
    // normalisers validate and pass text through rather than silently claiming
    // to have normalised it.
    lua_getglobal(state, "utf8");
    if (lua_istable(state, -1))
    {
        pushOwnerClosure(state, &lUtf8NormalizeNFC, "nfcnormalize");
        lua_setfield(state, -2, "nfcnormalize");
        pushOwnerClosure(state, &lUtf8NormalizeNFD, "nfdnormalize");
        lua_setfield(state, -2, "nfdnormalize");
        pushOwnerClosure(state, &lUtf8Graphemes, "graphemes");
        lua_setfield(state, -2, "graphemes");
    }
    lua_pop(state, 1);

    pushOwnerClosure(state, &lWarn, "warn"); lua_setglobal(state, "warn");
    pushOwnerClosure(state, &lRequire, "require"); lua_setglobal(state, "require");

    // Executor-oriented compatibility globals are intentionally absent from
    // normal --roblox runs.  --executor enables them while still keeping all
    // behavior inside this process and the offline DataModel.
    if (config.executor)
    {
        // getgenv/getrenv are registered by ExecutorEnvironment, which splits the
        // environment into the executor half and the Roblox half. A version here
        // returning LUA_GLOBALSINDEX for BOTH names used to be installed first and
        // silently overwritten -- correct only by registration order, and wrong
        // the moment that order changed.
        pushOwnerClosure(state, &lGetHui, "gethui"); lua_setglobal(state, "gethui");
        pushOwnerClosure(state, &lIdentifyExecutor, "identifyexecutor"); lua_setglobal(state, "identifyexecutor");
        pushOwnerClosure(state, &lIdentifyExecutor, "getexecutorname"); lua_setglobal(state, "getexecutorname");
        // Executor-only hardware id. A protector reads it and sends it to its
        // license server; absent, the request goes out with an empty hwid.
        // Registered as a global here (inside `if (config.executor)`), so it is
        // reachable directly and via getgenv(), and never present under --roblox.
        pushOwnerClosure(state, &lGetHwid, "gethwid"); lua_setglobal(state, "gethwid");
        pushOwnerClosure(state, &lGetHwid, "get_hwid"); lua_setglobal(state, "get_hwid");
        pushOwnerClosure(state, &lCloneRef, "cloneref"); lua_setglobal(state, "cloneref");
        pushOwnerClosure(state, &lCloneRef, "clonefunction"); lua_setglobal(state, "clonefunction");
        pushOwnerClosure(state, &lCompareInstances, "compareinstances"); lua_setglobal(state, "compareinstances");
        pushOwnerClosure(state, &lGetInstances, "getinstances"); lua_setglobal(state, "getinstances");
        pushOwnerClosure(state, &lGetNilInstances, "getnilinstances"); lua_setglobal(state, "getnilinstances");
        pushOwnerClosure(state, &lFireClickDetector, "fireclickdetector"); lua_setglobal(state, "fireclickdetector");
        pushOwnerClosure(state, &lFireProximityPrompt, "fireproximityprompt"); lua_setglobal(state, "fireproximityprompt");
        pushOwnerClosure(state, &lFireSignal, "firesignal"); lua_setglobal(state, "firesignal");

        executorEnvironment = std::make_unique<ExecutorEnvironment>(
            state, compile, config.unsafe, config.debugger, config.debuggerScript,
            config.sandbox);
        executorEnvironment->install();
        executorEnvironment->setDebuggerCatching(config.catchErrors);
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
        executorEnvironment->setDebuggerCatching(config.catchErrors);
    }


    // Roblox locks the string metatable: getmetatable("") answers with a string
    // rather than the table, and setmetatable on it raises. Done here, before
    // luaL_sandbox freezes it. getrawmetatable still reaches the real table.
    lua_pushliteral(state, "");
    if (lua_getmetatable(state, -1))
    {
        lua_pushliteral(state, "The metatable is locked");
        lua_setfield(state, -2, "__metatable");
        lua_pop(state, 1);
    }
    lua_pop(state, 1);

    // Roblox defines loadstring in every context; it simply refuses to run on
    // a client. Registering it only in executor mode made it nil under
    // --roblox, which a script can tell apart from the real thing.
    pushOwnerClosure(state, &lLoadString, "loadstring");
    lua_setglobal(state, "loadstring");

    // The rest of the documented RobloxGlobals surface. Each singleton getter
    // carries its class name as a second upvalue.
    for (const char* className : {"GlobalSettings", "Stats", "UserSettings",
                                  "DebuggerManager", "PluginManager"})
    {
        lua_pushlightuserdata(state, this);
        lua_pushstring(state, className);
        lua_pushcclosure(state, &lSingletonGlobal, className, 2);
        lua_setglobal(state,
            std::strcmp(className, "GlobalSettings") == 0 ? "settings"
            : std::strcmp(className, "Stats") == 0 ? "stats"
            : className);
    }

    pushOwnerClosure(state, &lVersion, "version");
    lua_setglobal(state, "version");
    // Roblox carries both spellings, as two distinct closures: rawequal of the
    // pair is false there, so an alias would itself be a tell.
    pushOwnerClosure(state, &lVersion, "Version");
    lua_setglobal(state, "Version");
    pushOwnerClosure(state, &lPrintIdentity, "printidentity");
    lua_setglobal(state, "printidentity");

    // ypcall is the deprecated spelling of pcall and is literally the same
    // function on Roblox, not a wrapper.
    lua_getglobal(state, "pcall");
    lua_setglobal(state, "ypcall");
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
    // Roblox exposes the Workspace under both spellings, and they are the same
    // object: `workspace == Workspace` is true there. Here the capitalised one
    // did not exist at all, so the comparison ran against nil -- a one-line tell
    // that published anti-tamper code checks for directly.
    setGlobalInstance(state, "Workspace", model.workspace());
    lua_pushnil(state); lua_setglobal(state, "script");
}

void Environment::Impl::installThreadGlobals(lua_State* state)
{
    // What a script sees when it iterates getfenv(). Everything else -- print,
    // game, workspace, the libraries -- stays reachable through the sandboxed
    // environment's __index but is deliberately not written here, so iterating
    // the environment lists what the script owns rather than the whole host.
    //
    // *** THE INSERTION ORDER IS WHAT next() SHOWS. *** A server Script in
    // Studio walks its getfenv() as `_G script shared` (probe LPHW_390e_1,
    // 2026-10-17); inserting script, shared, _G walked `_G shared script`, and a
    // Luraph v15.1 build walks exactly this table and hashes the keys. Three
    // orders give the measured walk for these three keys -- (script, _G,
    // shared), (_G, script, shared), (shared, script, _G) -- and a fourth key a
    // script adds would tell them apart; this is the first of them.
    if (script)
        setGlobalInstance(state, "script", script);
    else
    {
        lua_pushnil(state);
        lua_setglobal(state, "script");
    }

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

    // One userdata per instance, for the lifetime of that instance.
    //
    // Roblox hands back the same object every time: `rawequal(workspace,
    // workspace)` is true, two GetService calls for the same service are the
    // same value, and an instance can be used as a table key and found again.
    // Minting a fresh box per read broke all three -- and only rawequal shows
    // it, because __eq compared the underlying instance and so looked right.
    // The cache holds weak values so an unreferenced wrapper is still collected.
    lua_getfield(state, LUA_REGISTRYINDEX, kInstanceCacheKey);
    if (!lua_istable(state, -1))
    {
        lua_pop(state, 1);
        lua_newtable(state);
        lua_newtable(state);
        lua_pushliteral(state, "v");
        lua_setfield(state, -2, "__mode");
        lua_setmetatable(state, -2);
        lua_pushvalue(state, -1);
        lua_setfield(state, LUA_REGISTRYINDEX, kInstanceCacheKey);
    }
    const int cache = lua_gettop(state);

    lua_pushlightuserdata(state, value.get());
    lua_rawget(state, cache);
    if (!lua_isnil(state, -1))
    {
        lua_remove(state, cache); // leave only the cached wrapper
        return;
    }
    lua_pop(state, 1);

    pushBox<InstanceBox>(state, kInstanceMeta, InstanceBox{this, value});
    lua_pushlightuserdata(state, value.get());
    lua_pushvalue(state, -2);
    lua_rawset(state, cache);
    lua_remove(state, cache);
}

namespace {
double asFloat32(double value);
// Lerp the way a client does: FLOAT32 THROUGHOUT, as a + (b - a) * t, rounding
// after every operation. This host used to evaluate in double and round once at
// the end, which is a different number -- measured 10/10 against Studio on
// Vector2, Vector3 and UDim2 (RBX_61). The two double forms, a+(b-a)*t and
// a*(1-t)+b*t, are indistinguishable from each other because they only differ
// below the final rounding; the float32 one is not.
inline double lerpFloat32(double from, double to, double alpha)
{
    const double t = asFloat32(alpha);
    return asFloat32(asFloat32(from) + asFloat32(asFloat32(asFloat32(to) - asFloat32(from)) * t));
}
// MAGNITUDE IS FLOAT32 AT EVERY STEP, not a double computation narrowed once.
//
// Measured: GetTangentOnCurve returns components identical to the last digit on
// both sides -- (15.214280128479004, -34.0535888671875) -- and magnitudes that
// differ:
//
//     f32(sqrt(double x*x + y*y))           37.297737121582031   narrowed once
//     f32(sqrt(f32(f32(x*x) + f32(y*y))))   37.297740936279297   a client
//
// hypot in double narrowed at the end gives the first one too. The two models
// disagree on 17.1% of random Vector2 and 19.0% of random Vector3 magnitudes,
// always by exactly one ULP -- so this is invisible to any test built from
// Pythagorean triples or trivial vectors, where they agree by construction.
//
// Same rule as lerpFloat32 above, Cross, NextUnitVector and the UDim2 scales:
// *** narrow BEFORE the arithmetic, not after. *** Five places now.
inline double magnitudeFloat32(double x, double y)
{
    return asFloat32(std::sqrt(asFloat32(asFloat32(x * x) + asFloat32(y * y))));
}
inline double magnitudeFloat32(double x, double y, double z)
{
    return asFloat32(std::sqrt(asFloat32(
        asFloat32(asFloat32(x * x) + asFloat32(y * y)) + asFloat32(z * z))));
}

// Vector3.Unit, at the width a client computes it. Measured 2026-09-03 (probe
// VECUNIT1): the BOXED property, the NATIVE vector's property and
// vector.normalize all agree on a client, and all three are float32 --
//
//     Vector3.new(1, 2, 3).Unit  ->  ... 0.80178368091583252
//
// where dividing by a DOUBLE magnitude and narrowing afterwards gives
// 0.80178374052047729. Only the third component differs, and only for vectors
// whose magnitude is not exact, so every Pythagorean-triple test agrees either
// way -- the same one-ULP trap magnitudeFloat32 above documents.
//
// No zero guard: a client answers -nan(ind) for the unit of a zero vector, and
// dividing by the zero magnitude reproduces that. `unit()` further up DOES
// guard and is left alone -- it serves CFrame construction and Ray.Unit, whose
// behaviour has not been measured.
inline Vector3 unitFloat32(Vector3 value)
{
    // *** TWO THINGS ARE LOAD-BEARING HERE, and each was verified to matter on
    // its own against the captured rows: the components are narrowed BEFORE any
    // arithmetic, and the division is a RECIPROCAL MULTIPLY. Dividing by the
    // magnitude, even with narrowed inputs, gives 0.26726120710372925 for
    // (0.1, 0.2, 0.3) where a client gives 0.26726123690605164 -- and a
    // reciprocal WITHOUT narrowing gets the third component wrong instead. Only
    // both together reproduce all five measured vectors.
    const double x = asFloat32(value.x);
    const double y = asFloat32(value.y);
    const double z = asFloat32(value.z);
    const double inverse = asFloat32(1.0 / magnitudeFloat32(x, y, z));
    return {asFloat32(x * inverse), asFloat32(y * inverse), asFloat32(z * inverse)};
}

// KeyCode -> the legend on the UNSHIFTED US key, which is what a client
// answers -- NOT the ASCII character of the KeyCode's value. The two differ
// wherever the code names a shifted symbol:
//
//     Hash (35) -> "3"      At (64) -> "2"      Caret (94) -> "6"
//     Plus (43) -> "="      Question (63) -> "/"  Underscore (95) -> "-"
//
// Letters answer UPPERCASE though their values are the lowercase ASCII codes,
// gamepad codes answer their own enum NAME, and everything else -- every
// function, arrow, modifier and mouse code, and all but three keypad keys --
// answers the EMPTY string. Captured 2026-09-03 (probe KEYSTR2): 89 of the
// 283 KeyCodes are non-empty, and these are they.
// *** A CALLBACK MEMBER IS WRITE-ONLY, AND SAYS SO. *** Reading one does not
// answer nil and does not say "not a valid member" -- it raises its own
// sentence, and WRITING accepts anything at all, a non-function included.
// Measured 2026-09-03 (probe CALLBACK1):
//
//     bf.OnInvoke            -> OnInvoke is a callback member of
//                               BindableFunction; you can only set the callback
//                               value, get is not available
//     bf.OnInvoke = 5        -> accepted
//     bf.OnInvoke = f; bf:Invoke(21) -> 42, so the callback is really wired
//
// All four were simply absent here, so a script assigning RemoteFunction
// .OnServerInvoke -- which is most scripts that use one -- got "not a valid
// member" on a member that exists.
[[nodiscard]] inline bool isCallbackMember(std::string_view className,
                                           std::string_view member) noexcept
{
    return (className == "BindableFunction" && member == "OnInvoke")
        || (className == "RemoteFunction"
            && (member == "OnServerInvoke" || member == "OnClientInvoke"))
        || (className == "MarketplaceService" && member == "ProcessReceipt");
}

const std::unordered_map<std::int64_t, std::string_view>& keyCodeLegends()
{
    static const std::unordered_map<std::int64_t, std::string_view> data = {
        {32, " "}, {34, "'"}, {35, "3"}, {36, "4"}, {37, "5"}, {38, "7"}, {39, "'"}, {40, "9"},
        {41, "0"}, {42, "8"}, {43, "="}, {44, ","}, {45, "-"}, {46, "."}, {47, "/"}, {48, "0"},
        {49, "1"}, {50, "2"}, {51, "3"}, {52, "4"}, {53, "5"}, {54, "6"}, {55, "7"}, {56, "8"},
        {57, "9"}, {58, ";"}, {59, ";"}, {60, ","}, {61, "="}, {62, "."}, {63, "/"}, {64, "2"},
        {91, "["}, {92, "\\"}, {93, "]"}, {94, "6"}, {95, "-"}, {96, "`"}, {97, "A"}, {98, "B"},
        {99, "C"}, {100, "D"}, {101, "E"}, {102, "F"}, {103, "G"}, {104, "H"}, {105, "I"},
        {106, "J"}, {107, "K"}, {108, "L"}, {109, "M"}, {110, "N"}, {111, "O"}, {112, "P"},
        {113, "Q"}, {114, "R"}, {115, "S"}, {116, "T"}, {117, "U"}, {118, "V"}, {119, "W"},
        {120, "X"}, {121, "Y"}, {122, "Z"}, {123, "["}, {124, "\\"}, {125, "]"}, {126, "`"},
        {269, "-"}, {270, "+"}, {316, "*"}, {1000, "ButtonX"}, {1001, "ButtonY"},
        {1002, "ButtonA"}, {1003, "ButtonB"}, {1004, "ButtonR1"}, {1005, "ButtonL1"},
        {1006, "ButtonR2"}, {1007, "ButtonL2"}, {1008, "ButtonR3"}, {1009, "ButtonL3"},
        {1010, "ButtonStart"}, {1011, "ButtonSelect"}, {1012, "DPadLeft"}, {1013, "DPadRight"},
        {1014, "DPadUp"}, {1015, "DPadDown"}, {1016, "Thumbstick1"}, {1017, "Thumbstick2"},
    };
    return data;
}
// The alternatives pushValue has to narrow to float32. Taken from the variant
// itself rather than written out, so reordering Value cannot silently break it.
constexpr std::size_t kValueUDim = Value(std::in_place_type<UDim>).index();
constexpr std::size_t kValueUDim2 = Value(std::in_place_type<UDim2>).index();
constexpr std::size_t kValueVector2 = Value(std::in_place_type<Vector2>).index();
constexpr std::size_t kValueCFrame = Value(std::in_place_type<CFrame>).index();

// The Roblox name of each Value alternative, in variant order. Used to report a
// property assignment the way a client does: it names the type the property
// WANTS, not the one it was given.
constexpr std::array<const char*, 16> kValueTypeNames = {
    "nil", "boolean", "number", "number", "string",
    "Vector2", "Vector3", "Color3", "UDim", "UDim2", "CFrame",
    "NumberRange", "Rect", "EnumItem", "Instance",
    // A record names ITSELF -- the entry is a placeholder the mismatch
    // message never uses, because a record property reports its own
    // typeName instead.
    "record",
};

// This array is indexed by Value::index() when a property assignment reports
// the type it wanted, so it must stay one entry per alternative. Nothing else
// enforces that: adding a seventeenth alternative to Value would read one past
// the end here, and the result would be a plausible-looking garbage type name
// in an error message rather than a crash.
static_assert(kValueTypeNames.size() == std::variant_size_v<Value>,
              "kValueTypeNames needs one entry per Value alternative");

// The first alternative that is a Roblox DATATYPE rather than a scalar. Below
// this line the guest may legitimately cross types -- a number into an integer
// property, a numeric string into a number -- and Roblox coerces. At or above
// it, a mismatch is refused.
constexpr std::size_t kFirstDatatype = Value(std::in_place_type<Vector2>).index();
constexpr std::size_t kValueColor3 = Value(std::in_place_type<Color3>).index();
} // namespace

void Environment::Impl::pushValue(lua_State* state, const Value& value)
{
    // A Color3 channel is a float32 on a client, so it is rounded to one on the
    // way out. Measured: a client's BrickColor.palette(15).Color.R reads
    // 0.22745099663734436, which is float32(58/255) and not the double
    // 0.22745098039215686 -- every channel it reports is exactly n/255 rounded
    // that way. Doing it here rather than at each constructor means equality,
    // tostring and the field reads all agree on the same number, whatever built
    // the colour.
    // UDim Scale and Color3 channels are float32 on a client, so they are rounded
    // on the way out. Done here rather than at each constructor so that equality,
    // tostring and the field reads all agree on one number whatever built the
    // value.
    //
    // Evidence for the UDim half is Path2D on a straight path: six control points
    // at scale k/5 resolve to pixels whose consecutive differences give a client's
    // four distinct tangents only if the Scale was rounded BEFORE being scaled.
    // For Color3, a client's palette reports float32 channels throughout.
    //
    // Rewritten in place rather than by re-entering pushValue: this runs on every
    // value handed to Lua, and the recursive form cost about 17% of throughput.
    Value narrowed;
    const Value* effective = &value;
    switch (value.index())
    {
    case kValueUDim:
        if (const auto* dimension = std::get_if<UDim>(&value);
            dimension && asFloat32(dimension->scale) != dimension->scale)
        {
            narrowed = UDim{asFloat32(dimension->scale), dimension->offset};
            effective = &narrowed;
        }
        break;
    case kValueUDim2:
        if (const auto* pair = std::get_if<UDim2>(&value);
            pair && (asFloat32(pair->x.scale) != pair->x.scale
                     || asFloat32(pair->y.scale) != pair->y.scale))
        {
            narrowed = UDim2{{asFloat32(pair->x.scale), pair->x.offset},
                             {asFloat32(pair->y.scale), pair->y.offset}};
            effective = &narrowed;
        }
        break;
    case kValueCFrame:
        // A CFrame's POSITION is three float32s on a client; the nine rotation
        // components already matched. This host kept the position at double
        // width, which was invisible for a long time because every CFrame test
        // used exactly-representable values (0.5, -1.5, 2.5) or read back
        // through .X, which rounds on access.
        //
        // It is the ROOT of both remaining CFrame differences, and narrowing
        // only the .X/.Y/.Z reads -- which is what was done first -- made it
        // worse rather than better: the same CFrame then answered a float32
        // through .X and a double through GetComponents(). Storage is the right
        // place. Measured, RBX_62: CFrame.new(1.1, ...) has position
        // 1.1000000238418579 on a client, not 1.1000000000000001.
        // AND THE NINE ROTATION COMPONENTS TOO. The comment above used to say
        // they "already matched", and they do for a CFrame built by a
        // constructor -- but not for one PRODUCED BY ARITHMETIC. A CFrame from
        // cf * cf2 came back with rotation components at double width, e.g.
        // 0.26405199980053373 against a client's 0.26405203342437744, while its
        // position was already correct. Measured, RBX_62.
        if (const auto* frame = std::get_if<CFrame>(&value))
        {
            CFrame rounded = *frame;
            rounded.position = Vector3{asFloat32(frame->position.x),
                                       asFloat32(frame->position.y),
                                       asFloat32(frame->position.z)};
            for (std::size_t index = 0; index < rounded.rotation.size(); ++index)
                rounded.rotation[index] = asFloat32(frame->rotation[index]);
            if (rounded.position.x != frame->position.x
                || rounded.position.y != frame->position.y
                || rounded.position.z != frame->position.z
                || rounded.rotation != frame->rotation)
            {
                narrowed = rounded;
                effective = &narrowed;
            }
        }
        break;
    case kValueVector2:
        // A Vector2 is TWO float32s on a client, exactly like Vector3 and UDim
        // Scale. Vector3 gets this for free because it is pushed as the native
        // Luau vector, which is float32 by construction; Vector2 stays BOXED
        // (that is also what a client does) and so kept full doubles until it
        // was narrowed here. Measured against Studio, 4/4: 0.1 reads back
        // 0.10000000149011612, not 0.10000000000000001.
        //
        // This reaches the Path2D tangent families as a side effect --
        // GetTangentOnCurve and GetTangentOnCurveArcLength both return a
        // Vector2 -- which is where the long-open group-2 divergence lives.
        if (const auto* pair = std::get_if<Vector2>(&value);
            pair && (asFloat32(pair->x) != pair->x || asFloat32(pair->y) != pair->y))
        {
            narrowed = Vector2{asFloat32(pair->x), asFloat32(pair->y)};
            effective = &narrowed;
        }
        break;
    case kValueColor3:
        if (const auto* colour = std::get_if<Color3>(&value);
            colour && (asFloat32(colour->r) != colour->r
                       || asFloat32(colour->g) != colour->g
                       || asFloat32(colour->b) != colour->b))
        {
            narrowed = Color3{asFloat32(colour->r), asFloat32(colour->g),
                              asFloat32(colour->b)};
            effective = &narrowed;
        }
        break;
    default:
        break;
    }

    std::visit([&](const auto& item) {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<T, std::monostate>)
            lua_pushnil(state);
        else if constexpr (std::is_same_v<T, bool>)
            lua_pushboolean(state, item ? 1 : 0);
        else if constexpr (std::is_same_v<T, std::int64_t>)
            // Not lua_pushinteger64: that produces Luau's distinct `integer`
            // type, which Roblox never exposes. `type()` answered "integer"
            // instead of "number", and arithmetic against a number failed
            // outright -- `part.ZIndex + 1` raised. Every Roblox number is a
            // double, so this matches by being one.
            lua_pushnumber(state, static_cast<double>(item));
        else if constexpr (std::is_same_v<T, double>)
            lua_pushnumber(state, item);
        else if constexpr (std::is_same_v<T, std::string>)
            lua_pushlstring(state, item.data(), item.size());
        else if constexpr (std::is_same_v<T, InstanceRef>)
            pushInstance(state, item.value.lock());
        else if constexpr (std::is_same_v<T, Vector3>)
        {
            // On Roblox a Vector3 IS the native vector type: type() answers
            // "vector", two equal Vector3s are rawequal and share one table
            // slot, and Vector3.new(1,2,3) == vector.create(1,2,3). Boxing it in
            // a userdata made all of those false. typeof still answers "Vector3"
            // through the vector type's own metatable. Vector2 stays boxed --
            // that is what a client does too.
            lua_pushvector(state, static_cast<float>(item.x), static_cast<float>(item.y),
                           static_cast<float>(item.z));
        }
        else if constexpr (std::is_same_v<T, std::shared_ptr<const RecordValue>>)
        {
            // Rebuilt rather than aliased: the guest may hold the record it
            // assigned, and Roblox hands back a distinct object.
            if (!item)
            {
                lua_pushnil(state);
                return;
            }
            auto toFields = [](const std::vector<std::pair<std::string, Value>>& in) {
                std::vector<RecordField> out;
                out.reserve(in.size());
                for (const auto& entry : in)
                    out.push_back(RecordField{entry.first, entry.second});
                return out;
            };
            if (!item->childTypeName.empty())
            {
                std::vector<std::vector<RecordField>> children;
                children.reserve(item->children.size());
                for (const auto& row : item->children)
                    children.push_back(toFields(row));
                pushSequenceRecord(state, item->typeName, item->childTypeName,
                    std::move(children));
            }
            else
            {
                pushRecord(state, item->typeName, toFields(item->fields),
                    item->positional);
            }
        }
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
            if constexpr (std::is_same_v<T, EnumValue>)
            {
                // An EnumItem is a SINGLETON in Roblox: Enum.Axis.Z,
                // Enum.Axis:GetEnumItems()[3], :FromValue(2) and :FromName("Z")
                // all yield ONE object. Minting a fresh box per access left ==
                // TRUE -- the metatable compares the underlying value -- while
                // rawequal was false, so an EnumItem used as a TABLE KEY missed:
                // table indexing on userdata uses RAW IDENTITY, not __eq.
                //
                // That is invisible to every value-level check. tostring, typeof
                // and == all agree; only rawequal or a table round trip sees it.
                // Obfuscated code dispatches through exactly such tables, so the
                // lookup silently returned nil here and hit on Roblox. Same
                // defect, and the same fix, as the instance cache above.
                //
                // Held STRONGLY, unlike the instance cache: the enum universe is
                // fixed and small, and a collected item would be re-minted at a
                // new address -- which is the identity break being fixed.
                lua_getfield(state, LUA_REGISTRYINDEX, kEnumItemCacheKey);
                if (!lua_istable(state, -1))
                {
                    lua_pop(state, 1);
                    lua_newtable(state);
                    lua_pushvalue(state, -1);
                    lua_setfield(state, LUA_REGISTRYINDEX, kEnumItemCacheKey);
                }
                const int cache = lua_gettop(state);
                const std::string cacheKey = item.enumName + "." + item.itemName;
                lua_pushlstring(state, cacheKey.data(), cacheKey.size());
                lua_rawget(state, cache);
                if (!lua_isnil(state, -1))
                {
                    lua_remove(state, cache); // leave only the cached item
                    return;
                }
                lua_pop(state, 1);
                pushBox<ValueBox>(state, valueMetatableName("EnumItem"),
                                  ValueBox{this, Value{item}, std::string("EnumItem")});
                lua_pushlstring(state, cacheKey.data(), cacheKey.size());
                lua_pushvalue(state, -2);
                lua_rawset(state, cache);
                lua_remove(state, cache);
                return;
            }
            const char* metatable = valueMetatableName(typeName);
            pushBox<ValueBox>(state, metatable, ValueBox{this, Value{item}, std::move(typeName)});
        }
    }, *effective);
}

bool Environment::Impl::readValue(lua_State* state, int index, Value& value, std::string& error)
{
    switch (lua_type(state, index))
    {
    case LUA_TVECTOR:
    {
        // A Vector3 arrives as the native vector type now, so every consumer
        // that reads a value -- property assignment included -- has to accept
        // it in that form.
        if (const float* v = lua_tovector(state, index))
        {
            value = Vector3{v[0], v[1], v[2]};
            return true;
        }
        error = "unsupported value";
        return false;
    }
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
        // A record datatype (PhysicalProperties, NumberSequence, Font, ...)
        // copied into the model so it can be STORED on a property. Before
        // this, every record-typed property was absent from the member list
        // and so raised on both read and write.
        if (RecordBox* record = testRecordBox(state, index))
        {
            auto copied = std::make_shared<RecordValue>();
            copied->typeName = record->typeName;
            copied->positional = record->positional;
            copied->childTypeName = record->childTypeName;
            for (const RecordField& field : record->fields)
                copied->fields.emplace_back(field.name, field.value);
            for (const std::vector<RecordField>& child : record->children)
            {
                std::vector<std::pair<std::string, Value>> row;
                for (const RecordField& field : child)
                    row.emplace_back(field.name, field.value);
                copied->children.push_back(std::move(row));
            }
            value = std::shared_ptr<const RecordValue>(std::move(copied));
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

// *** GENERATED from tools/API-Dump.cached.json -- WHICH CLASS OWNS EACH
// EVENT. *** 216 event names, 291 (event, declaring class) pairs.
//
// isKnownSignal took an `instance` and ignored it: its set was FLAT, so every
// name in it answered an RBXScriptSignal on EVERY instance. part.Died,
// part.Heartbeat, part.Chatted, part.MouseButton1Click and 1,651 other
// (class, event) combinations all answered a signal a client refuses -- an
// audit of 4,747 event reads across eighteen classes found 1,655 of them.
//
// That was worse than the method version of the same defect, because a script
// can CONNECT to one of these and simply never fire, which looks like a logic
// bug rather than a missing member.
//
// Only the DECLARING class is listed; isA() covers subclasses. The names below
// that the dump does not know stay universal, which is the old behaviour --
// they are the deprecated lowercase aliases and this host's own additions.
constexpr std::pair<std::string_view, std::string_view> kSignalOwners[] = {
    {"Activated", "GuiButton"},
    {"Activated", "Tool"},
    {"AllowedGearTypeChanged", "DataModel"},
    {"AncestryChanged", "Instance"},
    {"AnimationPlayed", "AnimationController"},
    {"AnimationPlayed", "Animator"},
    {"AnimationPlayed", "Humanoid"},
    {"ApplyDescriptionFinished", "Humanoid"},
    {"AssetFetchFailed", "ContentProvider"},
    {"AttributeChanged", "Instance"},
    {"AudioInputRequested", "RealtimeMedia"},
    {"AvatarAssetModerationCompleted", "AvatarCreationService"},
    {"AvatarModerationCompleted", "AvatarCreationService"},
    {"AvatarOutfitModerationCompleted", "AvatarCreationService"},
    {"AxisChanged", "SkateboardController"},
    {"BubbleDisplayed", "TextChatService"},
    {"Button1Down", "Mouse"},
    {"Button1Up", "Mouse"},
    {"Button2Down", "Mouse"},
    {"Button2Up", "Mouse"},
    {"ButtonChanged", "Controller"},
    {"CallInviteStateChanged", "SocialService"},
    {"CaptureBegan", "CaptureService"},
    {"CaptureEnded", "CaptureService"},
    {"CaptureSaved", "CaptureService"},
    {"Changed", "Instance"},
    {"CharacterAdded", "Player"},
    {"CharacterAppearanceLoaded", "Player"},
    {"CharacterRemoving", "Player"},
    {"Chatted", "Chat"},
    {"Chatted", "Player"},
    {"ChildAdded", "Instance"},
    {"ChildRemoved", "Instance"},
    {"Climbing", "Humanoid"},
    {"Close", "ServiceProvider"},
    {"Completed", "TweenBase"},
    {"ConnectionAccepted", "NetworkClient"},
    {"ConnectionFailed", "NetworkClient"},
    {"ControlPointChanged", "Path2D"},
    {"CustomStatusAdded", "Humanoid"},
    {"CustomStatusRemoved", "Humanoid"},
    {"DataChanged", "MicroProfilerService"},
    {"Deactivated", "Tool"},
    {"DebuggerAdded", "DebuggerManager"},
    {"DebuggerRemoved", "DebuggerManager"},
    {"DescendantAdded", "Instance"},
    {"DescendantRemoving", "Instance"},
    {"Deselected", "HopperBin"},
    {"Destroying", "Instance"},
    {"DeviceAccelerationChanged", "UserInputService"},
    {"DeviceGravityChanged", "UserInputService"},
    {"DeviceRotationChanged", "UserInputService"},
    {"DialogChoiceSelected", "Dialog"},
    {"DidEnd", "VideoPlayer"},
    {"DidLoop", "AnimationTrack"},
    {"DidLoop", "Sound"},
    {"DidLoop", "VideoFrame"},
    {"DidLoop", "VideoPlayer"},
    {"Died", "Humanoid"},
    {"DragBegin", "GuiObject"},
    {"DragContinue", "DragDetector"},
    {"DragContinue", "UIDragDetector"},
    {"DragEnd", "DragDetector"},
    {"DragEnd", "UIDragDetector"},
    {"DragStart", "DragDetector"},
    {"DragStart", "UIDragDetector"},
    {"DragStopped", "GuiObject"},
    {"EmotesChanged", "HumanoidDescription"},
    {"Ended", "AnimationTrack"},
    {"Ended", "AudioPlayer"},
    {"Ended", "AudioTextToSpeech"},
    {"Ended", "HapticEffect"},
    {"Ended", "Sound"},
    {"Ended", "VideoFrame"},
    {"Equipped", "SkateboardPlatform"},
    {"Equipped", "Tool"},
    {"EquippedEmotesChanged", "HumanoidDescription"},
    {"Error", "ScriptContext"},
    {"Error", "WebStreamClient"},
    {"Event", "BindableEvent"},
    {"EventConnected", "CustomEventReceiver"},
    {"EventDisconnected", "CustomEventReceiver"},
    {"FallingDown", "Humanoid"},
    {"FlagCaptured", "FlagStand"},
    {"FocusLost", "TextBox"},
    {"Focused", "TextBox"},
    {"FreeFalling", "Humanoid"},
    {"FullscreenChanged", "UserGameSettings"},
    {"GameInvitePromptClosed", "SocialService"},
    {"GamepadConnected", "UserInputService"},
    {"GamepadDisconnected", "UserInputService"},
    {"GettingUp", "Humanoid"},
    {"GraphicsQualityChangeRequest", "DataModel"},
    {"HealthChanged", "Humanoid"},
    {"Heartbeat", "RunService"},
    {"Hit", "Explosion"},
    {"Idle", "Mouse"},
    {"Idled", "Player"},
    {"IndicatorHidden", "ProximityPrompt"},
    {"IndicatorHidden", "ProximityPromptService"},
    {"IndicatorShown", "ProximityPrompt"},
    {"IndicatorShown", "ProximityPromptService"},
    {"InputBegan", "GuiObject"},
    {"InputBegan", "UserInputService"},
    {"InputChanged", "GuiObject"},
    {"InputChanged", "UserInputService"},
    {"InputEnded", "GuiObject"},
    {"InputEnded", "UserInputService"},
    {"InputPinsChanged", "AnimationNodeDefinition"},
    {"InterpolationFinished", "Camera"},
    {"ItemAdded", "CollectionService"},
    {"ItemChanged", "DataModel"},
    {"ItemRemoved", "CollectionService"},
    {"JumpRequest", "UserInputService"},
    {"Jumping", "Humanoid"},
    {"KeyDown", "Mouse"},
    {"KeyUp", "Mouse"},
    {"KeyframeReached", "AnimationTrack"},
    {"LastInputTypeChanged", "UserInputService"},
    {"LightingChanged", "Lighting"},
    {"Loaded", "DataModel"},
    {"Loaded", "PlayerDataRecord"},
    {"Loaded", "Sound"},
    {"Loaded", "VideoFrame"},
    {"LocalPlayerArrivedFromTeleport", "TeleportService"},
    {"LocalSimulationTouched", "BasePart"},
    {"LocalToolEquipped", "ContextActionService"},
    {"LocalToolUnequipped", "ContextActionService"},
    {"Looped", "AudioPlayer"},
    {"Looped", "AudioTextToSpeech"},
    {"MenuClosed", "GuiService"},
    {"MenuOpened", "GuiService"},
    {"MessageOut", "LogService"},
    {"MessageOut", "Logger"},
    {"MessageReceived", "TextChannel"},
    {"MessageReceived", "TextChatService"},
    {"MessageReceived", "WebSocketClient"},
    {"MessageReceived", "WebStreamClient"},
    {"Misprediction", "RunService"},
    {"MouseButton1Click", "GuiButton"},
    {"MouseButton1Down", "ArcHandles"},
    {"MouseButton1Down", "GuiButton"},
    {"MouseButton1Down", "HandleAdornment"},
    {"MouseButton1Down", "Handles"},
    {"MouseButton1Up", "ArcHandles"},
    {"MouseButton1Up", "GuiButton"},
    {"MouseButton1Up", "HandleAdornment"},
    {"MouseButton1Up", "Handles"},
    {"MouseButton2Click", "GuiButton"},
    {"MouseButton2Down", "GuiButton"},
    {"MouseButton2Up", "GuiButton"},
    {"MouseClick", "ClickDetector"},
    {"MouseDrag", "ArcHandles"},
    {"MouseDrag", "Handles"},
    {"MouseEnter", "ArcHandles"},
    {"MouseEnter", "GuiObject"},
    {"MouseEnter", "HandleAdornment"},
    {"MouseEnter", "Handles"},
    {"MouseHoverEnter", "ClickDetector"},
    {"MouseHoverLeave", "ClickDetector"},
    {"MouseLeave", "ArcHandles"},
    {"MouseLeave", "GuiObject"},
    {"MouseLeave", "HandleAdornment"},
    {"MouseLeave", "Handles"},
    {"MouseMoved", "GuiObject"},
    {"MouseWheelBackward", "GuiObject"},
    {"MouseWheelForward", "GuiObject"},
    {"Move", "Mouse"},
    {"MoveStateChanged", "SkateboardPlatform"},
    {"MoveToFinished", "Humanoid"},
    {"NavigationRequested", "VRService"},
    {"OnClientEvent", "RemoteEvent"},
    {"OnClientEvent", "UnreliableRemoteEvent"},
    {"OnMessage", "RealtimeMedia"},
    {"OnSensorOutputChanged", "SensorBase"},
    {"OnServerEvent", "RemoteEvent"},
    {"OnServerEvent", "UnreliableRemoteEvent"},
    {"OnStateChanged", "PlayerControlState"},
    {"OnTeleport", "Player"},
    {"OptInPromptClosed", "ExperienceNotificationService"},
    {"OutfitChanged", "BasePart"},
    {"PageEnter", "UIPageLayout"},
    {"PageLeave", "UIPageLayout"},
    {"Paused", "Sound"},
    {"Paused", "VideoFrame"},
    {"PersistentLoaded", "Workspace"},
    {"PhoneBookPromptClosed", "SocialService"},
    {"PlatformStanding", "Humanoid"},
    {"PlayFailed", "VideoPlayer"},
    {"Played", "Sound"},
    {"Played", "VideoFrame"},
    {"PlayerAdded", "Players"},
    {"PlayerAdded", "Team"},
    {"PlayerMembershipChanged", "Players"},
    {"PlayerRemoved", "Team"},
    {"PlayerRemoving", "Players"},
    {"PointerAction", "UserInputService"},
    {"PointsAwarded", "PointsService"},
    {"PostSimulation", "RunService"},
    {"PreAnimation", "RunService"},
    {"PreRender", "RunService"},
    {"PreSimulation", "RunService"},
    {"Pressed", "InputAction"},
    {"PromptAllowInventoryReadAccessCompleted", "AvatarEditorService"},
    {"PromptBulkPurchaseFinished", "MarketplaceService"},
    {"PromptBundlePurchaseFinished", "MarketplaceService"},
    {"PromptButtonHoldBegan", "ProximityPrompt"},
    {"PromptButtonHoldBegan", "ProximityPromptService"},
    {"PromptButtonHoldEnded", "ProximityPrompt"},
    {"PromptButtonHoldEnded", "ProximityPromptService"},
    {"PromptCommerceProductPurchaseFinished", "CommerceService"},
    {"PromptCreateOutfitCompleted", "AvatarEditorService"},
    {"PromptDeleteOutfitCompleted", "AvatarEditorService"},
    {"PromptGamePassPurchaseFinished", "MarketplaceService"},
    {"PromptHidden", "ProximityPrompt"},
    {"PromptHidden", "ProximityPromptService"},
    {"PromptPremiumPurchaseFinished", "MarketplaceService"},
    {"PromptProductPurchaseFinished", "MarketplaceService"},
    {"PromptPurchaseFinished", "MarketplaceService"},
    {"PromptRenameOutfitCompleted", "AvatarEditorService"},
    {"PromptRobloxSubscriptionPurchaseFinished", "MarketplaceService"},
    {"PromptSaveAvatarCompleted", "AvatarEditorService"},
    {"PromptSetFavoriteCompleted", "AvatarEditorService"},
    {"PromptShown", "ProximityPrompt"},
    {"PromptShown", "ProximityPromptService"},
    {"PromptSubscriptionPurchaseFinished", "MarketplaceService"},
    {"PromptTriggerEnded", "ProximityPromptService"},
    {"PromptTriggered", "ProximityPromptService"},
    {"PromptUpdateOutfitCompleted", "AvatarEditorService"},
    {"Ragdoll", "Humanoid"},
    {"ReachedTarget", "BodyPosition"},
    {"ReachedTarget", "RocketPropulsion"},
    {"ReceiverConnected", "CustomEvent"},
    {"ReceiverDisconnected", "CustomEvent"},
    {"Released", "InputAction"},
    {"RenderStepped", "RunService"},
    {"Resumed", "Sound"},
    {"ReturnPressedFromOnScreenKeyboard", "TextBox"},
    {"RightMouseClick", "ClickDetector"},
    {"Roblox17sConnectionChanged", "NotificationService"},
    {"Roblox17sEventReceived", "NotificationService"},
    {"Rollback", "RunService"},
    {"Running", "Humanoid"},
    {"RuntimeContentFail", "RuntimeContentService"},
    {"RuntimeContentQuery", "RuntimeContentService"},
    {"RuntimeContentShare", "RuntimeContentService"},
    {"Seated", "Humanoid"},
    {"SecondaryActivated", "GuiButton"},
    {"Selected", "HopperBin"},
    {"SelectionChanged", "GuiBase2d"},
    {"SelectionChanged", "Selection"},
    {"SelectionGained", "GuiObject"},
    {"SelectionLost", "GuiObject"},
    {"SendingMessage", "TextChatService"},
    {"ServerCollectConditionalResult", "TestService"},
    {"ServerCollectResult", "TestService"},
    {"ServerLifecycleChanged", "DataModel"},
    {"ServerLowMemoryWarning", "DataModel"},
    {"ServerRestartScheduled", "DataModel"},
    {"ServiceAdded", "ServiceProvider"},
    {"ServiceRemoving", "ServiceProvider"},
    {"ShareSheetClosed", "SocialService"},
    {"SourceValueChanged", "CustomEventReceiver"},
    {"StateChanged", "Humanoid"},
    {"StateChanged", "InputAction"},
    {"StateChanged", "VoiceChatInternal"},
    {"StateEnabledChanged", "Humanoid"},
    {"StatusAdded", "Humanoid"},
    {"StatusRemoved", "BaseImportData"},
    {"StatusRemoved", "Humanoid"},
    {"Stepped", "RunService"},
    {"Stopped", "AnimationTrack"},
    {"Stopped", "Sound"},
    {"Stopped", "UIPageLayout"},
    {"StoppedTouching", "BasePart"},
    {"Strafing", "Humanoid"},
    {"StudioModeChanged", "UserGameSettings"},
    {"StyleRulesChanged", "StyleBase"},
    {"StyledPropertiesChanged", "Instance"},
    {"Swimming", "Humanoid"},
    {"SyncStatusChanged", "LiveSyncService"},
    {"TagAdded", "CollectionService"},
    {"TagRemoved", "CollectionService"},
    {"TeleportInitFailed", "TeleportService"},
    {"TestFramesCountdownAboutToStart", "RenderingTest"},
    {"TextBoxFocusReleased", "UserInputService"},
    {"TextBoxFocused", "UserInputService"},
    {"TouchDrag", "UserInputService"},
    {"TouchEnded", "BasePart"},
    {"TouchEnded", "UserInputService"},
    {"TouchLongPress", "GuiObject"},
    {"TouchLongPress", "UserInputService"},
    {"TouchMoved", "UserInputService"},
    {"TouchPan", "GuiObject"},
    {"TouchPan", "UserInputService"},
    {"TouchPinch", "GuiObject"},
    {"TouchPinch", "UserInputService"},
    {"TouchRotate", "GuiObject"},
    {"TouchRotate", "UserInputService"},
    {"TouchStarted", "UserInputService"},
    {"TouchSwipe", "GuiObject"},
    {"TouchSwipe", "UserInputService"},
    {"TouchTap", "GuiObject"},
    {"TouchTap", "UserInputService"},
    {"TouchTapInWorld", "UserInputService"},
    {"Touched", "BasePart"},
    {"Touched", "Humanoid"},
    {"TouchpadModeChanged", "VRService"},
    {"TrackerError", "RTAnimationTracker"},
    {"TrackerPrompt", "RTAnimationTracker"},
    {"TriggerEnded", "ProximityPrompt"},
    {"Triggered", "ProximityPrompt"},
    {"Triggered", "TextChatCommand"},
    {"Unequipped", "SkateboardPlatform"},
    {"Unequipped", "Tool"},
    {"UserCFrameChanged", "UserInputService"},
    {"UserCFrameChanged", "VRService"},
    {"UserCFrameEnabled", "VRService"},
    {"UserCaptureSaved", "CaptureService"},
    {"UserSubscriptionStatusChanged", "Players"},
    {"VideoAdClosed", "AdService"},
    {"WheelBackward", "Mouse"},
    {"WheelForward", "Mouse"},
    {"WindowFocusReleased", "UserInputService"},
    {"WindowFocused", "UserInputService"},
    {"WiringChanged", "AudioAnalyzer"},
    {"WiringChanged", "AudioChannelMixer"},
    {"WiringChanged", "AudioChannelSplitter"},
    {"WiringChanged", "AudioChorus"},
    {"WiringChanged", "AudioCompressor"},
    {"WiringChanged", "AudioDeviceInput"},
    {"WiringChanged", "AudioDeviceOutput"},
    {"WiringChanged", "AudioDistortion"},
    {"WiringChanged", "AudioEcho"},
    {"WiringChanged", "AudioEmitter"},
    {"WiringChanged", "AudioEqualizer"},
    {"WiringChanged", "AudioFader"},
    {"WiringChanged", "AudioFilter"},
    {"WiringChanged", "AudioFlanger"},
    {"WiringChanged", "AudioGate"},
    {"WiringChanged", "AudioLimiter"},
    {"WiringChanged", "AudioListener"},
    {"WiringChanged", "AudioPitchShifter"},
    {"WiringChanged", "AudioPlayer"},
    {"WiringChanged", "AudioRecorder"},
    {"WiringChanged", "AudioReverb"},
    {"WiringChanged", "AudioSpeechToText"},
    {"WiringChanged", "AudioTextToSpeech"},
    {"WiringChanged", "AudioTremolo"},
    {"WiringChanged", "AudioWindSynthesizer"},
    {"WiringChanged", "RealtimeMedia"},
    {"WiringChanged", "VideoDisplay"},
    {"WiringChanged", "VideoPlayer"},
    {"changed", "BoolValue"},
    {"changed", "BrickColorValue"},
    {"changed", "CFrameValue"},
    {"changed", "Color3Value"},
    {"changed", "DoubleConstrainedValue"},
    {"changed", "IntConstrainedValue"},
    {"changed", "IntValue"},
    {"changed", "NumberValue"},
    {"changed", "ObjectValue"},
    {"changed", "RayValue"},
    {"changed", "StringValue"},
    {"changed", "Vector3Value"},
    {"childAdded", "Instance"},
    {"equipped", "SkateboardPlatform"},
    {"mouseClick", "ClickDetector"},
    {"unequipped", "SkateboardPlatform"},
};

[[nodiscard]] inline bool signalIsClassScoped(std::string_view name) noexcept
{
    for (const auto& row : kSignalOwners)
        if (row.first == name)
            return true;
    return false;
}

bool Environment::Impl::isKnownSignal(const std::shared_ptr<Instance>& instance, std::string_view name) const
{
    static const std::unordered_set<std::string> signals = {
        "Changed", "AttributeChanged", "ChildAdded", "ChildRemoved", "DescendantAdded",
        // *** THE LAST 63 EVENTS A CLIENT HAS AND THIS HOST DID NOT. *** From the
        // forward canary, which reported 71 absent events after the earlier 46
        // were added. Mostly service completion signals -- the eight
        // MarketplaceService prompt-finished events, AvatarEditorService,
        // SocialService -- plus the deprecated lowercase `changed` on the Value
        // classes.
        //
        // None of them fires here, which is what a client does in a session where
        // nobody opens a purchase prompt. Being ABSENT was the defect: a script
        // connecting to one got a nil index rather than a signal that stays quiet.
        //
        // Safe to add only because kSignalOwners scopes each name to its
        // declaring class -- in a flat set, "changed" would appear on every
        // instance in the DataModel.
        "AssetFetchFailed", "AvatarAssetModerationCompleted",
        "AvatarModerationCompleted", "AvatarOutfitModerationCompleted",
        "BubbleDisplayed", "CallInviteStateChanged", "CaptureSaved",
        "ConnectionAccepted", "ConnectionFailed", "DataChanged", "DebuggerAdded",
        "DebuggerRemoved", "Error", "FullscreenChanged",
        "GameInvitePromptClosed", "InterpolationFinished", "ItemAdded",
        "ItemRemoved", "LocalPlayerArrivedFromTeleport", "LocalToolEquipped",
        "LocalToolUnequipped", "NavigationRequested", "OptInPromptClosed",
        "PageEnter", "PageLeave", "PhoneBookPromptClosed", "PlayerRemoved",
        "PromptAllowInventoryReadAccessCompleted", "PromptBulkPurchaseFinished",
        "PromptBundlePurchaseFinished", "PromptCommerceProductPurchaseFinished",
        "PromptCreateOutfitCompleted", "PromptDeleteOutfitCompleted",
        "PromptGamePassPurchaseFinished", "PromptPremiumPurchaseFinished",
        "PromptProductPurchaseFinished", "PromptPurchaseFinished",
        "PromptRenameOutfitCompleted",
        "PromptRobloxSubscriptionPurchaseFinished", "PromptSetFavoriteCompleted",
        "PromptSubscriptionPurchaseFinished", "PromptTriggerEnded",
        "PromptTriggered", "PromptUpdateOutfitCompleted",
        "Roblox17sConnectionChanged", "Roblox17sEventReceived",
        "RuntimeContentFail", "RuntimeContentQuery", "RuntimeContentShare",
        "SendingMessage", "ServerCollectConditionalResult",
        "ServerCollectResult", "ShareSheetClosed", "StudioModeChanged",
        "SyncStatusChanged", "TagAdded", "TagRemoved", "TeleportInitFailed",
        "TouchpadModeChanged", "UserCFrameEnabled", "UserCaptureSaved",
        "VideoAdClosed", "changed",
        // *** 46 EVENTS A CLIENT HAS THAT THIS HOST DID NOT KNOW. *** Found by
        // the FORWARD audit -- every scriptable event the API dump gives these
        // classes, minus the set below. A script connecting to Humanoid.Running
        // or Sound.Played got a nil index where a client answers a signal.
        //
        // None of them FIRES here: nothing walks, nothing plays audio, nothing
        // touches an input device. That matches what a client does in a world
        // where none of those things happen, and is the same standing as the
        // drag and gamepad signals already listed below -- present and quiet
        // beats absent, because absent breaks the connect itself.
        //
        // Safe to add only because kSignalOwners now scopes each name to its
        // declaring class: before that, adding Running here would have put
        // part.Running and folder.Running on every instance in the DataModel.
        "DidLoop", "KeyframeReached", "mouseClick", "AnimationPlayed",
        "ApplyDescriptionFinished", "Climbing", "CustomStatusAdded",
        "CustomStatusRemoved", "FallingDown", "FreeFalling", "GettingUp",
        "Jumping", "PlatformStanding", "Ragdoll", "Running",
        "StateEnabledChanged", "StatusAdded", "StatusRemoved", "Strafing",
        "Swimming", "LightingChanged", "LocalSimulationTouched", "OutfitChanged",
        "StoppedTouching", "CharacterAppearanceLoaded",
        "PlayerMembershipChanged", "UserSubscriptionStatusChanged",
        "IndicatorHidden", "IndicatorShown", "TriggerEnded", "Paused", "Played",
        "Resumed", "DeviceAccelerationChanged", "DeviceGravityChanged",
        "DeviceRotationChanged", "GamepadConnected", "GamepadDisconnected",
        "LastInputTypeChanged", "PointerAction", "TouchDrag", "TouchMoved",
        "TouchStarted", "TouchTapInWorld", "UserCFrameChanged",
        "PersistentLoaded",
        // *** childAdded is the DEPRECATED lowercase alias and a client still
        // has it *** -- the lowercase METHOD aliases (children, clone, destroy,
        // getChildren) were already here and the one event alias was not.
        // StyledPropertiesChanged belongs to the StyleSheet system, which this
        // host does not model; the signal exists and never fires, which is what
        // a client does when no style applies. Both Security=None in the API
        // dump, so a LocalScript reaches them.
        "childAdded", "StyledPropertiesChanged",
        // Ten more reachable events that were absent. This host has no pointer,
        // no drag and no gamepad selection, so none of them ever fires -- which is
        // what a client does for a GuiObject nothing interacts with. Being ABSENT
        // was the defect: a script connecting to one got a nil index.
        "DragBegin", "DragStopped", "MouseMoved", "MouseWheelBackward",
        "MouseWheelForward", "SelectionGained", "SelectionLost", "TouchSwipe",
        "Misprediction", "Rollback",
        "DescendantRemoving", "AncestryChanged", "Destroying", "MouseButton1Click",
        "MouseButton1Down", "MouseButton1Up", "MouseButton2Click", "Activated", "Deactivated",
        // The right-button pair and its Activated counterpart existed only for
        // button 1, so a GUI wiring a context menu got "not a valid member" on
        // connect. ReturnPressedFromOnScreenKeyboard is TextBox's.
        "MouseButton2Down", "MouseButton2Up", "SecondaryActivated",
        "ReturnPressedFromOnScreenKeyboard",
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
        "PromptSaveAvatarCompleted",
        // Path2D fires this whenever its control points are set, updated,
        // inserted or removed. Without it here the read throws, because an
        // unknown Instance member is an error rather than nil.
        "ControlPointChanged",  // <- keep this comma: the next entry is a separate string. Without it C++ CONCATENATES the two literals and both names silently vanish from the set.
    
        // *** EVENTS THE WIDENED AUDIT MADE VISIBLE. ***
        // The probe skipped Deprecated classes and gated properties, so these
        // never appeared in the forward gap: BodyPosition.ReachedTarget and
        // RocketPropulsion's signals sit on classes older samples use heavily.
        // An event that EXISTS and never fires is closer to a client than one
        // that raises on connect -- the host does not simulate, so a client
        // whose target is never reached behaves the same way.
        "AllowedGearTypeChanged", "AudioInputRequested", "AxisChanged", "ButtonChanged",
        "Close", "Deselected", "DialogChoiceSelected", "DidEnd", "DragContinue", "DragEnd",
        "DragStart", "EmotesChanged", "EquippedEmotesChanged", "EventConnected",
        "EventDisconnected", "FlagCaptured", "Hit", "InputPinsChanged", "Looped",
        "MouseDrag", "MoveStateChanged", "OnMessage", "OnSensorOutputChanged",
        "OnStateChanged", "PlayFailed", "PointsAwarded", "Pressed", "ReachedTarget",
        "ReceiverConnected", "ReceiverDisconnected", "Released", "Selected",
        "ServerLifecycleChanged", "ServerLowMemoryWarning", "ServerRestartScheduled",
        "ServiceAdded", "ServiceRemoving", "SourceValueChanged", "StyleRulesChanged",
        "TestFramesCountdownAboutToStart", "TrackerError", "TrackerPrompt",
        "WiringChanged", "equipped", "unequipped",
};
    if (signals.contains(std::string(name)))
    {
        // *** A CLASS-SCOPED EVENT EXISTS ONLY ON THE CLASS THAT DECLARES IT.
        // *** The set above is flat, so without this every name in it answered
        // a signal on EVERY instance -- part.Died, part.Heartbeat, part.Chatted
        // -- which is worse than the method version of the same defect, because
        // a script can CONNECT to one and simply never fire, and that reads as a
        // logic bug rather than a missing member. See kSignalOwners.
        //
        // A name the dump does not know stays universal, which is the old
        // behaviour: those are the deprecated aliases and this host's additions.
        if (signalIsClassScoped(name))
        {
            if (!instance)
                return false;
            for (const auto& row : kSignalOwners)
                if (row.first == name && instance->isA(std::string(row.second)))
                    return true;
            return false;
        }
        return true;
    }
    if (!instance)
        return false;
    if (instance->className() == "BindableEvent" && name == "Event") return true;
    if (instance->className() == "RemoteEvent" && (name == "OnClientEvent" || name == "OnServerEvent")) return true;
    return false;
}

// *** GENERATED from tools/API-Dump.cached.json -- WHICH CLASS OWNS EACH
// METHOD. *** 160 method names, 218 (method, declaring class) pairs.
//
// isKnownMethod's set is FLAT: a name in it reads as a function on EVERY
// instance. That made this host answer part.GetService, part.Kick,
// part.JSONEncode, part.FireServer and part.IsResimulating with functions. A
// real client raises "GetService is not a valid member of Part" for all of
// them -- measured 2026-08-30 (probe VELOIX3): fourteen tested, fourteen
// refusals, so this is captured behaviour and not an inference from the dump.
//
// Only the DECLARING class is listed. isA() covers every subclass, so BasePart
// alone answers for all nineteen part types and PVInstance for all thirty-three
// pivotable ones. Members that are security-gated or NotScriptable in the dump
// were excluded when this was generated: a script cannot see those, so they
// must not become visible here.
//
// A name absent from this table stays universal, which is the old behaviour.
// That deliberately covers the 41 members every Instance really has, plus the
// lowercase aliases and the executor's own additions (HttpGet, GetMemStats and
// friends), which are not in the dump and must not be guessed at.
constexpr std::pair<std::string_view, std::string_view> kMethodOwners[] = {
    // The legacy lowercase aliases are scoped exactly like their PascalCase
    // twins. Without this they sat in the flat method set and answered on
    // EVERY instance -- Accessory.fire, Accessory.moveTo -- which the reverse
    // audit reported as leaks the moment they were added.
    {"AddItem", "Debris"},
    {"AngularAccelerationToTorque", "BasePart"},
    {"ApplyLayout", "UIGridStyleLayout"},
    {"ArePartsTouchingOthers", "WorldRoot"},
    {"Base64Decode", "EncodingService"},
    {"Base64Encode", "EncodingService"},
    {"BindAction", "ContextActionService"},
    {"BindToRenderStep", "RunService"},
    {"BindToSimulation", "RunService"},
    {"Blockcast", "WorldRoot"},
    {"BreakJoints", "BasePart"},
    {"BreakJoints", "Model"},
    {"CanCollideWith", "BasePart"},
    {"CanSetNetworkOwnership", "BasePart"},
    {"Cancel", "AudioPlayer"},
    {"Cancel", "TweenBase"},
    {"CaptureFocus", "TextBox"},
    {"ChangeState", "Humanoid"},
    {"CollisionGroupSetCollidable", "PhysicsService"},
    {"CollisionGroupSetCollidable", "WorldRoot"},
    {"CollisionGroupsAreCollidable", "PhysicsService"},
    {"CollisionGroupsAreCollidable", "WorldRoot"},
    {"CompressBuffer", "EncodingService"},
    {"ComputeBufferHash", "EncodingService"},
    {"ComputeStringHash", "EncodingService"},
    {"Create", "TweenService"},
    {"CreateWebStreamClient", "HttpService"},
    {"DecompressBuffer", "EncodingService"},
    {"DistanceFromCharacter", "Player"},
    {"FindService", "ServiceProvider"},
    {"Fire", "BindableEvent"},
    {"Fire", "InputAction"},
    {"Fire", "InputBinding"},
    {"Fire", "RocketPropulsion"},
    {"FireAllClients", "RemoteEvent"},
    {"FireAllClients", "UnreliableRemoteEvent"},
    {"FireClient", "RemoteEvent"},
    {"FireClient", "UnreliableRemoteEvent"},
    {"FireServer", "RemoteEvent"},
    {"FireServer", "UnreliableRemoteEvent"},
    {"GenerateGUID", "HttpService"},
    {"GetAccessories", "Humanoid"},
    {"GetAccessories", "HumanoidDescription"},
    {"GetAsync", "GlobalDataStore"},
    {"GetAsync", "HttpService"},
    {"GetAsync", "MemoryStoreDistributedCounter"},
    {"GetAsync", "MemoryStoreHashMap"},
    {"GetAsync", "MemoryStoreSortedMap"},
    {"GetBoundingBox", "Model"},
    {"GetBoundingRect", "Path2D"},
    {"GetCharacterAppearanceInfoAsync", "Players"},
    {"GetClosestPointOnSurface", "BasePart"},
    {"GetConnectedParts", "BasePart"},
    {"GetControlPoint", "Path2D"},
    {"GetControlPoints", "Path2D"},
    {"GetCore", "StarterGui"},
    {"GetCoreGuiEnabled", "StarterGui"},
    {"GetDataStore", "DataStoreService"},
    {"GetDecompressedBufferSize", "EncodingService"},
    {"GetExtentsSize", "Model"},
    {"GetInstanceAddedSignal", "CollectionService"},
    {"GetInstanceRemovedSignal", "CollectionService"},
    {"GetJoints", "BasePart"},
    {"GetLastInputType", "UserInputService"},
    {"GetLayoutNodeTree", "LayerCollector"},
    {"GetLength", "Path2D"},
    {"GetLimb", "Humanoid"},
    {"GetMass", "BasePart"},
    {"GetMaxCollisionGroups", "PhysicsService"},
    {"GetMaxCollisionGroups", "WorldRoot"},
    {"GetMaxControlPoints", "Path2D"},
    {"GetMetadata", "DataStoreIncrementOptions"},
    {"GetMetadata", "DataStoreKeyInfo"},
    {"GetMetadata", "DataStoreSetOptions"},
    {"GetMouse", "Player"},
    {"GetMoveVelocity", "Humanoid"},
    {"GetNetworkOwner", "BasePart"},
    {"GetNetworkOwnershipAuto", "BasePart"},
    {"GetNetworkPing", "Player"},
    {"GetNoCollisionConstraints", "BasePart"},
    {"GetOrderedDataStore", "DataStoreService"},
    {"GetPartBoundsInBox", "WorldRoot"},
    {"GetPartBoundsInRadius", "WorldRoot"},
    {"GetPartsInPart", "WorldRoot"},
    {"GetPivot", "PVInstance"},
    {"GetPlayerByUserId", "Players"},
    {"GetPlayerFromCharacter", "Players"},
    {"GetPlayers", "Players"},
    {"GetPlayers", "Team"},
    {"GetPlayingAnimationTracks", "AnimationController"},
    {"GetPlayingAnimationTracks", "Animator"},
    {"GetPlayingAnimationTracks", "Humanoid"},
    {"GetPositionOnCurve", "Path2D"},
    {"GetPositionOnCurveArcLength", "Path2D"},
    {"GetPredictionStatus", "RunService"},
    {"GetPrimaryPartCFrame", "Model"},
    {"GetRankInGroup", "Player"},
    {"GetRegisteredCollisionGroups", "PhysicsService"},
    {"GetRegisteredCollisionGroups", "WorldRoot"},
    {"GetRenderCFrame", "BasePart"},
    {"GetRenderCFrame", "Camera"},
    {"GetRoleInGroup", "Player"},
    {"GetRootPart", "BasePart"},
    {"GetScrollVelocity", "ScrollingFrame"},
    {"GetSecret", "HttpService"},
    {"GetService", "ServiceProvider"},
    {"GetState", "Humanoid"},
    {"GetState", "InputAction"},
    {"GetState", "PlayerControlState"},
    {"GetStateEnabled", "Humanoid"},
    {"GetStatuses", "Humanoid"},
    {"GetTagged", "CollectionService"},
    {"GetTangentOnCurve", "Path2D"},
    {"GetTangentOnCurveArcLength", "Path2D"},
    {"GetTouchingParts", "BasePart"},
    {"GetVelocityAtPosition", "BasePart"},
    {"GetVersionAsync", "DataStore"},
    {"HasAppearanceLoaded", "Player"},
    {"IncrementAsync", "GlobalDataStore"},
    {"IncrementAsync", "MemoryStoreDistributedCounter"},
    {"InsertControlPoint", "Path2D"},
    {"Invoke", "BindableFunction"},
    {"InvokeClient", "RemoteFunction"},
    {"InvokeServer", "RemoteFunction"},
    {"IsClient", "RunService"},
    {"IsCollisionGroupRegistered", "PhysicsService"},
    {"IsCollisionGroupRegistered", "WorldRoot"},
    {"IsFocused", "TextBox"},
    {"IsFriendsWith", "Player"},
    {"IsGrounded", "BasePart"},
    {"IsInGroup", "Player"},
    {"GetKeysPressed", "UserInputService"},
    {"GetMouseButtonsPressed", "UserInputService"},
    {"GetMouseLocation", "UserInputService"},
    {"GetMouseDelta", "UserInputService"},
    {"GetConnectedGamepads", "UserInputService"},
    {"GetGamepadConnected", "UserInputService"},
    {"GetSupportedGamepadKeyCodes", "UserInputService"},
    {"GetFocusedTextBox", "UserInputService"},
    {"GetStringForKeyCode", "UserInputService"},
    {"IsGamepadButtonDown", "UserInputService"},
    {"GamepadSupports", "UserInputService"},
    {"GetDeviceAcceleration", "UserInputService"},
    {"GetDeviceGravity", "UserInputService"},
    {"GetDeviceRotation", "UserInputService"},
    {"GetPlatform", "UserInputService"},
    {"Message", "TestService"},
    {"Check", "TestService"},
    {"Error", "TestService"},
    {"Warn", "TestService"},
    {"Fail", "TestService"},
    {"GetSubscriptionProductInfoAsync", "MarketplaceService"},
    {"PromptSubscriptionPurchase", "MarketplaceService"},
    {"PlayerOwnsBundle", "MarketplaceService"},
    {"GetProductInfo", "MarketplaceService"},
    {"UserOwnsGamePassAsync", "MarketplaceService"},
    {"PlayerOwnsAsset", "MarketplaceService"},
    {"PromptPurchase", "MarketplaceService"},
    {"PromptGamePassPurchase", "MarketplaceService"},
    {"PromptProductPurchase", "MarketplaceService"},
    {"GetDeveloperProductsAsync", "MarketplaceService"},
    {"IsKeyDown", "UserInputService"},
    {"IsLoaded", "DataModel"},
    {"IsMouseButtonPressed", "UserInputService"},
    {"IsResimulating", "RunService"},
    {"IsRunMode", "RunService"},
    {"IsRunning", "RunService"},
    {"IsServer", "RunService"},
    {"IsStudio", "RunService"},
    {"IsVerified", "Player"},
    {"JSONDecode", "HttpService"},
    {"JSONEncode", "HttpService"},
    {"Kick", "Player"},
    {"ListKeysAsync", "DataStore"},
    {"LoadCharacter", "Player"},
    {"MakeJoints", "BasePart"},
    {"MakeJoints", "Model"},
    {"MoveTo", "Humanoid"},
    {"MoveTo", "Model"},
    {"Pause", "AudioTextToSpeech"},
    {"Pause", "Sound"},
    {"Pause", "TweenBase"},
    {"Pause", "VideoFrame"},
    {"Pause", "VideoPlayer"},
    {"PivotTo", "PVInstance"},
    {"Play", "AnimationTrack"},
    {"Play", "AudioPlayer"},
    {"Play", "AudioTextToSpeech"},
    {"Play", "HapticEffect"},
    {"Play", "Sound"},
    {"Play", "TweenBase"},
    {"Play", "VideoFrame"},
    {"Play", "VideoPlayer"},
    {"PostAsync", "HttpService"},
    {"PromptPremiumPurchase", "MarketplaceService"},
    {"Raycast", "WorldRoot"},
    {"RegisterCollisionGroup", "PhysicsService"},
    {"RegisterCollisionGroup", "WorldRoot"},
    {"ReleaseFocus", "TextBox"},
    {"RemoveAsync", "GlobalDataStore"},
    {"RemoveAsync", "MemoryStoreHashMap"},
    {"RemoveAsync", "MemoryStoreQueue"},
    {"RemoveAsync", "MemoryStoreSortedMap"},
    {"RemoveControlPoint", "Path2D"},
    {"RequestAsync", "HttpService"},
    {"Reset", "UserSettings"},
    {"ResetScrollVelocity", "ScrollingFrame"},
    {"Resume", "DebuggerManager"},
    {"Resume", "Sound"},
    {"SetAsync", "GlobalDataStore"},
    {"SetAsync", "MemoryStoreHashMap"},
    {"SetAsync", "MemoryStoreSortedMap"},
    {"SetControlPoints", "Path2D"},
    {"SetCore", "StarterGui"},
    {"SetCoreGuiEnabled", "StarterGui"},
    {"SetCustomSortFunction", "UIGridStyleLayout"},
    {"SetMetadata", "DataStoreIncrementOptions"},
    {"SetMetadata", "DataStoreSetOptions"},
    {"SetPredictionMode", "RunService"},
    {"SetPrimaryPartCFrame", "Model"},
    {"Shapecast", "WorldRoot"},
    {"Spherecast", "WorldRoot"},
    {"Stop", "AnimationTrack"},
    {"Stop", "AudioPlayer"},
    {"Stop", "AudioRecorder"},
    {"Stop", "ExecutedRemoteCommand"},
    {"Stop", "HapticEffect"},
    {"Stop", "Sound"},
    {"TakeDamage", "Humanoid"},
    {"TorqueToAngularAcceleration", "BasePart"},
    {"TweenPosition", "GuiObject"},
    {"TweenSize", "GuiObject"},
    {"TweenSizeAndPosition", "GuiObject"},
    {"UnbindAction", "ContextActionService"},
    {"UnbindFromRenderStep", "RunService"},
    {"UnregisterCollisionGroup", "PhysicsService"},
    {"UnregisterCollisionGroup", "WorldRoot"},
    {"UpdateAsync", "GlobalDataStore"},
    {"UpdateAsync", "MemoryStoreHashMap"},
    {"UpdateAsync", "MemoryStoreSortedMap"},
    {"UpdateControlPoint", "Path2D"},
    {"UrlEncode", "HttpService"},
    {"WorldToViewportPoint", "Camera"},
    {"addItem", "Debris"},
    {"breakJoints", "BasePart"},
    {"breakJoints", "Model"},
    {"fire", "RocketPropulsion"},
    {"getMass", "BasePart"},
    {"getPlayers", "Players"},
    {"getService", "ServiceProvider"},
    {"isFriendsWith", "Player"},
    {"makeJoints", "BasePart"},
    {"makeJoints", "Model"},
    {"moveTo", "Model"},
    {"pause", "Sound"},
    {"play", "Sound"},
    {"playerFromCharacter", "Players"},
    {"players", "Players"},
    {"service", "ServiceProvider"},
    {"stop", "Sound"},
    {"takeDamage", "Humanoid"},
};

// True when the name is scoped at all -- i.e. it appears in the table above.
[[nodiscard]] inline bool methodIsClassScoped(std::string_view name) noexcept
{
    for (const auto& row : kMethodOwners)
        if (row.first == name)
            return true;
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
        "UnbindFromRenderStep", "IsStudio", "IsClient", "IsServer", "IsRunning",
        // RunService ONLY. It was on the shared instance list, so every instance
        // answered it; a client raises "IsResimulating is not a valid member of
        // Part" and answers false on RunService. Measured 2026-08-30 (RESIM1).
        "IsResimulating",
        "IsEdit", "IsRunMode", "Run", "Reset", "SetCore",
        "GetCore", "SetCoreGuiEnabled", "GetCoreGuiEnabled", "BindAction", "UnbindAction",
        "GetLastInputType", "IsKeyDown", "IsMouseButtonPressed", "CaptureFocus", "ReleaseFocus",
        // UserInputService input queries, every one class-scoped in
        // kMethodOwners above so they read as functions only on that service.
        // A corpus sample stopped on "GetKeysPressed is not a valid member of
        // UserInputService", which no client answers.
        "GetKeysPressed", "GetMouseButtonsPressed", "GetMouseLocation",
        "GetMouseDelta", "GetConnectedGamepads", "GetGamepadConnected",
        "GetSupportedGamepadKeyCodes", "GetFocusedTextBox", "GetStringForKeyCode",
        "IsGamepadButtonDown", "GamepadSupports",
        "GetDeviceAcceleration", "GetDeviceGravity", "GetDeviceRotation",
        // TestService and MarketplaceService, and the one protected UIS query.
        // EVERY one is class-scoped in kMethodOwners above -- Message, Check,
        // Error, Warn and Fail are generic enough that a flat entry would make
        // every instance answer them, which is the defect that set already
        // documents.
        "GetPlatform", "Message", "Check", "Warn", "Fail",
        "GetProductInfo", "UserOwnsGamePassAsync", "PlayerOwnsAsset",
        "PromptPurchase", "PromptGamePassPurchase", "PromptProductPurchase",
        "GetDeveloperProductsAsync", "GetSubscriptionProductInfoAsync",
        "PromptSubscriptionPurchase", "PlayerOwnsBundle",
        "TweenPosition", "TweenSize", "TweenSizeAndPosition", "IsLoaded",
        // WorldRoot spatial queries. Their absence was itself detectable: a
        // probe calling workspace:GetPartBoundsInBox got "not a valid member of
        // Workspace", which no Roblox client answers.
        "GetPartBoundsInBox", "GetPartBoundsInRadius", "GetPartsInPart",
        // *** SCOPED TO ONE CLASS -- see kClassScopedMethods. *** This set is
        // FLAT: every name in it reads as a function on EVERY instance, so a
        // bare add here would also make part.PromptPremiumPurchase a function.
        // Measured 2026-08-30 (probe VELOIX3): a real client raises
        // "PromptPremiumPurchase is not a valid member of Part". These two are
        // gated by class at the read path instead.
        "PromptPremiumPurchase", "GetCharacterAppearanceInfoAsync",
        // DataStoreService and the store object. Scoped by the generated
        // table below, so GetDataStore does not become a Part member.
        // Humanoid was the largest single gap in the forward audit. These seven
        // answer a VALUE for a fresh Humanoid, so they are capturable; the rest
        // of its absent methods (LoadAnimation, ApplyDescription, EquipTool)
        // perform actions this host has no machinery for and stay absent.
        // BasePart physics: the value-answering subset, at BasePart level so it
        // covers every part class at once.
        "GetRootPart", "CanSetNetworkOwnership", "GetNetworkOwner",
        "GetNetworkOwnershipAuto", "GetVelocityAtPosition", "CanCollideWith",
        "GetClosestPointOnSurface", "TorqueToAngularAcceleration",
        "AngularAccelerationToTorque",
        // Player: the value-answering subset. See the Player block for why the
        // other forty stay absent.
        "IsVerified", "HasAppearanceLoaded", "GetNetworkPing", "IsInGroup",
        "IsFriendsWith", "GetRankInGroup", "GetRoleInGroup", "DistanceFromCharacter",
        "GetState", "GetStateEnabled", "GetMoveVelocity", "GetAccessories",
        "GetStatuses", "GetPlayingAnimationTracks", "GetLimb",
        "GetDataStore", "GetOrderedDataStore", "SetAsync", "RemoveAsync",
        "IncrementAsync", "UpdateAsync", "GetVersionAsync", "ListKeysAsync",
        // Camera projection, reported as the blocker by an ESP sample once
        // its decryption was correct. Security None in the API dump.
        "WorldToViewportPoint",
        // MemStorageService and PhysicsService collision groups. Both were
        // reported as the NEXT blocker for a sample once its decryption was
        // correct, so they are real reads rather than hypothetical coverage.
        "SetItem", "GetItem", "HasItem", "RemoveItem",
        // Obscura v4.0/v4.2.2 probe this while enumerating services and treat a
        // raise as "not real Roblox" -- traced to
        // AnimationClipProvider.GetMemStats, immediately before the sample
        // errors with its own watermark.
        "GetMemStats",
        "RegisterCollisionGroup", "UnregisterCollisionGroup",
        "IsCollisionGroupRegistered", "GetRegisteredCollisionGroups",
        "CollisionGroupSetCollidable", "CollisionGroupsAreCollidable",
        "GetMaxCollisionGroups",
        "Raycast", "Blockcast", "Spherecast", "Shapecast", "ArePartsTouchingOthers",
        // DataStore*Options metadata.
        "SetMetadata", "GetMetadata",
        // Path2D. Luraph v15 calls SetControlPoints after building the points
        // with the Path2DControlPoint datatype, so the class needs real
        // behaviour rather than just the right ClassName.
        "SetControlPoints", "GetControlPoints", "GetControlPoint", "GetMaxControlPoints",
        "UpdateControlPoint", "InsertControlPoint", "RemoveControlPoint",
        "GetPositionOnCurve", "GetPositionOnCurveArcLength",
        "GetTangentOnCurve", "GetTangentOnCurveArcLength",
        "GetLength", "GetBoundingRect",
        // Instance members the API dump lists that were not reachable here.
        // The lowercase forms are Roblox's own deprecated aliases; scripts in
        // the wild still call them, and without them the call is a nil index.
        "FindFirstDescendant", "GetActor", "IsPropertyModified",
        // GUI methods a command-hub sample reaches. IsFocused answers false
        // because nothing here takes keyboard focus; ApplyLayout and
        // SetCustomSortFunction drive a layout pass that this host does not
        // render, so they are accepted and do nothing rather than raise.
        "IsFocused", "ApplyLayout", "SetCustomSortFunction",
        // ScrollingFrame scroll momentum. Nothing here scrolls, so the
        // velocity is honestly zero and the reset is a no-op.
        "GetScrollVelocity", "ResetScrollVelocity",
        // Reachable service methods that were absent, so an ordinary call was a
        // nil index. Their RETURNS are documented rather than measured.
        "CreateWebStreamClient", "BindToSimulation", "GetPredictionStatus", "GetLayoutNodeTree",
        // BasePart methods that were absent. GetMass and GetRenderCFrame answer
        // properties this host already computes, so they invent nothing. The
        // joint and touch queries answer empty because no joint system or
        // simulation runs here -- faithful for a part nothing has connected.
        "GetMass", "getMass", "GetRenderCFrame", "MakeJoints", "makeJoints",
        "BreakJoints", "breakJoints", "GetConnectedParts", "GetJoints",
        "GetTouchingParts", "GetNoCollisionConstraints", "IsGrounded",
        // *** IsResimulating IS NOT A MEMBER ON A CLIENT. *** The API dump lists
        // it, and this host answered false from that dump -- but a real client
        // raises "IsResimulating is not a valid member of Part". Measured
        // 2026-08-30 (probe UNMEASURED1), which is the REVERSE audit: a member
        // the host wrongly ANSWERS is as loud a tell as one it wrongly refuses,
        // and only the refusing direction is natural to test for.
        "SetPredictionMode",
        // The StyleSheet accessors. Reachable on a client (Security=None) and
        // absent here, so an ordinary call was a nil index.
        "GetStyled", "GetStyledPropertyChangedSignal",
        "ResetPropertyToDefault", "QueryDescendants",
        "children", "clone", "destroy", "findFirstChild", "getChildren",
        "isDescendantOf", "remove", "isA", "className",
        // Legacy lowercase aliases of methods this host already implements.
        // Old scripts use them constantly -- sound:play(), model:moveTo(),
        // humanoid:takeDamage() -- and each was reported absent by the surface
        // probe while its PascalCase twin worked. Routing, not new behaviour.
        "fire", "isFriendsWith", "moveTo", "pause", "play", "stop", "takeDamage",
        "addItem", "getPlayers", "players", "playerFromCharacter",
        // *** THE LEGACY LOWERCASE FORMS OF GetService. *** Both are declared
        // on ServiceProvider with Security=None, so a real client answers
        // `game:service("Players")` and `game:getService("Players")`. They were
        // invisible to the forward canary because it probes creatable classes
        // and services, and DataModel is neither -- so `game` itself, and every
        // member it inherits from ServiceProvider, was never checked.
        // Deprecated, and still the spelling a lot of older and obfuscated code
        // uses; a script reaching for either got a hard nil index here.
        "getService", "service",
        "GetAsync", "PostAsync", "RequestAsync", "HttpGet", "HttpGetAsync",
        "HttpPost", "HttpPostAsync", "Base64Encode", "Base64Decode",
        "ComputeStringHash", "ComputeBufferHash", "CompressBuffer",
        "DecompressBuffer", "GetDecompressedBufferSize", "GetSecret"
    };
    return methods.contains(std::string(name));
}

// Advance every playing tween. Roblox interpolates the goal across
// TweenInfo.Time using the easing curve, so a property sampled halfway through a
// one-second linear tween reads halfway -- this host used to assign the goal at
// Play, which any script can notice in a single read.
void Environment::Impl::advanceTweens(double deltaSeconds)
{
    for (auto& [ignoredId, tween] : tweens)
    {
        if (!tween.playing || tween.completed)
            continue;
        std::shared_ptr<Instance> target = tween.target.lock();
        if (!target)
        {
            tween.playing = false;
            continue;
        }
        tween.elapsed += std::max(0.0, deltaSeconds);
        if (tween.elapsed < tween.delay)
            continue;
        const double running = tween.elapsed - tween.delay;
        const double fraction = tween.duration > 0.0
            ? std::clamp(running / tween.duration, 0.0, 1.0)
            : 1.0;
        const double eased = easeFraction(fraction, tween.easingStyle, tween.easingDirection);
        for (const auto& [name, goal] : tween.goals)
        {
            const auto origin = tween.origins.find(name);
            target->setProperty(name, origin == tween.origins.end()
                ? goal
                : tweenValue(origin->second, goal, eased));
        }
        if (fraction >= 1.0)
        {
            tween.completed = true;
            tween.playing = false;
            if (const std::shared_ptr<Instance> self = tween.self.lock())
            {
                self->setProperty("PlaybackState", EnumValue{"PlaybackState", "Completed", 4});
                fireSignal(self, "Completed", [&](lua_State* callbackState) {
                    pushValue(callbackState, EnumValue{"PlaybackState", "Completed", 4});
                    return 1;
                });
            }
        }
    }
}

// Move each walking humanoid toward its goal at WalkSpeed, carrying the root
// part with it and reporting the velocity while it travels.
// Does one compound (a run of ANDed filters) hold for this instance?
bool Environment::Impl::selectorMatches(const std::shared_ptr<Instance>& candidate,
    const std::vector<SelectorFilter>& compound)
{
    if (!candidate)
        return false;
    for (const SelectorFilter& filter : compound)
    {
        switch (filter.kind)
        {
        case SelectorFilter::Kind::Class:
            // IsA, not ClassName: "BasePart" has to match a MeshPart. Case
            // sensitive -- "part" matches nothing on a client.
            if (!candidate->isA(filter.text))
                return false;
            break;
        case SelectorFilter::Kind::Name:
            if (candidate->name() != filter.text)
                return false;
            break;
        case SelectorFilter::Kind::Tag:
        {
            const auto tagged = tags.find(candidate->id());
            if (tagged == tags.end() || !tagged->second.contains(filter.text))
                return false;
            break;
        }
        case SelectorFilter::Kind::Property:
        {
            // ClassName and Name are derived rather than stored, and a client
            // lets both be queried. Note this is exact ClassName, unlike a bare
            // class selector, which is IsA.
            // A compound ANDs its filters, so these reject rather than accept
            // -- returning true here would skip the filters after it.
            if (filter.text == "ClassName")
            {
                if (candidate->className() != filter.value)
                    return false;
                break;
            }
            if (filter.text == "Name")
            {
                if (candidate->name() != filter.value)
                    return false;
                break;
            }
            const Value* value = candidate->property(filter.text);
            if (!value)
                return false;
            if (robloxValueToString(*value) != filter.value)
                return false;
            break;
        }
        case SelectorFilter::Kind::Not:
        {
            bool any = false;
            for (const auto& branch : filter.sub)
                if (!branch.empty() && selectorMatches(candidate, branch.back()))
                    any = true;
            if (any)
                return false;
            break;
        }
        case SelectorFilter::Kind::Has:
        {
            bool any = false;
            for (const std::shared_ptr<Instance>& inner : candidate->descendants())
                for (const auto& branch : filter.sub)
                    if (!branch.empty() && selectorMatches(inner, branch.back()))
                        any = true;
            if (!any)
                return false;
            break;
        }
        }
    }
    return true;
}

// Walk the combinator chain outwards from the candidate.
//
// Two rules a client enforces that this host did not: the queried instance is
// the scope and never counts as an ancestor -- "Model>Part" must not match a
// Part whose parent is the instance being queried -- and chained combinators
// actually chain, so "Model>Model>Part" narrows rather than answering the same
// as "Model>Part".
bool Environment::Impl::selectorChainMatches(const std::shared_ptr<Instance>& candidate,
    const SelectorBranch& branch, const std::shared_ptr<Instance>& queried)
{
    if (branch.inert || branch.steps.empty())
        return false;

    // step(i, node): does the chain up to step i hold, with node matching it?
    const auto step = [&](auto&& self, std::size_t index,
                          const std::shared_ptr<Instance>& node) -> bool {
        if (!node || node == queried)
            return false;
        if (!selectorMatches(node, branch.steps[index].compound))
            return false;
        const SelectorCombinator combinator = branch.steps[index].combinator;
        if (index == 0)
        {
            // The leading combinator relates the first compound to the scope.
            if (combinator == SelectorCombinator::Child)
                return node->parent() == queried;
            return true; // none, or ">>": any descendant, which node already is
        }
        if (combinator == SelectorCombinator::Child)
            return self(self, index - 1, node->parent());
        // ">>" or an omitted combinator between compounds: any ancestor below
        // the scope may satisfy the previous step.
        for (std::shared_ptr<Instance> at = node->parent(); at && at != queried;
             at = at->parent())
            if (self(self, index - 1, at))
                return true;
        return false;
    };
    return step(step, branch.steps.size() - 1, candidate);
}

void Environment::Impl::advanceWalks(double deltaSeconds)
{
    if (deltaSeconds <= 0.0)
        return;
    for (auto& [ignoredId, walk] : walks)
    {
        if (!walk.active)
            continue;
        const std::shared_ptr<Instance> humanoid = walk.humanoid.lock();
        const std::shared_ptr<Instance> character = humanoid ? humanoid->parent() : nullptr;
        if (!humanoid || !character)
        {
            walk.active = false;
            continue;
        }
        const std::shared_ptr<Instance> root = character->findFirstChild("HumanoidRootPart", false);
        if (!root)
        {
            walk.active = false;
            continue;
        }

        const Value* frameValue = root->property("CFrame");
        CFrame frame = frameValue ? valueToCFrame(*frameValue) : CFrame{};
        const Vector3 delta{walk.goal.x - frame.position.x, 0.0, walk.goal.z - frame.position.z};
        const double distance = std::sqrt(delta.x * delta.x + delta.z * delta.z);

        const Value* speedValue = humanoid->property("WalkSpeed");
        const double* speedNumber = speedValue ? std::get_if<double>(speedValue) : nullptr;
        const double target = speedNumber && *speedNumber > 0.0 ? *speedNumber : 16.0;

        // A character accelerates out of rest rather than starting at WalkSpeed,
        // so the velocity across the first frames is not constant. Anti-tamper
        // code watches exactly that: it samples AssemblyLinearVelocity every
        // Heartbeat and requires both a non-zero reading AND one that differs
        // from the first, which snapping straight to WalkSpeed never gives.
        //
        // Only the ramp's EXISTENCE is measured. Its rate is not, so this takes
        // the plainest thing that fits -- constant acceleration reaching
        // WalkSpeed in about a quarter second.
        constexpr double kWalkAcceleration = 64.0; // studs per second squared
        walk.speed = std::min(target, walk.speed + kWalkAcceleration * deltaSeconds);
        const double speed = walk.speed;

        walk.elapsed += deltaSeconds;
        // Roblox gives up after about eight seconds and reports failure.
        const bool timedOut = walk.elapsed > 8.0;

        if (distance <= speed * deltaSeconds || timedOut)
        {
            if (!timedOut)
            {
                frame.position = Vector3{walk.goal.x, frame.position.y, walk.goal.z};
                root->setProperty("CFrame", frame);
            }
            root->setProperty("AssemblyLinearVelocity", Vector3{});
            humanoid->setProperty("MoveDirection", Vector3{});
            walk.active = false;
            const bool reached = !timedOut;
            fireSignal(humanoid, "MoveToFinished", [&](lua_State* callbackState) {
                lua_pushboolean(callbackState, reached ? 1 : 0);
                return 1;
            });
            continue;
        }

        const Vector3 direction{delta.x / distance, 0.0, delta.z / distance};
        frame.position = Vector3{frame.position.x + direction.x * speed * deltaSeconds,
                                 frame.position.y,
                                 frame.position.z + direction.z * speed * deltaSeconds};
        root->setProperty("CFrame", frame);
        root->setProperty("AssemblyLinearVelocity",
                          Vector3{direction.x * speed, 0.0, direction.z * speed});
        humanoid->setProperty("MoveDirection", direction);
    }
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

// A Zstd frame begins with the magic number 0xFD2FB528, stored little-endian.
[[nodiscard]] bool looksLikeZstdFrame(std::string_view bytes)
{
    return bytes.size() >= 4
        && static_cast<unsigned char>(bytes[0]) == 0x28
        && static_cast<unsigned char>(bytes[1]) == 0xB5
        && static_cast<unsigned char>(bytes[2]) == 0x2F
        && static_cast<unsigned char>(bytes[3]) == 0xFD;
}

// Refuse to expand beyond this. The inputs here are UNTRUSTED -- decompressing
// a hostile sample's payload is the entire point -- and a small frame can
// legitimately declare an enormous output, so an unbounded loop would hand any
// sample an easy way to hang or OOM the host analysing it.
constexpr std::uint64_t kMaxDecompressedBytes = 512ull * 1024ull * 1024ull;

// Streamed rather than single-shot: a frame is allowed to omit its content size
// from the header, and ZSTD_decompress cannot size an output buffer for one.
// `tooLarge` distinguishes the two ways this fails. They mean opposite
// things to whoever is reading the error: hitting the cap is a FINDING
// about the sample (it declared an enormous expansion), while a decode
// error is a complaint about the data. Reporting both as "could not
// decompress" sends an operator hunting a corruption bug that is not there.
[[nodiscard]] std::optional<std::string> zstdDecompress(std::string_view input,
                                                       bool& tooLarge)
{
    tooLarge = false;
    ZSTD_DStream* stream = ZSTD_createDStream();
    if (!stream)
        return std::nullopt;
    ZSTD_initDStream(stream);

    std::string out;
    std::vector<char> chunk(ZSTD_DStreamOutSize());
    ZSTD_inBuffer in{input.data(), input.size(), 0};
    bool complete = false;
    while (in.pos < in.size)
    {
        ZSTD_outBuffer outBuffer{chunk.data(), chunk.size(), 0};
        const std::size_t rc = ZSTD_decompressStream(stream, &outBuffer, &in);
        if (ZSTD_isError(rc))
        {
            ZSTD_freeDStream(stream);
            return std::nullopt;
        }
        if (out.size() + outBuffer.pos > kMaxDecompressedBytes)
        {
            tooLarge = true;
            ZSTD_freeDStream(stream);
            return std::nullopt;
        }
        out.append(chunk.data(), outBuffer.pos);
        if (rc == 0)
        {
            complete = true;
            break;
        }
    }
    ZSTD_freeDStream(stream);
    // *** A FRAME THAT NEVER ENDED IS A FAILURE, NOT A PARTIAL RESULT. ***
    // The loop above only exits when the input is exhausted, so testing
    // `in.pos < in.size` here was dead: a TRUNCATED frame consumed all of its
    // input without ZSTD_decompressStream ever returning 0, fell through, and
    // handed back whatever had been decoded so far. A guest then proceeded on
    // half a payload with no error -- the worst outcome for a host whose job is
    // to report faithfully what a sample did.
    if (!complete)
        return std::nullopt;
    return out;
}

[[nodiscard]] std::optional<std::string> zstdCompress(std::string_view input)
{
    const std::size_t bound = ZSTD_compressBound(input.size());
    std::string out(bound, '\0');
    const std::size_t written =
        ZSTD_compress(out.data(), bound, input.data(), input.size(), ZSTD_CLEVEL_DEFAULT);
    if (ZSTD_isError(written))
        return std::nullopt;
    out.resize(written);
    return out;
}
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
        // Enum.CompressionAlgorithm has one member, Zstd, and this is REAL Zstd:
        // the codec is already linked for the HTTP transport's content-encoding,
        // so the same one the client uses is used here.
        //
        // It did not used to be. The data was wrapped in a self-describing
        // "CLZ0" container that only round-tripped inside this emulator, and
        // DecompressBuffer refused anything else -- so a sample handing real
        // Zstd to DecompressBuffer, which is the only thing a real sample ever
        // does, hit a hard stop. The container is still ACCEPTED on the way in
        // so buffers produced by older runs keep working.
        const std::string_view input = checkBufferArgument(state, 2);
        if (method == "CompressBuffer")
        {
            const std::optional<std::string> packed = zstdCompress(input);
            if (!packed)
                return raiseLuaError(state, "EncodingService: CompressBuffer failed");
            pushBuffer(state, *packed);
            return 1;
        }

        // Real Zstd first: this is what a client produces and what a sample
        // hands back.
        if (looksLikeZstdFrame(input))
        {
            if (method == "GetDecompressedBufferSize")
            {
                const unsigned long long declared =
                    ZSTD_getFrameContentSize(input.data(), input.size());
                if (declared == ZSTD_CONTENTSIZE_UNKNOWN
                    || declared == ZSTD_CONTENTSIZE_ERROR)
                {
                    // A frame need not record its size. Roblox returns an
                    // optional number, and nil is "cannot tell" -- decompressing
                    // just to answer would be a denial-of-service on a big one.
                    lua_pushnil(state);
                    return 1;
                }
                lua_pushnumber(state, static_cast<double>(declared));
                return 1;
            }

            bool tooLarge = false;
            const std::optional<std::string> plain = zstdDecompress(input, tooLarge);
            if (!plain)
                return raiseLuaError(state, tooLarge
                    ? "EncodingService: DecompressBuffer refused a frame that expands "
                      "past this host's decompression limit"
                    : "EncodingService: DecompressBuffer could not decompress the Zstd data");
            pushBuffer(state, *plain);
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
                "EncodingService: DecompressBuffer expects Zstd data");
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

    // *** FALL THROUGH, DO NOT RAISE. *** This used to end the dispatch for
    // anything it did not recognise, and its caller returned unconditionally --
    // so EncodingService lost every GENERIC Instance method. `svc:IsA("Instance")`
    // raised "EncodingService has no method 'IsA'" while `svc.IsA` happily
    // answered a function: indexing and calling disagreed, which is a worse tell
    // than either failing alone.
    //
    // -1 means "not mine"; the caller then continues to the generic handling,
    // matching dispatchPath2DMethod and dispatchFloatCurveMethod. The genuine
    // argument errors above still raise.
    return -1;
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

    // *** A SIGNAL RE-ENTERED 80 DEEP STOPS. *** (owner, 2026-10-12; E1) A
    // handler that sets the property its own signal is for fires that signal
    // again, and a client cuts the chain: measured in Studio, a
    // Transparency handler setting a new value each time ran 80 times, then
    // "Maximum event re-entrancy depth exceeded for Object.TransparencyChanged
    // when calling anonymous function on line 143 in [string "..."]" was
    // reported as an error and nothing more ran. Here handlers start at once,
    // nested, so the chain was native recursion until the stack gave out.
    constexpr int kMaxEventReentrancy = 80;
    int& depth = signalDepth[key];
    if (depth >= kMaxEventReentrancy)
    {
        const auto found = connections.find(key);
        std::string target = "a handler";
        if (found != connections.end())
            for (auto entry = found->second.rbegin(); entry != found->second.rend(); ++entry)
            {
                const std::shared_ptr<ConnectionRecord>& connection = *entry;
                if (!connection || !connection->connected || connection->callbackRef == LUA_NOREF)
                    continue;
                lua_State* L = activeCallbackState ? activeCallbackState : globalState;
                lua_getref(L, connection->callbackRef);
                lua_Debug ar{};
                if (lua_isfunction(L, -1) && lua_getinfo(L, -1, "sln", &ar))
                    target = (ar.name && *ar.name ? std::string("function ") + ar.name : std::string("anonymous function"))
                        + " on line " + std::to_string(ar.linedefined) + " in " + ar.short_src;
                lua_pop(L, 1);
                break;
            }
        const std::string name(signal);
        const std::string event = name.rfind("PropertyChanged:", 0) == 0 ? name.substr(16) + "Changed" : name;
        std::fprintf(stderr, "Maximum event re-entrancy depth exceeded for Object.%s when calling %s\n", event.c_str(),
            target.c_str());
        return;
    }
    struct DepthScope
    {
        std::unordered_map<std::string, int>& depths;
        const std::string& key;
        DepthScope(std::unordered_map<std::string, int>& d, const std::string& k)
            : depths(d)
            , key(k)
        {
            ++depths[key];
        }
        ~DepthScope()
        {
            if (const auto it = depths.find(key); it != depths.end() && --it->second <= 0)
                depths.erase(it);
        }
    } depthScope(signalDepth, key);

    // Threads parked in `signal:Wait()` wake with the fired arguments. This
    // runs even when the signal has no connections at all.
    if (scheduler)
        scheduler->fire(key, pushArguments);

    const auto found = connections.find(key);
    if (found == connections.end())
        return;

    lua_State* state = activeCallbackState ? activeCallbackState : globalState;
    const std::vector<std::shared_ptr<ConnectionRecord>> snapshot = found->second;
    // *** A CLIENT FIRES HANDLERS IN REVERSE CONNECTION ORDER. ***
    //
    // Four handlers connected to Heartbeat as 1,2,3,4 run 4,3,2,1 on a client
    // and ran 1,2,3,4 here. Measured, with ground truth in
    // repro/RBX_roblox_RBX_42_schedorder.txt.
    //
    // This is a pure CONTROL-FLOW divergence: every value every handler sees is
    // correct, and no error is raised, so nothing that compares values can find
    // it -- but any script with more than one handler on a signal executes them
    // in the opposite order from a client. The snapshot is taken first so a
    // handler that connects or disconnects during the walk cannot alter it,
    // which was already true and stays true reversed.
    for (auto entry = snapshot.rbegin(); entry != snapshot.rend(); ++entry)
    {
        const std::shared_ptr<ConnectionRecord>& connection = *entry;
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

    advanceTweens(deltaSeconds);
    advanceWalks(deltaSeconds);

    const std::shared_ptr<Instance> runService = model.getService("RunService");
    // *** PER-FRAME SIGNAL ORDER, MEASURED RATHER THAN TAKEN FROM THE DOCS. ***
    //
    //     a client   Heartbeat, RenderStepped, Stepped   (repeating)
    //     was here   RenderStepped, Heartbeat, Stepped
    //
    // NEITHER matches the documented RenderStepped -> Stepped -> Heartbeat, so
    // the documentation is wrong for both and only the measurement counts. That
    // is worth stating because "the spec says X" produced two false defects on
    // this project in one day, both of which a "fix" would have BROKEN.
    //
    // PostSimulation and PreRender are the modern aliases of Heartbeat and
    // RenderStepped, so each stays adjacent to the legacy name it duplicates.
    // Their position relative to each other is NOT measured -- only the three
    // legacy signals were.
    for (std::string_view signal : {"Heartbeat", "PostSimulation", "RenderStepped", "PreRender"})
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

// The sequence-valued properties whose defaults are COMPUTED rather than seeded
// -- the model's property map cannot build a NumberSequence or ColorSequence
// record. Captured 2026-08-31 (BULKPROP1/3/4); every one is a two-keypoint
// constant, one at time 0 and one at time 1.
//
// *** SHARED WITH THE WRITE PATH ON PURPOSE. *** It used to live inside
// lInstanceIndex, so __newindex knew nothing about these ten members and
// refused every write with "X is not a valid member of CLASS" -- a message that
// is both wrong (the member exists, and reads fine) and misleading. A sample in
// the corpus died on exactly that, assigning UIGradient.Color.
struct SequenceDefault
{
    std::string_view className;
    std::string_view member;
    bool colour;
    double value;   // ignored for colour, which is always white
};
// The font-valued property defaults, computed for the same reason the sequence
// ones are: the model's property map cannot build a Font record. SHARED with the
// write path, which knew nothing about them and so refused every assignment to
// TextLabel.FontFace with "not a valid member" -- of a member that reads fine.
// A corpus sample named it through a swallowed pcall.
//
// The last row is GetTextBoundsParams's **Font**, not FontFace: that class has
// no FontFace at all, and a client refuses it there, which this host already
// did correctly.
struct FontDefault
{
    std::string_view className;
    std::string_view member;
    std::string_view family;
    std::string_view weightName;
    std::int64_t weight;
};
inline constexpr FontDefault kFontDefaults[] = {
    {"TextLabel", "FontFace", "LegacyArial", "Regular", 400},
    {"TextButton", "FontFace", "LegacyArial", "Regular", 400},
    {"TextBox", "FontFace", "LegacyArial", "Regular", 400},
    {"InputActionLabel", "FontFace", "LegacyArial", "Regular", 400},
    {"BubbleChatMessageProperties", "FontFace", "GothamSSm", "Medium", 500},
    {"GetTextBoundsParams", "Font", "SourceSansPro", "Regular", 400},
};

inline constexpr SequenceDefault kSequenceDefaults[] = {
    {"Beam", "Color", true, 0.0},
    {"Beam", "Transparency", false, 0.5},
    {"ParticleEmitter", "Color", true, 0.0},
    {"ParticleEmitter", "Size", false, 1.0},
    {"ParticleEmitter", "Squash", false, 0.0},
    {"ParticleEmitter", "Transparency", false, 0.0},
    {"Trail", "Color", true, 0.0},
    {"Trail", "Transparency", false, 0.5},
    {"UIGradient", "Color", true, 0.0},
    {"UIGradient", "Transparency", false, 0.0},
};

int Environment::Impl::lInstanceIndex(lua_State* state)
{
    Impl* owner = instanceOwner(state);
    if (!owner)
        return raiseLuaTypeError(state, 1, "Instance");
    ActiveStateScope scope(owner, state);
    InstanceBox* box = requireInstanceBox(state, 1);
    const std::string keyStorage = checkMemberKey(state, 2, true);
    const char* keyText = keyStorage.c_str();
    const std::string_view key = keyText ? std::string_view(keyText) : std::string_view{};

    if (Debugger* debugger = Debugger::active(); debugger && debugger->watchingInstances())
        debugger->onInstanceAccess(state, box->value.get(), box->value->name(), key, false);

    // xdebug.set_readonly_property: exactly what it set, before anything the
    // member would otherwise answer
    if (!owner->propertyOverrides.empty())
        if (const auto found = owner->propertyOverrides.find(std::to_string(box->value->id()) + ":" + std::string(key));
            found != owner->propertyOverrides.end())
        {
            if (found->second.isNil)
                lua_pushnil(state);
            else
                debuggerGetRef(state, found->second.ref);
            return 1;
        }

    // xdebug.add_property / add_method / add_class: what the host added, before
    // anything the instance would answer otherwise
    if (const AddedProperty* added = owner->addedProperty(*box->value, key))
    {
        const PropertyOverride* value = &added->value;
        if (const auto values = owner->addedValues.find(box->value->id()); values != owner->addedValues.end())
            if (const auto assigned = values->second.find(std::string(key)); assigned != values->second.end())
                value = &assigned->second;
        if (value->isNil || value->ref == LUA_NOREF)
            lua_pushnil(state);
        else
            debuggerGetRef(state, value->ref);
        return 1;
    }
    if (owner->addedMethod(*box->value, key))
    {
        owner->pushMethodClosure(state, key);
        return 1;
    }

    if (key == "Name")
    {
        lua_pushlstring(state, box->value->name().data(), box->value->name().size());
        return 1;
    }
    // AbsoluteSize is derived, not stored: it is Size resolved against the
    // parent's own AbsoluteSize. Answering the stored default meant a Frame
    // sized 173x293 still reported 100x100, and anything measured in the
    // parent rectangle -- Path2D above all -- was measured in the wrong one.
    // Elapsed simulation time, which Roblox exposes on Workspace and which is
    // the same clock Stepped reports.
    if (key == "DistributedGameTime" && box->value->className() == "Workspace")
    {
        lua_pushnumber(state, std::chrono::duration<double>(
            std::chrono::steady_clock::now() - owner->started).count());
        return 1;
    }
    // A place's player cap. 12 is what the measured client reports, and it is
    // the default for a new place -- it is a per-place SETTING, so a place
    // configured differently would answer differently.
    if (key == "MaxPlayers" && box->value->className() == "Players")
    {
        lua_pushinteger(state, 12);
        return 1;
    }
    // Derived from the children rather than stored, so it cannot go stale.
    if (key == "NumPlayers" && box->value->className() == "Players")
    {
        int count = 0;
        for (const std::shared_ptr<Instance>& child : box->value->children())
            if (child && child->isA("Player"))
                ++count;
        lua_pushinteger(state, count);
        return 1;
    }
    // Which chat stack the place runs. Read is public in the API dump
    // (Security Read None, Write RobloxScriptSecurity), so a guest script can
    // read it and a real client answers -- this host raised "not a valid member"
    // instead, which no client does. TextChatService is the value a new place
    // reports and the modern default; LegacyChatService only appears in places
    // that opted out before the migration, which this offline DataModel is not.
    // Reported by a sample that reads it immediately after decrypting.
    if (key == "ChatVersion" && box->value->className() == "TextChatService")
    {
        owner->pushValue(state, EnumValue{"ChatVersion", "TextChatService", 1});
        return 1;
    }
    if (key == "AbsoluteSize" && DataModel::isGuiBase2d(box->value->className()))
    {
        const Point2 size = owner->guiAbsoluteSize(box->value.get());
        owner->pushValue(state, Vector2{size.x, size.y});
        return 1;
    }
    // Derived, exactly like AbsoluteSize above, and for the same reason: a
    // stored constant goes stale the moment CanvasSize or the frame changes.
    // AbsoluteWindowSize is the visible viewport and AbsoluteCanvasSize is
    // CanvasSize resolved against it.
    //
    // SIMPLIFICATION, stated rather than hidden: no scrollbar inset is
    // subtracted, so AbsoluteWindowSize equals AbsoluteSize. That is exactly
    // right whenever no scrollbar is showing, and off by ScrollBarThickness
    // along an axis that is currently scrollable. Nothing here renders or
    // decides scrollbar visibility, so the alternative would be inventing one.
    // *** CurrentPhysicalProperties: the CUSTOM one if set, else the MATERIAL's. ***
    // Absent here, so an ordinary read raised where a client answers. Measured
    // 2026-08-30 (probe CUSTOMPP1) across all four transitions:
    //
    //   default Plastic, no custom   0.699999988, 0.300000012, 0.5, 1, 1, 0.300000012
    //   custom density 5 set         5, 0.400000006, 0.600000024, 1, 1, 1
    //   Material -> Ice, custom set  unchanged -- the custom WINS over the material
    //   custom cleared, Ice          0.91900003, 0.0199999996, 0.150000006, 3, 1, 0.2
    //
    // Six values, the last being AcousticAbsorption -- see physicalPropertiesFor.
    // SpecificGravity is the part's DENSITY on its own -- 0.7 for default
    // plastic, measured 0.699999988079071 (the float32 of 0.7). It takes the
    // SAME custom-else-material route as CurrentPhysicalProperties directly
    // below, deliberately: deriving it from Mass and Size instead was one ULP
    // out (0.7000000476837158), because the float32 Size components make the
    // volume inexact. Sharing the source also stops the two ever disagreeing.
    if (key == "SpecificGravity" && box->value->isA("BasePart"))
    {
        if (const Value* custom = box->value->property("CustomPhysicalProperties"))
            if (const auto* record =
                    std::get_if<std::shared_ptr<const RecordValue>>(custom))
                if (*record)
                    for (const auto& field : (*record)->fields)
                        if (field.first == "Density")
                            if (const double* found = std::get_if<double>(&field.second))
                            {
                                lua_pushnumber(state, asFloat32(*found));
                                return 1;
                            }
        std::string material = "Plastic";
        if (const Value* found = box->value->property("Material"))
            if (const EnumValue* item = std::get_if<EnumValue>(found))
                material = item->itemName;
        const MaterialProperties* properties = physicalPropertiesFor(material);
        if (!properties)
            properties = physicalPropertiesFor("Plastic");
        lua_pushnumber(state, asFloat32(properties->density));
        return 1;
    }

    if (key == "CurrentPhysicalProperties" && box->value->isA("BasePart"))
    {
        if (const Value* custom = box->value->property("CustomPhysicalProperties"))
            if (!std::holds_alternative<std::monostate>(*custom))
            {
                owner->pushValue(state, *custom);
                return 1;
            }
        std::string material = "Plastic";
        if (const Value* found = box->value->property("Material"))
            if (const EnumValue* item = std::get_if<EnumValue>(found))
                material = item->itemName;
        const MaterialProperties* properties = physicalPropertiesFor(material);
        if (!properties)
            properties = physicalPropertiesFor("Plastic");
        owner->pushRecord(state, "PhysicalProperties", {
            {"Density", asFloat32(properties->density)},
            {"Friction", asFloat32(properties->friction)},
            {"Elasticity", asFloat32(properties->elasticity)},
            {"FrictionWeight", asFloat32(properties->frictionWeight)},
            {"ElasticityWeight", asFloat32(properties->elasticityWeight)},
            {"AcousticAbsorption", asFloat32(properties->acousticAbsorption)},
        });
        return 1;
    }

    if ((key == "AbsoluteWindowSize" || key == "AbsoluteCanvasSize")
        && box->value->className() == "ScrollingFrame")
    {
        const Point2 size = owner->guiAbsoluteSize(box->value.get());
        if (key == "AbsoluteWindowSize")
        {
            owner->pushValue(state, Vector2{size.x, size.y});
            return 1;
        }
        const Value* canvas = box->value->property("CanvasSize");
        const UDim2 canvasSize = canvas ? valueToUDim2(*canvas)
                                        : UDim2{UDim{0.0, 0}, UDim{2.0, 0}};
        owner->pushValue(state, Vector2{
            canvasSize.x.scale * size.x + static_cast<double>(canvasSize.x.offset),
            canvasSize.y.scale * size.y + static_cast<double>(canvasSize.y.offset)});
        return 1;
    }
    // AbsoluteRotation is the total rotation from the ancestors plus this
    // object's own, in degrees. Nothing here rotates a GUI, so it accumulates
    // whatever Rotation has been set rather than answering a stored default.
    if (key == "AbsoluteRotation" && DataModel::isGuiBase2d(box->value->className()))
    {
        double total = 0.0;
        for (const Instance* at = box->value.get();
             at != nullptr && DataModel::isGuiObject(at->className()); at = at->parent().get())
            if (const Value* rotation = at->property("Rotation"))
                if (const double* degrees = std::get_if<double>(rotation))
                    total += *degrees;
        lua_pushnumber(state, total);
        return 1;
    }
    // *** className and isA are the DEPRECATED LOWERCASE ALIASES and a client
    // still has both, on EVERY class. *** The other lowercase aliases were
    // already here -- children, clone, destroy, getChildren, isDescendantOf,
    // remove -- and these two had been missed. Security=None in the API dump.
    // *** BackgroundColor AND BorderColor ARE THE DEPRECATED BrickColor VIEWS of
    // BackgroundColor3 and BorderColor3. *** They must be COMPUTED, not stored:
    // a stored copy would desync the moment a script assigns the Color3, which is
    // the ordinary way these are set. Reachable on a client and absent here, so
    // reading either was a raise.
    // BasePart.BrickColor and its lowercase alias are the same kind of computed
    // view over Color that BackgroundColor is over BackgroundColor3, and they
    // must follow an assignment rather than be stored.
    // *** SCOPED TO BasePart. *** BasePart is the ONLY class in the dump that
    // declares BrickColor or its lowercase alias, but this test used to be
    // "has a Color3-typed Color property", which is true of a great many
    // classes. PointLight, SpotLight, SurfaceLight and UIStroke all answered a
    // BrickColor a client refuses -- 8 of the 42 leaks the widened property
    // audit found, and self-inflicted: the rule was written for BasePart and
    // never bounded to it.
    if ((key == "BrickColor" || key == "brickColor") && box->value->isA("BasePart"))
    {
        if (const Value* value = box->value->property("Color"))
            if (const Color3* colour = std::get_if<Color3>(value))
            {
                owner->pushBrickColorNearest(state, colour->r, colour->g, colour->b);
                return 1;
            }
    }
    // A fresh Tween's TweenInfo is exactly TweenInfo.new()'s default -- measured
    // (BULKPROP4): Time 1, DelayTime 0, RepeatCount 0, Reverses false,
    // EasingDirection Out, EasingStyle Quad. Served as a computed record rather
    // than seeded, because the model's property map has no way to build one.
    if (box->value->isA("Tween") && key == "TweenInfo")
    {
        owner->pushRecord(state, "TweenInfo", {
            {"Time", 1.0},
            {"EasingStyle", EnumValue{"EasingStyle", "Quad", 3}},
            {"EasingDirection", EnumValue{"EasingDirection", "Out", 1}},
            {"RepeatCount", std::int64_t{0}},
            {"Reverses", false},
            {"DelayTime", 0.0},
        });
        return 1;
    }

    // Players.localPlayer is the legacy lowercase alias of LocalPlayer, and
    // must track it rather than be stored separately -- the same shape as
    // Player.userId and Camera.CoordinateFrame.
    // *** game.workspace AND game.lighting ARE REAL, AND OLD CODE USES THEM
    // CONSTANTLY. *** The dump declares `workspace`, `lighting`, `Workspace`
    // and `RunService` as ReadOnly properties ON DataModel, all Security=None.
    // `game.Workspace` and `game.Lighting` happened to work here only because
    // child lookup finds a service by NAME -- but `game.workspace` raised, and
    // the lowercase spelling is the common one in older and obfuscated scripts.
    // A raise there kills the script outright.
    //
    // RunService is the one that cannot come from child lookup at all: the
    // service's Name is "Run Service", with a space, so `game.RunService` has
    // to resolve as a PROPERTY. Captured 2026-08-31 (CAPT1-CAPT5); all three
    // answered the service instance on a live client.
    //
    // Served as computed views, not stored: the service is fetched on demand,
    // so the alias cannot go stale or hand back a service that was never
    // created. GetService is what creates it, exactly as a client does.
    if (box->value->isA("DataModel"))
    {
        const char* service = nullptr;
        if (key == "workspace" || key == "Workspace")
            service = "Workspace";
        else if (key == "lighting")
            service = "Lighting";
        else if (key == "RunService")
            service = "RunService";
        if (service)
        {
            owner->pushInstance(state, owner->model.getService(service));
            return 1;
        }
    }

    if (box->value->isA("Players") && key == "localPlayer")
    {
        if (const Value* value = box->value->property("LocalPlayer"))
        {
            owner->pushValue(state, *value);
            return 1;
        }
    }

    // Camera.CoordinateFrame and .focus are the LEGACY ALIASES of CFrame and
    // Focus, not separate values -- so they are computed from them rather than
    // stored. A client answered 0, 20, 20 for CoordinateFrame, but that is
    // wherever the Studio viewport camera was sitting, not a default: baking it
    // in would freeze one session's camera into every run. Mirroring the real
    // property is right whatever this host's camera is.
    if (box->value->isA("Camera") && (key == "CoordinateFrame" || key == "focus"))
    {
        const char* source = key == "focus" ? "Focus" : "CFrame";
        if (const Value* value = box->value->property(source))
        {
            owner->pushValue(state, *value);
            return 1;
        }
    }

    // BasePart.ResizeableFaces is every face on a default part -- measured
    // (BASEPART1). Computed rather than stored because the model has no Faces
    // type, the same route BrickColor takes.
    if (box->value->isA("BasePart") && key == "ResizeableFaces")
    {
        owner->pushRecord(state, "Faces", {
            {"Top", true}, {"Bottom", true}, {"Left", true},
            {"Right", true}, {"Back", true}, {"Front", true},
        });
        return 1;
    }
    // *** THE LAST THIRTEEN PROPERTY DEFAULTS: SEQUENCES AND FontFace. ***
    // Captured 2026-08-31 (BULKPROP1/3/4). Like the Content and BrickColor
    // ones, the model's property map has no alternative for these types, so
    // they are computed here.
    //
    // Every sequence is a two-keypoint constant -- one at time 0 and one at
    // time 1 with the same value -- which is what NumberSequence.new(v) and
    // ColorSequence.new(c) build, and the host's own constructors already
    // print exactly the captured strings ("0 0.5 0 1 0.5 0 ").
    //
    // The VALUES differ per member and are not guessable: Beam and Trail carry
    // a 0.5 transparency, ParticleEmitter.Size is 1, and its Squash and
    // Transparency are 0. A single blanket default would be wrong for most.
    {
        for (const SequenceDefault& row : kSequenceDefaults)
        {
            if (key != row.member || !box->value->isA(std::string(row.className)))
                continue;
            // A value the guest ASSIGNED wins over the captured default. Without
            // this the computed default would keep being served and a write
            // would silently not stick, which is the failure the write fix below
            // would otherwise have produced.
            if (box->value->property(key) != nullptr)
                break;
            std::vector<std::vector<RecordField>> keypoints;
            for (double time : {0.0, 1.0})
            {
                std::vector<RecordField> keypoint{{"Time", time}};
                if (row.colour)
                    keypoint.push_back({"Value", Color3{1.0, 1.0, 1.0}});
                else
                {
                    keypoint.push_back({"Value", row.value});
                    keypoint.push_back({"Envelope", 0.0});
                }
                keypoints.push_back(std::move(keypoint));
            }
            owner->pushSequenceRecord(state,
                row.colour ? "ColorSequence" : "NumberSequence",
                row.colour ? "ColorSequenceKeypoint" : "NumberSequenceKeypoint",
                std::move(keypoints));
            return 1;
        }
    }

    // TextLabel, TextButton and TextBox all default to LegacyArial at Regular
    // weight and Normal style -- measured, and the same for all three, like
    // their TextColor3.
    // *** FOUR CLASSES, THREE DIFFERENT FAMILIES. *** Captured 2026-08-31
    // (CAPT1-CAPT5). The obvious guess -- "they all default to the text
    // classes' LegacyArial" -- is wrong twice out of four:
    //
    //     TextLabel/TextButton/TextBox   LegacyArial      Regular
    //     InputActionLabel               LegacyArial      Regular
    //     BubbleChatMessageProperties    GothamSSm        Medium
    //     GetTextBoundsParams            SourceSansPro    Regular
    //
    // BubbleChatMessageProperties is the one that also differs in WEIGHT, so a
    // table keyed on family alone would still have been wrong for it.
    {
        for (const FontDefault& row : kFontDefaults)
        {
            if (key != row.member || !box->value->isA(std::string(row.className)))
                continue;
            // An ASSIGNED value wins over the captured default, exactly as it
            // does for the sequences above -- without this a write would be
            // accepted and then never seen again.
            if (box->value->property(key) != nullptr)
                break;
            owner->pushRecord(state, "Font", {
                {"Family", "rbxasset://fonts/families/" + std::string(row.family) + ".json"},
                {"Weight", EnumValue{"FontWeight", std::string(row.weightName), row.weight}},
                {"Style", EnumValue{"FontStyle", "Normal", 0}},
            });
            return 1;
        }
    }

    // *** Axes, Faces AND Ray DEFAULTS. *** Three more the model's property map
    // cannot hold, captured the same way. ArcHandles ships all three axes and
    // Handles all six faces -- neither is empty, which a "default-construct it"
    // shortcut would have produced.
    if (key == "Axes" && box->value->isA("ArcHandles"))
    {
        owner->pushRecord(state, "Axes", {
            {"X", true}, {"Y", true}, {"Z", true},
            {"Top", false}, {"Bottom", false}, {"Left", false},
            {"Right", false}, {"Back", false}, {"Front", false},
        });
        return 1;
    }
    if (key == "Faces" && box->value->isA("Handles"))
    {
        owner->pushRecord(state, "Faces", {
            {"Top", true}, {"Bottom", true}, {"Left", true},
            {"Right", true}, {"Back", true}, {"Front", true},
        });
        return 1;
    }
    if (key == "Value" && box->value->isA("RayValue"))
    {
        owner->pushRecord(state, "Ray", {
            {"Origin", Vector3{}},
            {"Direction", Vector3{}},
            {"Unit", Vector3{}},
        });
        return 1;
    }

    // *** Content-VALUED DEFAULTS. *** Captured 2026-08-31 (BULKPROP1/3/4).
    // 25 members across 21 classes, and the model's property map has no Content
    // alternative, so they are computed here like the BrickColor ones.
    //
    // Most are the EMPTY content -- Content{SourceType=None} -- but four are
    // NOT, and those four are the reason this is a table rather than a blanket
    // "return Content.none": ParticleEmitter ships with a sparkles texture and
    // ScrollingFrame with three separate scrollbar images. A blanket empty
    // would have been right 21 times out of 25 and quietly wrong four times.
    {
        struct ContentDefault
        {
            std::string_view className;
            std::string_view member;
            std::string_view uri;   // empty means Content{SourceType=None}
        };
        static constexpr ContentDefault kContentDefaults[] = {
            {"Animation", "AnimationContent", ""},
            {"Beam", "TextureContent", ""},
            {"ClickDetector", "CursorIconContent", ""},
            {"Decal", "ColorMapContent", ""},
            {"Decal", "TextureContent", ""},
            {"FileMesh", "MeshContent", ""},
            {"FileMesh", "TextureContent", ""},
            {"ImageButton", "HoverImageContent", ""},
            {"ImageButton", "ImageContent", ""},
            {"ImageButton", "PressedImageContent", ""},
            {"ImageLabel", "ImageContent", ""},
            {"MeshPart", "TextureContent", ""},
            {"Sound", "AudioContent", ""},
            {"SpecialMesh", "MeshContent", ""},
            {"SpecialMesh", "TextureContent", ""},
            {"Texture", "ColorMapContent", ""},
            {"Texture", "TextureContent", ""},
            {"Tool", "TextureContent", ""},
            {"Trail", "TextureContent", ""},
            {"UserInputService", "MouseIconContent", ""},
            {"VideoFrame", "VideoContent", ""},
            {"ParticleEmitter", "TextureContent",
             "rbxasset://textures/particles/sparkles_main.dds"},
            {"ScrollingFrame", "BottomImageContent",
             "rbxasset://textures/ui/Scroll/scroll-bottom.png"},
            {"ScrollingFrame", "MidImageContent",
             "rbxasset://textures/ui/Scroll/scroll-middle.png"},
            {"ScrollingFrame", "TopImageContent",
             "rbxasset://textures/ui/Scroll/scroll-top.png"},
            // *** 25 MORE, CAPTURED (CAPT1-CAPT5, 2026-08-31). *** 9 of them
            // carry a REAL asset path, and none of those is guessable: Sky ships
            // six skybox faces plus a sun and a moon, and ImageHandleAdornment a
            // default surface texture. "Return Content.none for everything" would
            // have been right 17 times out of 25 and quietly wrong 8 times -- and
            // those 8 are exactly the kind of path a sample reads back.
            {"AdGui", "FallbackImageContent", ""},
            {"AudioPlayer", "AudioContent", ""},
            {"CharacterMesh", "BaseTextureContent", ""},
            {"CharacterMesh", "MeshContent", ""},
            {"CharacterMesh", "OverlayTextureContent", ""},
            {"DragDetector", "ActivatedCursorIconContent", ""},
            {"HopperBin", "TextureContent", ""},
            {"ImageHandleAdornment", "ImageContent",
             "rbxasset://textures/SurfacesDefault.png"},
            {"InputActionLabel", "ResolvedImageContent", ""},
            {"InputBinding", "DisplayImage", ""},
            {"Pants", "PantsTemplateContent", ""},
            {"Shirt", "ShirtTemplateContent", ""},
            {"ShirtGraphic", "TextureContent", ""},
            {"Sky", "MoonTextureContent",
             "rbxasset://sky/moon.jpg"},
            {"Sky", "SkyboxBackContent",
             "rbxasset://textures/sky/sky512_bk.tex"},
            {"Sky", "SkyboxDownContent",
             "rbxasset://textures/sky/sky512_dn.tex"},
            {"Sky", "SkyboxFrontContent",
             "rbxasset://textures/sky/sky512_ft.tex"},
            {"Sky", "SkyboxLeftContent",
             "rbxasset://textures/sky/sky512_lf.tex"},
            {"Sky", "SkyboxRightContent",
             "rbxasset://textures/sky/sky512_rt.tex"},
            {"Sky", "SkyboxUpContent",
             "rbxasset://textures/sky/sky512_up.tex"},
            {"Sky", "SunTextureContent",
             "rbxasset://sky/sun.jpg"},
            {"UIDragDetector", "ActivatedCursorIconContent", ""},
            {"UIDragDetector", "CursorIconContent", ""},
            {"VideoPlayer", "VideoContent", ""},
            {"WrapTextureTransfer", "ReferenceCageMeshContent", ""},
        };
        for (const ContentDefault& row : kContentDefaults)
        {
            if (key != row.member || !box->value->isA(std::string(row.className)))
                continue;
            if (row.uri.empty())
            {
                owner->pushRecord(state, "Content", {
                    {"SourceType", EnumValue{"ContentSourceType", "None", 0}},
                    {"Uri", Value{std::monostate{}}},
                    {"Object", Value{std::monostate{}}},
                });
            }
            else
            {
                owner->pushRecord(state, "Content", {
                    {"SourceType", EnumValue{"ContentSourceType", "Uri", 1}},
                    {"Uri", std::string(row.uri)},
                    {"Object", Value{std::monostate{}}},
                });
            }
            return 1;
        }
    }

    // *** BrickColor-VALUED DEFAULTS, BY NAME. *** Captured 2026-08-31
    // (BULKPROP1/3/4). The model's property map has no BrickColor alternative,
    // so these are computed here -- the same route BasePart.BrickColor and
    // Player.TeamColor take.
    //
    // BY NAME, not by nearest colour: several palette entries share a colour,
    // and a colour lookup cannot separate them (nearest(1,1,1) answers
    // "Institutional white" where a client says "White").
    //
    // The values are not guessable from the class: the constraints alone use
    // four different colours -- Bright blue, New Yeller, Black, Earth orange
    // and Lemon metalic -- with no pattern tying them to what the constraint
    // does.
    {
        struct BrickColorDefault
        {
            std::string_view className;
            std::string_view member;
            std::string_view colour;
        };
        static constexpr BrickColorDefault kBrickColorDefaults[] = {
            {"AlignOrientation", "Color", "Bright blue"},
            {"AlignPosition", "Color", "Medium stone grey"},
            {"BallSocketConstraint", "Color", "New Yeller"},
            {"BrickColorValue", "Value", "Medium stone grey"},
            {"HingeConstraint", "Color", "New Yeller"},
            {"RodConstraint", "Color", "Black"},
            {"RopeConstraint", "Color", "Earth orange"},
            {"SelectionBox", "Color", "Bright blue"},
            {"SelectionBox", "SurfaceColor", "Bright blue"},
            {"SelectionSphere", "Color", "Bright blue"},
            {"SelectionSphere", "SurfaceColor", "Bright blue"},
            {"SpawnLocation", "TeamColor", "Medium stone grey"},
            {"SpringConstraint", "Color", "Lemon metalic"},
            {"Team", "TeamColor", "White"},
            // *** 36 MORE, CAPTURED (CAPT1-CAPT5, 2026-08-31). *** Every one
            // read off a live client. Not a single default here is guessable:
            // BodyColors ships the classic avatar palette -- Cool yellow head
            // and arms, Dark green torso, Bright blue legs -- and the adornments
            // split between Bright blue and White. LinearVelocity is Black while
            // the constraint next to it is New Yeller.
            //
            // Looked up BY NAME, not by nearest(): several palette entries share
            // a colour and nearest() cannot separate them.
            {"AngularVelocity", "Color", "Bright blue"},
            {"AnimationConstraint", "Color", "Bright blue"},
            {"ArcHandles", "Color", "Bright blue"},
            {"BodyColors", "HeadColor", "Cool yellow"},
            {"BodyColors", "LeftArmColor", "Cool yellow"},
            {"BodyColors", "LeftLegColor", "Bright blue"},
            {"BodyColors", "RightArmColor", "Cool yellow"},
            {"BodyColors", "RightLegColor", "Bright blue"},
            {"BodyColors", "TorsoColor", "Dark green"},
            {"BoxHandleAdornment", "Color", "Bright blue"},
            {"ConeHandleAdornment", "Color", "Bright blue"},
            {"CylinderHandleAdornment", "Color", "Bright blue"},
            {"CylindricalConstraint", "Color", "New Yeller"},
            {"Flag", "TeamColor", "Medium stone grey"},
            {"FlagStand", "TeamColor", "Medium stone grey"},
            {"FloorWire", "Color", "Bright blue"},
            {"Handles", "Color", "Bright blue"},
            {"ImageHandleAdornment", "Color", "White"},
            {"LineForce", "Color", "Bright blue"},
            {"LineHandleAdornment", "Color", "Bright blue"},
            {"LinearVelocity", "Color", "Black"},
            {"Plane", "Color", "Medium stone grey"},
            {"PlaneConstraint", "Color", "Medium stone grey"},
            {"PrismaticConstraint", "Color", "New Yeller"},
            {"PyramidHandleAdornment", "Color", "Bright blue"},
            {"RigidConstraint", "Color", "Medium stone grey"},
            {"SelectionPartLasso", "Color", "Bright blue"},
            {"SelectionPointLasso", "Color", "Bright blue"},
            {"Skin", "SkinColor", "Cool yellow"},
            {"SphereHandleAdornment", "Color", "Bright blue"},
            {"SurfaceSelection", "Color", "Bright blue"},
            {"Torque", "Color", "Bright blue"},
            {"TorsionSpringConstraint", "Color", "Lemon metalic"},
            {"UniversalConstraint", "Color", "New Yeller"},
            {"VectorForce", "Color", "Bright blue"},
            {"WireframeHandleAdornment", "Color", "Bright blue"},
        };
        for (const BrickColorDefault& row : kBrickColorDefaults)
        {
            if (key != row.member || !box->value->isA(std::string(row.className)))
                continue;
            const BrickColorEntry& entry = brickColorByName(row.colour);
            const Color3 colour{channelFrom255(entry.r), channelFrom255(entry.g),
                                channelFrom255(entry.b)};
            owner->pushRecord(state, "BrickColor", {
                {"Name", std::string(entry.name)},
                {"Number", static_cast<std::int64_t>(entry.number)},
                {"Color", colour},
                {"r", colour.r}, {"g", colour.g}, {"b", colour.b},
            });
            return 1;
        }
    }

    // Player.TeamColor is the same kind of computed BrickColor view. Measured
    // White on a real client's LocalPlayer with no Team (probe PLAYER9), which
    // is what this host always is. The lowercase userId is the legacy alias of
    // UserId and must track it rather than being stored separately.
    if (box->value->isA("Player") && (key == "TeamColor" || key == "userId"))
    {
        if (key == "userId")
        {
            if (const Value* value = box->value->property("UserId"))
            {
                owner->pushValue(state, *value);
                return 1;
            }
        }
        else
        {
            // *** BY NAME, NOT BY NEAREST COLOUR. *** pushBrickColorNearest(1,1,1)
            // answers "Institutional white", which shares the palette's (1,1,1)
            // with plain "White" and wins the nearest-match. A client says
            // White, number 1 -- measured (PLAYER9) -- so the entry is looked up
            // by name. A colour lookup cannot distinguish two entries that ARE
            // the same colour.
            const BrickColorEntry& entry = brickColorByName("White");
            const Color3 colour{channelFrom255(entry.r), channelFrom255(entry.g),
                                channelFrom255(entry.b)};
            owner->pushRecord(state, "BrickColor", {
                {"Name", std::string(entry.name)},
                {"Number", static_cast<std::int64_t>(entry.number)},
                {"Color", colour},
                {"r", colour.r}, {"g", colour.g}, {"b", colour.b},
            });
            return 1;
        }
    }
    // TextColor belongs with these: it is the legacy BrickColor mirror of
    // TextColor3, not a stored default. A client answers Black on a fresh
    // TextLabel because TextColor3 is black -- measured (BULKPROP3) -- so
    // computing it keeps the pair consistent if either is assigned.
    // *** EACH VIEW SCOPED TO THE CLASS THAT DECLARES IT. *** These three are
    // the deprecated BrickColor views of BackgroundColor3 / BorderColor3 /
    // TextColor3, and the test used to be "does it have the Color3 underneath",
    // which is a property of the VALUE, not of the class.
    //
    // BackgroundColor and BorderColor are declared on GuiObject, so every
    // GuiObject has them. TextColor is declared on only three classes --
    // TextLabel, TextButton, TextBox -- and the moment InputActionLabel got a
    // captured TextColor3, it answered a TextColor a client refuses. Exactly
    // the BasePart.BrickColor mistake, one datatype along; caught by the
    // reverse audit on the very next run.
    if (key == "BackgroundColor" || key == "BorderColor" || key == "TextColor")
    {
        const bool scoped = (key == "TextColor")
            ? (box->value->isA("TextLabel") || box->value->isA("TextButton")
               || box->value->isA("TextBox"))
            : box->value->isA("GuiObject");
        if (scoped)
        {
            const std::string source = std::string(key) + "3";
            if (const Value* value = box->value->property(source))
                if (const Color3* colour = std::get_if<Color3>(value))
                {
                    owner->pushBrickColorNearest(state, colour->r, colour->g, colour->b);
                    return 1;
                }
        }
    }
    if (key == "ClassName" || key == "className")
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
    // Sandboxed answers; IsInSandbox does NOT. They were handled together here,
    // which was wrong: MEASURED on a real client (studio-harness/TAMPER1.txt),
    // `part.Sandboxed` returns false while `part.IsInSandbox` raises
    // "IsInSandbox is not a valid member of Part". Answering it was a tamper
    // tell, so it is now simply absent and falls through to the standard
    // not-a-valid-member path.
    if (key == "Sandboxed")
    {
        lua_pushboolean(state, 0);
        return 1;
    }
    if (key == "UniqueId")
    {
        // *** DOES NOT ANSWER. *** This host used to hand back an opaque id.
        // A real client raises a CAPABILITY error, not a missing-member one:
        //     The current thread cannot read 'UniqueId' (lacking capability RobloxScript)
        // Measured on Part, Folder and Workspace alike (TAMPER1.txt). The exact
        // text matters -- it is distinguishable from "not a valid member", and a
        // sample that probes for tamper tells can tell the two apart.
        return raiseBareLuaError(state,
            "The current thread cannot read 'UniqueId' (lacking capability RobloxScript)");
    }
    if (key == "Capabilities")
    {
        // *** THIS USED TO ANSWER `number 0`. *** A client answers a
        // SecurityCapabilities value whose tostring is EMPTY -- measured on
        // Folder, Part, Script, LocalScript, Actor and ModuleScript, at real
        // LocalScript level (studio-harness SECCAP1, 2026-08-30).
        //
        // The old comment argued the number was the closest honest answer
        // because the datatype was not modelled. It is modelled now, so the
        // reason has expired: `typeof(x.Capabilities)` said "number" here and
        // "SecurityCapabilities" on a client, on EVERY instance, which is a
        // tamper tell available to anything that looks. Empty is still the right
        // CONTENT -- nothing is granted offline -- but empty-of-the-right-type.
        //
        // A value ASSIGNED to the property wins: a client accepts the write and
        // reads the assigned set back, so answering the empty default regardless
        // would make the write silently ineffective, which is the same class of
        // defect one level along.
        if (const Value* assigned = box->value->property("Capabilities"))
        {
            owner->pushValue(state, *assigned);
            return 1;
        }
        owner->pushRecord(state, "SecurityCapabilities", {}, {});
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
        // *** THE DEPRECATED LOWERCASE ALIASES ARE THE SAME SIGNAL, not a second
        // one. *** Registering childAdded as its own name made it exist and never
        // fire -- worse than absent, because a script that connects to it silently
        // never runs. It resolves to the canonical name so both share one signal
        // and one connection list.
        std::string signalName(key);
        if (signalName == "childAdded")
            signalName = "ChildAdded";
        // ...and `changed` is the deprecated alias of Changed on the Value
        // classes. Same signal, same connection list: registering it separately
        // would give a script a signal that exists and never fires, which is
        // worse than absent because the connect succeeds.
        else if (signalName == "changed")
            signalName = "Changed";
        owner->pushSignal(state, box->value, signalName);
        return 1;
    }
    if (box->value && isCallbackMember(box->value->className(), key))
        return raiseBareLuaError(state,
            std::string(key) + " is a callback member of "
            + std::string(box->value->className())
            + "; you can only set the callback value, get is not available");

    if (owner->isKnownMethod(key))
    {
        // *** A CLASS-SCOPED METHOD EXISTS ONLY ON THE CLASS THAT DECLARES IT
        // (and its subclasses). *** On anything else it falls through to the
        // "is not a valid member" error below, which is what a client answers.
        // See kMethodOwners: this is the read side of the flat-set defect, and
        // it is what stopped part.GetService being a function.
        bool allowed = true;
        if (methodIsClassScoped(key))
        {
            allowed = false;
            if (box->value)
            {
                for (const auto& row : kMethodOwners)
                {
                    if (row.first == key
                        && box->value->isA(std::string(row.second)))
                    {
                        allowed = true;
                        break;
                    }
                }
            }
        }
        if (allowed)
        {
            owner->pushMethodClosure(state, key);
            return 1;
        }
    }

    // An Instance is not a table: reading a member it does not have throws on
    // Roblox rather than answering nil. The write path already matched; this is
    // the read side of the same check, and obfuscators probe both.
    //
    // MEASURED against a client, twice: NO "chunk:line:" prefix, and the quoted
    // name is the FULL PATH, not the bare name.
    //     client   never is not a valid member of Folder "Workspace.Folder"
    //     this was never is not a valid member of Folder "Folder"  + a prefix
    // The DataModel case was measured first and read as special to that class;
    // a Folder does the same, so the rule is general and the class test is gone.
    const std::string message = std::string(key) + " is not a valid member of "
        + std::string(box->value->className()) + " \"" + box->value->fullName() + "\"";
    return raiseBareLuaError(state, message);
}

// Lua's own tonumber() semantics for the enum-assignment path: a client accepts
// `t.Font = " 8 "`, so surrounding whitespace is tolerated, and rejects anything
// with trailing junk. Returns nullopt when the text is not a number at all,
// which is what separates "Invalid value \"Nope\"" from "Invalid value 9999".
static std::optional<double> parseNumericText(const std::string& text)
{
    const char* begin = text.c_str();
    char* end = nullptr;
    errno = 0;
    const double parsed = std::strtod(begin, &end);
    if (end == begin)
        return std::nullopt;
    while (*end != '\0' && std::isspace(static_cast<unsigned char>(*end)) != 0)
        ++end;
    if (*end != '\0')
        return std::nullopt;
    if (!std::isfinite(parsed))
        return std::nullopt;
    return parsed;
}

int Environment::Impl::lInstanceNewIndex(lua_State* state)
{
    Impl* owner = instanceOwner(state);
    if (!owner)
        return raiseLuaTypeError(state, 1, "Instance");
    ActiveStateScope scope(owner, state);
    InstanceBox* box = requireInstanceBox(state, 1);
    const std::string key = checkMemberKey(state, 2, true);

    // A member xdebug.set_readonly_property set reads what the script assigns
    // from now on. A write that raises (a read-only member) leaves it set: the
    // override is put back while the error unwinds.
    struct OverrideEnds
    {
        Impl* owner;
        lua_State* state;
        std::string key;
        PropertyOverride taken;
        int exceptions = std::uncaught_exceptions();
        ~OverrideEnds()
        {
            if (taken.ref == LUA_NOREF && !taken.isNil)
                return;
            if (std::uncaught_exceptions() > exceptions)
                owner->propertyOverrides[key] = taken;
            else if (taken.ref != LUA_NOREF)
                debuggerUnref(state, taken.ref);
        }
    } overrideEnds{owner, state, std::to_string(box->value->id()) + ":" + key, {}};
    if (const auto found = owner->propertyOverrides.find(overrideEnds.key); found != owner->propertyOverrides.end())
    {
        overrideEnds.taken = found->second;
        owner->propertyOverrides.erase(found);
    }

    // An Instance property write never reaches a store instruction the debugger
    // could decode, so it is reported from here.
    if (Debugger* debugger = Debugger::active(); debugger && debugger->watchingInstances())
        debugger->onInstanceAccess(state, box->value.get(), box->value->name(), key, true);

    // xdebug.add_property: a read-only one refuses as a client's does; a
    // writable one keeps what is assigned, per instance, and fires Changed and
    // its own changed signal -- unless the value is the one it already holds
    // (see Instance::setProperty, E1)
    if (const AddedProperty* added = owner->addedProperty(*box->value, key))
    {
        if (added->readOnly)
            return raiseBareLuaError(state, "Unable to assign property " + key + ". Property is read only");
        auto& values = owner->addedValues[box->value->id()];
        const auto assigned = values.find(key);
        const PropertyOverride& held = assigned != values.end() ? assigned->second : added->value;
        if (held.isNil || held.ref == LUA_NOREF)
            lua_pushnil(state);
        else
            debuggerGetRef(state, held.ref);
        const bool same = lua_rawequal(state, -1, 3) != 0;
        lua_pop(state, 1);
        if (same)
            return 0;
        PropertyOverride value;
        if (lua_isnil(state, 3))
            value.isNil = true;
        else
            value.ref = debuggerRef(state, 3);
        if (assigned != values.end())
        {
            if (assigned->second.ref != LUA_NOREF)
                debuggerUnref(state, assigned->second.ref);
            assigned->second = value;
        }
        else
        {
            values.emplace(key, value);
        }
        owner->model.emit({ModelEventType::PropertyChanged, box->value, {}, key});
        return 0;
    }

    if (key == "Name")
    {
        // A NON-STRING is refused with Roblox's property wording, not Luau's
        // argument error. Measured 2026-08-30 (probe NILASSIGN1):
        //     part.Name = nil
        //       Unable to assign property Name. string expected, got nil
        // luaL_checklstring alone answered "invalid argument #3 to '__newindex'
        // (string expected, got nil)", which names an internal metamethod no
        // script mentions. A NUMBER is still accepted and coerced -- a client
        // does that too, and part.Name = 5 reads back "5".
        if (!lua_isstring(state, 3))
            return raiseBareLuaError(state,
                "Unable to assign property Name. string expected, got "
                + std::string(luaL_typename(state, 3)));
        std::size_t length = 0;
        const char* text = luaL_checklstring(state, 3, &length);
        box->value->setName(std::string(text, length));
        return 0;
    }
    if (key == "Parent")
    {
        if (!lua_isnil(state, 3) && !testBox<InstanceBox>(state, 3, kInstanceMeta))
            return raiseArgumentError(state, 3, "Instance");
        const std::shared_ptr<Instance> parent = owner->readInstance(state, 3, true);
        std::string error;
        // No position prefix: measured on the destroyed-instance case, where a
        // client answers the bare "The Parent property of X is locked, ...".
        if (!box->value->setParent(parent, error))
            return raiseBareLuaError(state, error);
        return 0;
    }
    if (key == "ClassName" || key == "className")
    {
        // MEASURED: a client names the property and the reason, with no
        // position prefix. "ClassName is read-only" was this host's own wording.
        //
        // The TYPE is checked BEFORE read-only, which is not obvious and was
        // measured (TAMPER2.txt): `part.ClassName = false` answers
        // "string expected, got boolean", NOT "Property is read only". Only a
        // string-typed assignment reaches the read-only message.
        if (lua_type(state, 3) != LUA_TSTRING)
            return raiseBareLuaError(state,
                "Unable to assign property ClassName. string expected, got "
                + std::string(luaL_typename(state, 3)));
        return raiseBareLuaError(state,
            "Unable to assign property ClassName. Property is read only");
    }
    // A client ACCEPTS a write to RobloxLocked (measured, TAMPER2.txt) even
    // though it is deprecated; this host raised "not a valid member" because it
    // has a read handler but no stored property. Accept and ignore, exactly as
    // Sandboxed does -- there is no locking boundary offline.
    if (key == "RobloxLocked")
        return 0;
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
    // *** THESE ARE NOW MEASURED *** (studio-harness/TAMPER2.txt). The comment
    // that used to sit here said the four were "kept in step" with ClassName and
    // answered "Property is read only" for all of them. A real client answers
    // three DIFFERENT things, and the old reply was wrong for every one:
    //     part.IsInSandbox    = x -> IsInSandbox is not a valid member of Part "Part"
    //     part.PredictionMode = x -> PredictionMode is not a valid member of Part "Part"
    //     part.UniqueId       = x -> The current thread cannot write 'UniqueId'
    //                                (lacking capability RobloxScript)
    //     part.Capabilities   = x -> Unable to assign property Capabilities.
    //                                SecurityCapabilities expected, got boolean
    // IsInSandbox and PredictionMode are simply absent now, so they fall through
    // to the standard not-a-valid-member path above and need no case here.
    // Reading and writing must agree: the read side raises the same capability
    // text for UniqueId, and leaving the write side saying "read only" would
    // have leaked a different tell from the same member.
    if (key == "UniqueId")
        return raiseBareLuaError(state,
            "The current thread cannot write 'UniqueId' (lacking capability RobloxScript)");
    // Capabilities now type-checks for real. The old note here said this was
    // "STILL NOT RIGHT and left deliberately" because the SecurityCapabilities
    // datatype was not modelled, so the honest message could not be produced and
    // read-only was the nearest answer. The datatype IS modelled now, and the
    // measured behaviour is a plain type check that ACCEPTS a valid value:
    //
    //     f.Capabilities = true                     Unable to assign property
    //                                               Capabilities. SecurityCapabilities
    //                                               expected, got boolean
    //     f.Capabilities = 0                        ... got number
    //     f.Capabilities = SecurityCapabilities.new(Network)
    //                                               OK, and reads back "Network"
    //
    // Note the last line: "read only" was wrong in BOTH directions -- it refused
    // a write a client accepts, and it named the wrong reason for the ones a
    // client refuses.
    if (key == "Capabilities")
    {
        RecordBox* record = testRecordBox(state, 3);
        if (!record || record->typeName != "SecurityCapabilities")
        {
            // "got boolean" and "got number" are the two forms measured. A
            // Roblox datatype names ITS type rather than "userdata", which is
            // what typeof would answer, so a record reports its own typeName.
            RecordBox* other = testRecordBox(state, 3);
            const std::string given = other ? other->typeName
                                            : std::string(luaL_typename(state, 3));
            return raiseBareLuaError(state,
                "Unable to assign property Capabilities. SecurityCapabilities expected, got "
                + given);
        }
        // Accepted. Nothing offline consults a capability set, so the value is
        // stored on the instance like any other property rather than acted on.
        Value stored;
        std::string error;
        if (owner->readValue(state, 3, stored, error))
            box->value->setProperty("Capabilities", stored);
        return 0;
    }

    // A callback member accepts ANY value, a non-function included (measured),
    // and is stored so BindableFunction:Invoke can find it.
    if (box->value && isCallbackMember(box->value->className(), key))
    {
        // The assigned value goes to the registry because a Value cannot hold a
        // function, and Invoke below reads it back -- a client really does run
        // the callback (bf.OnInvoke = f; bf:Invoke(21) answers 42, CALLBACK1).
        //
        // WHATEVER was assigned is kept, not only a function. A client CALLS
        // what is there rather than checking it first, so bf.OnInvoke = 5 then
        // bf:Invoke(1) raises "attempt to call a number value" (INVOKE3 row F).
        // Storing only functions made that answer nil and swallowed a real
        // error. Assigning nil CLEARS it, leaving the member unset.
        const std::string refKey =
            std::to_string(box->value->id()) + ":" + std::string(key);
        if (const auto existing = owner->callbackRefs.find(refKey);
            existing != owner->callbackRefs.end())
        {
            lua_unref(state, existing->second);
            owner->callbackRefs.erase(existing);
        }
        if (!lua_isnil(state, 3))
        {
            lua_pushvalue(state, 3);
            owner->callbackRefs.emplace(refKey, lua_ref(state, -1));
            lua_pop(state, 1);
        }
        return 0;
    }

    // An Instance is not a table: assigning a member it does not have throws
    // in real Roblox ("X is not a valid member of CLASS"). Allowing arbitrary
    // members is a tamper tell -- Luraph probes it with
    // `pcall(function() game.<garbage> = 1 end)` and expects a failure. Only
    // properties the instance already carries (pre-populated per class) may be
    // written; an unknown key is rejected exactly as Roblox rejects it.
    // The ten sequence-valued members are READABLE (served from
    // kSequenceDefaults) but were never seeded, so the existence test below
    // rejected every write to them as "not a valid member" -- of a member that
    // demonstrably exists. Measured against a client (probe SEQWRITE1):
    //
    //     g.Color = ColorSequence.new(...)   OK, and reads back
    //     g.Color = Color3.new(1,0,0)        Unable to assign property Color.
    //                                        ColorSequence expected, got Color3
    //     g.Color = 5 / nil / NumberSequence ... got number / nil / NumberSequence
    //
    // so a wrong type is a TYPE error, never a membership error.
    // FontFace has the same shape as the sequences: computed on read, unknown to
    // the write path, so every assignment was refused as a membership error.
    // Measured 2026-09-03 (probe FONTFACE2): a Font is accepted and reads back,
    // and a wrong type is a TYPE error naming the datatype --
    //     t.FontFace = 5              Unable to assign property FontFace.
    //                                 Font expected, got number
    //     t.FontFace = Enum.Font.Gotham   ... got EnumItem
    for (const FontDefault& row : kFontDefaults)
    {
        if (key != row.member || !box->value->isA(std::string(row.className)))
            continue;
        RecordBox* record = testRecordBox(state, 3);
        if (!record || record->typeName != "Font")
        {
            const std::string given = record ? record->typeName
                                             : std::string(luaL_typename(state, 3));
            return raiseBareLuaError(state,
                "Unable to assign property " + key + ". Font expected, got " + given);
        }
        Value stored;
        std::string error;
        if (owner->readValue(state, 3, stored, error))
            box->value->setProperty(key, stored);
        return 0;
    }

    for (const SequenceDefault& row : kSequenceDefaults)
    {
        if (key != row.member || !box->value->isA(std::string(row.className)))
            continue;
        const char* wanted = row.colour ? "ColorSequence" : "NumberSequence";
        RecordBox* record = testRecordBox(state, 3);
        if (!record || record->typeName != wanted)
        {
            // A Roblox datatype names ITS type rather than "userdata", the same
            // rule the Capabilities check above follows.
            const std::string given = record ? record->typeName
                                             : std::string(luaL_typename(state, 3));
            return raiseBareLuaError(state,
                "Unable to assign property " + key + ". " + std::string(wanted)
                + " expected, got " + given);
        }
        Value stored;
        std::string error;
        if (owner->readValue(state, 3, stored, error))
            box->value->setProperty(key, stored);
        return 0;
    }

    if (box->value->property(key) == nullptr)
    {
        // Same shape as the read path above. The READ side is measured; this
        // one is not, and is kept identical to it rather than left inconsistent.
        return raiseBareLuaError(state,
            key + " is not a valid member of "
            + std::string(box->value->className()) + " \"" + box->value->fullName() + "\"");
    }

    // *** ENUM ASSIGNMENT, MEASURED AGAINST A REAL CLIENT ***
    // (studio-harness/ENUMCOERCE1.txt and ENUMCOERCE2.txt, captured in edit
    // context, which EDITVAL1 proved equivalent to Play). This host accepted
    // ONLY an EnumItem and raised on everything else, which stopped a sample
    // on `TextLabel.Font = 8`. A client accepts three forms and rejects the
    // rest, with these exact texts:
    //     t.Font = Enum.Font.SourceSans   ok
    //     t.Font = 8                      ok -> Enum.Font.Garamond
    //     t.Font = "SourceSans"           ok  (by NAME)
    //     t.Font = "8"                    ok -> Garamond (digit string, by VALUE)
    //     t.Font = " 8 "                  ok  (surrounding space tolerated)
    //     t.Font = 8.6 / 8.4              ok -> Garamond: TRUNCATES toward
    //                                     zero, it does NOT round (8.6 would
    //                                     be Cartoon if it rounded)
    //     t.Font = -0.5                   ok -> Legacy(0), same truncation
    //     t.Font = 9999   Unable to assign property Font. Invalid value 9999 for enum Font
    //     t.Font = -1     Unable to assign property Font. Invalid value -1 for enum Font
    //     t.Font = "9999" Unable to assign property Font. Invalid value 9999 for enum Font
    //                     ^ a numeric STRING reports as a NUMBER, unquoted
    //     t.Font = "Nope" Unable to assign property Font. Invalid value "Nope" for enum Font
    //     t.Font = true   Unable to assign property Font. EnumItem, number, or string expected, got boolean
    //
    // Validated against the enum's ACTUAL values, never a range: Enum.Font
    // runs 0..51 and then 100, so 52..99 are invalid and a range check would
    // wrongly accept them. Accepting what a client refuses is a tamper tell,
    // which is the whole reason this is measured rather than assumed.
    // Runs BEFORE readValue, because readValue rejects a table with its own
    // prefixed message and a client answers the bare enum text instead.
    // A userdata may be a real EnumItem, so that falls through to readValue.
    const Value* target = box->value->property(key);
    Value value;
    bool coerced = false;
    if (target && std::holds_alternative<EnumValue>(*target)
        && lua_type(state, 3) != LUA_TUSERDATA)
    {
        const std::string& enumName = std::get<EnumValue>(*target).enumName;
        const auto byValue = [&](std::int64_t v) -> const robloxenums::EnumMember* {
            if (const std::vector<robloxenums::EnumMember>* items =
                    robloxenums::members(enumName))
                for (const robloxenums::EnumMember& item : *items)
                    if (item.value == v)
                        return &item;
            return nullptr;
        };
        const int argType = lua_type(state, 3);
        if (argType == LUA_TSTRING)
        {
            const std::string text = lua_tostring(state, 3);
            if (const std::int64_t named = robloxenums::value(enumName, text); named >= 0)
            {
                value = EnumValue{enumName, text, named};
                coerced = true;
            }
            else if (const std::optional<double> number = parseNumericText(text))
            {
                const std::int64_t truncated =
                    static_cast<std::int64_t>(std::trunc(*number));
                if (const robloxenums::EnumMember* item = byValue(truncated))
                {
                    value = EnumValue{enumName, item->name, item->value};
                    coerced = true;
                }
                else
                    return raiseBareLuaError(state,
                        "Unable to assign property " + key + ". Invalid value "
                        + std::to_string(truncated) + " for enum " + enumName);
            }
            else
            {
                return raiseBareLuaError(state,
                    "Unable to assign property " + key + ". Invalid value \""
                    + text + "\" for enum " + enumName);
            }
        }
        else if (argType == LUA_TNUMBER)
        {
            const std::int64_t truncated =
                static_cast<std::int64_t>(std::trunc(lua_tonumber(state, 3)));
            if (const robloxenums::EnumMember* item = byValue(truncated))
            {
                value = EnumValue{enumName, item->name, item->value};
                coerced = true;
            }
            else
                return raiseBareLuaError(state,
                    "Unable to assign property " + key + ". Invalid value "
                    + std::to_string(truncated) + " for enum " + enumName);
        }
        else
        {
            return raiseBareLuaError(state,
                "Unable to assign property " + key
                + ". EnumItem, number, or string expected, got "
                + luaL_typename(state, 3));
        }
    }

    if (!coerced)
    {
        std::string error;
        if (!owner->readValue(state, 3, value, error))
            return raiseLuaError(state, "%s", error.c_str());
    }

    // MEASURED: assigning the wrong type to a datatype property RAISES on a
    // client -- frame.Size = "x" answers
    //     Unable to assign property Size. UDim2 expected, got string
    // with no position prefix. This host accepted it and stored the string,
    // which then made every later read of that property answer something no
    // client could produce.
    //
    // Only DATATYPE properties are enforced. Scalars stay lenient because a
    // client genuinely coerces there -- a number into an integer property and a
    // numeric string into a number both work.
    if (const Value* existing = box->value->property(key))
    {
        const std::size_t want = existing->index();
        // *** AN OPTIONAL DATATYPE PROPERTY ACCEPTS nil; A REQUIRED ONE DOES NOT.
        // *** Measured 2026-08-30 (probe NILASSIGN1) against a real client:
        //
        //   part.CustomPhysicalProperties = nil   ACCEPTED, reads back nil
        //   weld.Part0 = nil                      ACCEPTED
        //   part.Size / Position / Color = nil    Unable to assign property ...
        //   part.Name = nil                       Unable to assign property ...
        //
        // So nil-acceptance is PER PROPERTY, not a general rule -- blanket-allowing
        // it would let `part.Size = nil` through, which a client refuses. Only the
        // properties measured as optional are listed. This host refused
        // CustomPhysicalProperties once it held a value, so a part could be given
        // custom properties but never have them cleared; the comment beside its
        // default even claimed nil was accepted, which it was only while the
        // property was still unset.
        static constexpr std::array<std::string_view, 1> kClearable = {
            "CustomPhysicalProperties",
        };
        const bool clearable = std::find(kClearable.begin(), kClearable.end(), key)
                            != kClearable.end();
        const bool assigningNil = std::holds_alternative<std::monostate>(value);
        if (want >= kFirstDatatype && want != value.index()
            && !(clearable && assigningNil))
        {
            // *** CFrame IS NAMED "CoordinateFrame" IN THIS MESSAGE. *** The
            // legacy type name, not the one typeof() answers. Measured in the
            // same probe: "Unable to assign property CFrame. CoordinateFrame
            // expected, got nil". Only this message uses it.
            std::string wanted =
                std::holds_alternative<std::shared_ptr<const RecordValue>>(*existing)
                    && std::get<std::shared_ptr<const RecordValue>>(*existing)
                ? std::get<std::shared_ptr<const RecordValue>>(*existing)->typeName
                : std::string(kValueTypeNames[want]);
            if (wanted == "CFrame")
                wanted = "CoordinateFrame";
            return raiseBareLuaError(state,
                "Unable to assign property " + key + ". " + wanted + " expected, got "
                + luaL_typename(state, 3));
        }
    }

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

// (instance, memberName) -> boundCallback, isCallbackMember
//
// Two results, because nil alone is ambiguous: a callback member with nothing
// bound and a member that is not a callback at all both have no value, and only
// the first should answer nil rather than fall back to a field read that RAISES.
// Never raises itself -- an executor query about an unbound member is a
// question, not an error.
int Environment::Impl::lCallbackLookup(lua_State* state)
{
    Impl* owner = upvalueOwner(state, 1);
    if (!owner)
    {
        lua_pushnil(state);
        lua_pushboolean(state, 0);
        return 2;
    }
    ActiveStateScope scope(owner, state);
    InstanceBox* self = testBox<InstanceBox>(state, 1, kInstanceMeta);
    const char* member = lua_tostring(state, 2);
    if (!self || !self->value || !member
        || !isCallbackMember(self->value->className(), member))
    {
        lua_pushnil(state);
        lua_pushboolean(state, 0);
        return 2;
    }
    if (const auto found =
            owner->callbackRefs.find(std::to_string(self->value->id()) + ":" + member);
        found != owner->callbackRefs.end())
        lua_getref(state, found->second);
    else
        lua_pushnil(state);
    lua_pushboolean(state, 1);
    return 2;
}

int Environment::Impl::lInstanceMethod(lua_State* state)
{
    Impl* owner = upvalueOwner(state, 1);
    if (!owner)
        return raiseLuaError(state, "Roblox environment is unavailable");
    ActiveStateScope scope(owner, state);
    const char* method = lua_tostring(state, lua_upvalueindex(2));

    // Roblox has one canonical message for a member function reached without
    // a receiver -- Instance.Method() rather than instance:Method() -- and it
    // does not vary with the method or with what was passed instead. This host
    // answered a Luau argument error, which names the argument position and the
    // offending type and so reads nothing like a client: a build that calls
    // functions wrongly and reads the text back tells them apart in one call.
    // The same wording is already used for Secret and Random members.
    if (InstanceBox* self = testBox<InstanceBox>(state, 1, kInstanceMeta);
        !self || !self->value)
        return raiseBareLuaError(state,
            std::string("Expected ':' not '.' calling member function ")
            + std::string(method ? method : ""));
    return owner->dispatchInstanceMethod(state, method ? method : "");
}

int Environment::Impl::lInstanceToString(lua_State* state)
{
    InstanceBox* box = requireInstanceBox(state, 1);
    lua_pushlstring(state, box->value->name().data(), box->value->name().size());
    return 1;
}

// Two signals are the same signal when they name the same event on the same
// instance. Reading a property hands back a fresh wrapper every time -- which is
// what a real client does, so rawequal is false -- but == must still hold, or
// `game.Changed == game.Changed` is false and a signal is not even equal to
// itself. Table-key lookup follows raw identity and stays per-wrapper, which
// also matches Roblox.
int Environment::Impl::lSignalEqual(lua_State* state)
{
    SignalBox* left = testBox<SignalBox>(state, 1, kSignalMeta);
    SignalBox* right = testBox<SignalBox>(state, 2, kSignalMeta);
    const bool equal = left && right && left->owner == right->owner
        && left->name == right->name
        && !left->instance.owner_before(right->instance)
        && !right->instance.owner_before(left->instance);
    lua_pushboolean(state, equal);
    return 1;
}

// The same for connections: one underlying connection, however many wrappers.
int Environment::Impl::lConnectionEqual(lua_State* state)
{
    ConnectionBox* left = testBox<ConnectionBox>(state, 1, kConnectionMeta);
    ConnectionBox* right = testBox<ConnectionBox>(state, 2, kConnectionMeta);
    const bool equal = left && right && left->owner == right->owner
        && left->connection == right->connection;
    lua_pushboolean(state, equal);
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

namespace
{
// Defined further down, next to the record datatype implementation. All the
// unnamed-namespace blocks in this file are the same namespace, so declaring it
// here is enough.
const Value* recordField(const RecordBox& box, std::string_view name);
EnumValue enumItem(std::string_view enumName, std::string_view itemName);

// A Path2D is a chain of cubic Bezier segments: each pair of adjacent control
// points forms one segment, with the left point's right tangent and the right
// point's left tangent as the intermediate handles. Tangents are offsets from
// their own point, which is why they are added rather than used directly.
UDim2 addUDim2(const UDim2& a, const UDim2& b)
{
    return UDim2{{a.x.scale + b.x.scale, a.x.offset + b.x.offset},
                 {a.y.scale + b.y.scale, a.y.offset + b.y.offset}};
}

UDim2 lerpUDim2(const UDim2& a, const UDim2& b, double t)
{
    const auto mix = [t](double from, double to) { return from + (to - from) * t; };
    return UDim2{
        {mix(a.x.scale, b.x.scale), static_cast<std::int32_t>(mix(a.x.offset, b.x.offset))},
        {mix(a.y.scale, b.y.scale), static_cast<std::int32_t>(mix(a.y.offset, b.y.offset))}};
}

// Path2D is measured in the parent rectangle's pixels, not in UDim2 space: a
// control point resolves to scale * parentSize + offset before any curve maths
// happens. Treating scale and offset as interchangeable numbers -- adding them
// together, as this host used to -- gives a curve that has no relationship to
// the one Roblox draws, and makes every answer independent of the parent, which
// is measurably not how Roblox behaves.
// A resolved GUI position is a float32, and the rounding is observable.
//
// Six COLLINEAR control points at scale k/5 in a 173x293 frame make a perfectly
// straight path whose tangent is analytically constant, and a client returns FOUR
// DISTINCT tangents across it, spanning 4 ulp. That is not accumulation error in
// the walk: it is exactly the five segments' float32 endpoint differences.
// Resolving k/5 to pixels and rounding gives
//     0, 34.600002288818359, 69.200004577636719, 103.80000305175781,
//     138.40000915527344, 173
// whose consecutive differences are 34.600002288818359 (twice), 34.599998474121094,
// 34.600006103515625 and 34.599990844726562 -- the same four values a client
// returns, in both components. Without this rounding every segment answers the
// same 34.599998474121094 and the structure disappears.
Point2 resolveUDim2(const UDim2& value, const Point2& parent)
{
    const auto round = [](double v) { return static_cast<double>(static_cast<float>(v)); };
    // EXPERIMENT (fu153): round the scale*size PRODUCT and the OFFSET separately
    // before adding, instead of rounding the sum once.
    return Point2{round(round(value.x.scale * parent.x) + round(static_cast<double>(value.x.offset))),
                  round(round(value.y.scale * parent.y) + round(static_cast<double>(value.y.offset)))};
}

// One Bezier segment in parent pixels.
//
// The degree follows the tangent handles here: a zero handle is treated as
// absent and the segment drops a degree, rather than as a handle sitting on its
// own point.
//
// WHAT IS MEASURED is that this rule reproduces a client and the coincident-
// handle one does not: with both handles zero the tangent is p3-p0, where
// coincident handles would report 1.5*(p3-p0), and a straight path's length
// comes out exact rather than 1.65% high. Per-segment lengths on the sample's
// path agree with a client bit for bit on exactly the two segments that carry a
// zero handle.
//
// WHAT IS NOT ESTABLISHED is that degree reduction is the mechanism. It is the
// leading explanation and nothing measured contradicts it, but agreement on
// these cases does not exclude some other rule that happens to coincide on
// them -- three plausible alternatives have been tried and all three miss, which
// is not the same as having enumerated them. Treat it as a fitted rule.
struct CurveSegment
{
    Point2 p0, p1, p2, p3;
    int degree = 3; // 1 linear, 2 quadratic (p1 is the single handle), 3 cubic
};

// Roblox's own length for one piece, read from RobloxStudioBeta.exe.
// GetLength (rva 0x51277f0) caches at `this+0x174` behind a -1.0 sentinel and
// defers to 0x51275f0, which walks the 52-byte entries and, for each curved one,
// calls 0x5125c60 with the interval [0,1]. That function is:
//
//     m  = (a + b) * 0.5
//     Pm = ((c3*m + c2)*m + c1)*m          -- power basis, NO c0
//     d1 = |Pm - Pa| ,  d2 = |Pb - Pm|
//     if ((double)(d1 + d2) > (double)chord + 1e-5)   -- the compare is in DOUBLE
//         return rec(a,m,Pa,Pm,d1) + rec(m,b,Pm,Pb,d2)
//     return d1 + d2
//
// seeded with a = 0, b = 1, Pa = (0,0), Pb = c1+c2+c3, chord = |Pb - Pa|. The
// tolerance is the double 1e-05 at rva 0x93dd860; note the two chord sums are
// float32 but the COMPARISON is widened to double (cvtss2sd / comisd), which is
// not the same test as doing it in float.
//
// A piece whose c2 and c3 are both zero is a straight line and 0x51275f0 takes
// its chord directly without recursing.
static float robloxCurveLength(float c1x, float c1y, float c2x, float c2y,
                               float c3x, float c3y, float a, float b,
                               float pax, float pay, float pbx, float pby,
                               float chord, int depth)
{
    const float m = (a + b) * 0.5f;
    const float pmx = ((c3x * m + c2x) * m + c1x) * m;
    const float pmy = ((c3y * m + c2y) * m + c1y) * m;
    const float d1 = std::sqrt((pmx - pax) * (pmx - pax) + (pmy - pay) * (pmy - pay));
    const float d2 = std::sqrt((pbx - pmx) * (pbx - pmx) + (pby - pmy) * (pby - pmy));
    // Depth cap is ours, not Roblox's: the tolerance is absolute, so a pathological
    // piece could otherwise recurse until float32 stops resolving the midpoint.
    // 40 is far beyond anything the tolerance reaches on real geometry.
    if (depth < 40 &&
        static_cast<double>(d1 + d2) > static_cast<double>(chord) + 1e-5)
    {
        return robloxCurveLength(c1x, c1y, c2x, c2y, c3x, c3y, a, m,
                                 pax, pay, pmx, pmy, d1, depth + 1)
             + robloxCurveLength(c1x, c1y, c2x, c2y, c3x, c3y, m, b,
                                 pmx, pmy, pbx, pby, d2, depth + 1);
    }
    return d1 + d2;
}

static double robloxSegmentLength(const CurveSegment& seg)
{
    float c1x, c1y, c2x, c2y, c3x, c3y;
    const float p0x = static_cast<float>(seg.p0.x), p0y = static_cast<float>(seg.p0.y);
    const float p1x = static_cast<float>(seg.p1.x), p1y = static_cast<float>(seg.p1.y);
    const float p2x = static_cast<float>(seg.p2.x), p2y = static_cast<float>(seg.p2.y);
    const float p3x = static_cast<float>(seg.p3.x), p3y = static_cast<float>(seg.p3.y);
    if (seg.degree == 1)
    {
        c1x = p3x - p0x;              c1y = p3y - p0y;
        c2x = 0.0f; c2y = 0.0f;       c3x = 0.0f; c3y = 0.0f;
    }
    else if (seg.degree == 2)
    {
        c1x = 2.0f * (p1x - p0x);     c1y = 2.0f * (p1y - p0y);
        c2x = p0x - 2.0f * p1x + p3x; c2y = p0y - 2.0f * p1y + p3y;
        c3x = 0.0f; c3y = 0.0f;
    }
    else
    {
        // The SAME groupings bezierAtFloat32 uses, which were fitted against 66
        // bit-exact Roblox scalars: c3 as (p3-p0) + 3*(p1-p2) and c2 as
        // 3*(p0+p2) + (-6*p1). Roblox stores these coefficients as float32 in the
        // table, so the grouping that produced them is part of the answer --
        // writing c3 as -p0 + 3p1 - 3p2 + p3 instead is equal in exact arithmetic
        // and lands a different float32, which showed up as GetLength drifting on
        // 6 of the 10 P145 shapes.
        c1x = 3.0f * (p1x - p0x);                 c1y = 3.0f * (p1y - p0y);
        c2x = 3.0f * (p2x + p0x) - 6.0f * p1x;    c2y = 3.0f * (p2y + p0y) - 6.0f * p1y;
        c3x = (3.0f * (p1x - p2x) + p3x) - p0x;
        c3y = (3.0f * (p1y - p2y) + p3y) - p0y;
    }
    const float pbx = c1x + c2x + c3x;
    const float pby = c1y + c2y + c3y;
    const float chord = std::sqrt(pbx * pbx + pby * pby);
    if (c2x == 0.0f && c2y == 0.0f && c3x == 0.0f && c3y == 0.0f)
        return static_cast<double>(chord);
    return static_cast<double>(robloxCurveLength(c1x, c1y, c2x, c2y, c3x, c3y,
                                                 0.0f, 1.0f, 0.0f, 0.0f,
                                                 pbx, pby, chord, 0));
}

// Roblox does NOT invert a length function here. Read out of RobloxStudioBeta.exe:
// GetPositionOnCurveArcLength (rva 0x5127f20) looks the piece up in a table of
// 52-byte entries at `this+0x198`, each a CUBIC POLYNOMIAL IN POWER BASIS, and
// hands the remaining arc to rva 0x5129210, which is
//
//     classical RK4 on   dt/ds = 1 / |C'(t)|,   h = S/32,   32 steps
//
// with every operation in SINGLE precision. The tells in the disassembly are the
// literal 0.03125 multiplying S (that is h = S/32), `addss xmm9,xmm9` and
// `mulss ... 3.0` building 2*c2 and 3*c3 for the derivative, the 0.5 used to step
// to the midpoints, and movss/mulss/addss/divss/sqrtss throughout.
//
// Verified against the sample's four arc-length landings, whose exact parameters
// were recovered from a client (the two tangent answers invert in closed form):
//
//     u                  client local t     this        |err|
//     0.20000000298      0.600071372528     0.600071371  1.5e-09
//     0.25000000000      0.663412331948     0.663412392  6.0e-08
//     0.33333334327      0.753507459486     0.753507435  2.4e-08
//     0.50000000000      0.911113842114     0.911113858  1.6e-08
//
// RK2 over the same four totals 1.81e-01 and Euler 4.46e-01, so the order is not
// in question. Do not "improve" this to double precision or to an exact
// integrator: the sample packs the result into 4 bytes and every intermediate
// rounding is observable.
static double marchArcRK4(const CurveSegment& seg, double arc)
{
    // Bezier -> power basis, in float, matching what the table stores.
    float c1x, c1y, c2x, c2y, c3x, c3y;
    const float p0x = static_cast<float>(seg.p0.x), p0y = static_cast<float>(seg.p0.y);
    const float p1x = static_cast<float>(seg.p1.x), p1y = static_cast<float>(seg.p1.y);
    const float p2x = static_cast<float>(seg.p2.x), p2y = static_cast<float>(seg.p2.y);
    const float p3x = static_cast<float>(seg.p3.x), p3y = static_cast<float>(seg.p3.y);
    // *** A STRAIGHT PIECE IS NOT MARCHED AT ALL. *** Read out of the binary
    // (dispatcher RVA 0x5129f50, which GetPositionOnCurveArcLength calls): when a
    // piece is degenerate -- both handles zero, so the stored c1 is the ENDPOINT
    // rather than a coefficient -- a client takes the chord length and returns
    // arc/chord with a SINGLE divss. It only calls the RK4 march (0x5129070) for
    // the non-degenerate case.
    //
    // This host ran the full 32-step RK4 for straight pieces too. At constant
    // speed that converges to the same value mathematically but NOT in float32:
    // 32 divide-and-accumulate steps carry rounding one divide does not.
    if (seg.degree == 1)
    {
        const float dx = p3x - p0x, dy = p3y - p0y;
        const float chord = std::sqrt(dx * dx + dy * dy);
        if (!(chord > 0.0f))
            return 0.0;
        return static_cast<double>(static_cast<float>(arc) / chord);
    }
    else if (seg.degree == 2)
    {
        // the single handle is p1, and the segment runs p0 -> p1 -> p3
        c1x = 2.0f * (p1x - p0x);     c1y = 2.0f * (p1y - p0y);
        c2x = p0x - 2.0f * p1x + p3x; c2y = p0y - 2.0f * p1y + p3y;
        c3x = 0.0f; c3y = 0.0f;
    }
    else
    {
        // The SAME groupings bezierAtFloat32 uses, which were fitted against 66
        // bit-exact Roblox scalars: c3 as (p3-p0) + 3*(p1-p2) and c2 as
        // 3*(p0+p2) + (-6*p1). Roblox stores these coefficients as float32 in the
        // table, so the grouping that produced them is part of the answer --
        // writing c3 as -p0 + 3p1 - 3p2 + p3 instead is equal in exact arithmetic
        // and lands a different float32, which showed up as GetLength drifting on
        // 6 of the 10 P145 shapes.
        // Same coefficients the binary's builder writes (RVA 0x51252d1): c1
        // subtracts THEN scales, c3 associates as (3*(p1-p2) + p3) - p0.
        //
        // HONEST ABOUT WHAT THIS BOUGHT: it is count-NEUTRAL. On the RBX_69
        // corpus TOCa went 39 -> 40 divergent rows and POCa stayed at 42, but
        // the WORST error collapsed from 1240 ULP to 80 and POCa's from 21 to
        // 35 -- the extreme outliers go away, the row count does not. V15GT1 is
        // unchanged at 5/300. It is kept because the binary is ground truth for
        // how these coefficients are built and the query path now uses exactly
        // these, so having the march disagree would be an unforced
        // inconsistency; not because the corpus demanded it.
        //
        // ALSO HONEST: that the march reads the SAME coefficient struct is an
        // INFERENCE -- the builder writes one struct and the march's hoisted
        // 3*c3/2*c2 are already in registers before the loop body at 0x5129260,
        // so the load was not directly traced. If the arc-length residue is ever
        // chased, verifying that is the first thing to do.
        c1x = 3.0f * (p1x - p0x);                 c1y = 3.0f * (p1y - p0y);
        c2x = 3.0f * (p2x + p0x) - 6.0f * p1x;    c2y = 3.0f * (p2y + p0y) - 6.0f * p1y;
        c3x = (3.0f * (p1x - p2x) + p3x) - p0x;
        c3y = (3.0f * (p1y - p2y) + p3y) - p0y;
    }
    const float d2x = 2.0f * c2x, d2y = 2.0f * c2y;
    const float d3x = 3.0f * c3x, d3y = 3.0f * c3y;
    // `volatile` pins every intermediate to a separate rounding, matching the
    // binary's separate mulss/addss rather than letting MSVC contract them into
    // an FMA. HONESTLY: this was added on the FMA theory and MEASURED TO CHANGE
    // NOTHING on this toolchain -- the corpus score is identical with and without
    // it, so MSVC is evidently not contracting here. Kept only because it makes
    // the rounding explicit and cannot cost correctness; do not cite it as the
    // reason anything works.
    const auto speed = [&](float t) -> float {
        volatile float ax = d3x * t;  ax = ax + d2x;  ax = ax * t;  ax = ax + c1x;
        volatile float ay = d3y * t;  ay = ay + d2y;  ay = ay * t;  ay = ay + c1y;
        volatile float sx = ax * ax;
        volatile float sy = ay * ay;
        volatile float sum = sy + sx;
        return std::sqrt(static_cast<float>(sum));
    };
    const float h = static_cast<float>(arc) * 0.03125f;   // S / 32
    float t = 0.0f;
    for (int step = 0; step < 32; ++step)
    {
        const float s1 = speed(t);
        if (!(s1 > 0.0f))
            break;
        const float k1 = h / s1;
        const float s2 = speed(t + k1 * 0.5f);
        if (!(s2 > 0.0f))
            break;
        const float k2 = h / s2;
        const float s3 = speed(t + k2 * 0.5f);
        if (!(s3 > 0.0f))
            break;
        const float k3 = h / s3;
        const float s4 = speed(t + k3);
        if (!(s4 > 0.0f))
            break;
        const float k4 = h / s4;
        // The ORDER and the ROUNDING are taken from the disassembly, not chosen:
        //     addss xmm7, xmm15                 -> k3 + k2
        //     addss xmm7, xmm7                  -> 2*(k2+k3), NOT 2*k2 + 2*k3
        //     addss xmm7, [rsp+0xf0]            -> + k1
        //     addss xmm0, xmm7                  -> k4 + that
        //     mulss xmm0, 0.1666666716337204    -> MULTIPLY by 1/6, not divide by 6
        // Written the obvious way instead -- (k1 + 2*k2 + 2*k3 + k4)/6 -- two of
        // the sample's four scalars come out a few ULP off and its key is wrong.
        float acc = k3 + k2;
        acc = acc + acc;
        acc = acc + k1;
        acc = k4 + acc;
        t += acc * 0.1666666716337204f;
    }
    return static_cast<double>(t);
}

// Roblox stores and returns Path2D results as float32. Computing in double and
// handing back the extra digits is visible to a script: a position reads
// 0.082000000000000003 here where a client says 0.082000002264976501.
double asFloat32(double value)
{
    return static_cast<double>(static_cast<float>(value));
}

// A client evaluates this in float32 and a script can see the difference: the
// sample packs every result into 4 bytes, so a single ULP changes the bytes as
// surely as a gross error would. Rounding each term reproduces its arithmetic
// where a float64 evaluation does not.
Point2 bezierAt(const CurveSegment& seg, double t)
{
    const auto r = [](double v) { return static_cast<double>(static_cast<float>(v)); };
    // No `u = 1 - t` here any more: both the quadratic and the cubic below
    // moved to the power basis, which works from t directly, and the linear
    // case never used it.
    if (seg.degree == 1)
        return Point2{r(seg.p0.x + r((seg.p3.x - seg.p0.x) * t)),
                      r(seg.p0.y + r((seg.p3.y - seg.p0.y) * t))};
    if (seg.degree == 2)
    {
        // Power basis rounded PER STEP, the same rule as the cubic below.
        //
        // This scalar has been changed twice on conflicting evidence, so the
        // state of it is worth writing down rather than re-deriving:
        //
        //   GetPositionOnCurve(7/15).Y, sample path, t = 0.46666666865349
        //     per-step   0.19119435548782349  0x3e43c874
        //     one-round  0.19119434058666229  0x3e43c873
        //
        // TWO STUDIO RUNS DISAGREE ON WHICH A CLIENT ANSWERS. The RBX_31 capture
        // and a later direct re-measure both say 0x3e43c874; one run of a larger
        // probe says 0x3e43c873. Same geometry, same t literal, same probe
        // shape. Neither side is obviously the sloppy one, and both agree on
        // every other scalar including all five arc-length values.
        //
        // Per-step is chosen for three reasons, none of them a coin toss: it is
        // what two of the three measurements say; it is what the CUBIC is,
        // established at 132 of 132 on RBX_32; and it needs no second rounding
        // rule to exist. If the single run turns out to be the right one, this
        // lambda is the only thing that changes.
        const auto horner = [&r, t](double p0, double p1, double p2) {
            const double c2 = r(r(p0 + r(-2.0 * p1)) + p2);
            const double c1 = r(r(-2.0 * p0) + r(2.0 * p1));
            return r(r(r(r(c2 * t) + c1) * t) + p0);
        };
        return Point2{horner(seg.p0.x, seg.p1.x, seg.p3.x),
                      horner(seg.p0.y, seg.p1.y, seg.p3.y)};
    }
    // MEASURED: a client evaluates the cubic in the POWER BASIS by Horner,
    // not in the Bernstein basis. Both are exact at a dyadic parameter, which is
    // why the old form matched there and drifted one ULP elsewhere -- the
    // "dyadic" pattern was this, not the span mapping.
    //
    // NOT FULLY SOLVED, and the boundary is worth knowing before anyone digs
    // again. On the SAMPLE'S OWN PATH this reproduces a client exactly: all four
    // GetPositionOnCurve and all three GetTangentOnCurve, bit for bit. On a
    // SYNTHETIC offset-only path with two segments it reproduces every X and 8
    // of 12 Y, missing at t = 2/7, 7/15, 0.8 and 0.1 by one to four ULP.
    //
    // Those four were searched for, not shrugged at: 34 evaluation orders
    // (Bernstein, power and de Casteljau, each with several rounding and
    // summation schemes), 6 parameter mappings, and 19 uniform tessellation
    // densities on the theory that a client samples a rendered polyline. The
    // best of all of them is this one, at 20 of 24. Nothing reached 24.
    //
    // For that path both the geometry (integer offsets) and the parameter
    // (t x 2 is exact) are exact, so the difference is genuinely in the
    // evaluation and not upstream of it. The X curve there is nearly linear and
    // the Y curve is not, which is why only Y shows it.
    //
    // Fitted against RBX_32: six segment counts x eleven parameters, and the
    // power basis reproduces the client bit for bit on all 66 position scalars
    // where Bernstein manages 46 and de Casteljau 47. The rounding points below
    // are part of the result, not decoration -- accumulating at full precision
    // and rounding once lands one ULP out.
    const auto horner = [&r, t](double p0, double p1, double p2, double p3) {
        // c3 GROUPED AS (p3 - p0) + 3*(p1 - p2), not (-p0 + 3*p1) + (-3*p2 + p3).
        // Equal in exact arithmetic, NOT in float32, and this is the grouping a
        // client uses. Two independent things say so, both fitted against 66
        // bit-exact Roblox values rather than derived:
        //   * it reproduces the endpoint OVERSHOOT that ruled out every other
        //     candidate -- at u=1 on a path whose last control point is exactly 1
        //     this answers 1.0000001192092896, Roblox's value to the bit, where
        //     every convex form returns exactly 1;
        //   * the Y component of the RBX_69 two-point path goes 19/33 -> 33/33.
        // Applied to bezierAt only; the derivative keeps its own grouping until
        // there is data for it.
        // *** READ OUT OF THE STUDIO BINARY, not fitted. *** The coefficient
        // builder is at RVA 0x51252d1 (RobloxStudioBeta version-268c7d941ba34c1a),
        // found by the 3.0f/6.0f pair in the same code region as the arc-length
        // solver's RK4 constant, and it writes c0..c3 into a struct as:
        //     c0 = p0
        //     c1 = 3*(p1 - p0)                    subss then mulss
        //     c2 = 3*(p2 + p0) - 6*p1             addss, mulss, subss
        //     c3 = (3*(p1 - p2) + p3) - p0        subss, mulss, addss, subss
        // all float32 (ss), rounding at every step. Two of those differ from
        // what this host used to do and they are NOT equivalent in float32:
        //   c1 was (-3*p0) + (3*p1) -- scale then add, rather than subtract
        //     then scale;
        //   c3 was (p3-p0) + 3*(p1-p2) -- a different association of the same
        //     four terms.
        // c2 is unchanged in effect: the old form added -6*p1 where the binary
        // subtracts 6*p1, and negation is exact, so those are identical.
        const double c3 = r(r(r(3.0 * r(p1 - p2)) + p3) - p0);
        const double c2 = r(r(3.0 * r(p2 + p0)) - r(6.0 * p1));
        const double c1 = r(3.0 * r(p1 - p0));
        return r(r(r(r(r(r(c3 * t) + c2) * t) + c1) * t) + p0);
    };
    return Point2{horner(seg.p0.x, seg.p1.x, seg.p2.x, seg.p3.x),
                  horner(seg.p0.y, seg.p1.y, seg.p2.y, seg.p3.y)};
}

// The tangent a client reports, in the same power basis and with the same
// per-step rounding: 66 of 66 tangent scalars against RBX_32, where the
// Bernstein form manages 42.
//
// SEPARATE from bezierDerivativeAt below ON PURPOSE. That one stays at full
// precision because the arc-length quadrature integrates it, and feeding
// float32 noise to a subdivision loop is what once made this path report a
// curve longer than it is. Query rounds; measurement does not.
Point2 bezierDerivativeAt(const CurveSegment& seg, double t);

Point2 bezierDerivativeAtFloat32(const CurveSegment& seg, double t)
{
    const auto r = [](double v) { return static_cast<double>(static_cast<float>(v)); };
    // *** UNVERIFIED ASYMMETRY, AND NO CAPTURE CAN CURRENTLY SEE IT. ***
    //
    // Degree 1 and 2 compute the derivative EXACTLY and round ONCE; degree 3
    // below uses the power basis rounded PER STEP. bezierAtFloat32 -- the
    // POSITION -- uses per-step for both, and says so, so the two functions
    // disagree about the rule for the same segment.
    //
    // It is not cosmetic: on random quadratic control points the two rules give
    // different float32 answers on *** 50.3% of inputs ***, by up to 1.8e-04.
    //
    // It is unmeasured because every quadratic segment in the captures has
    // coordinates friendly enough that the rules agree. On the Luraph sample's
    // own quadratic segment they agree at all 2049 sampled t, and its three
    // measured GetTangentOnCurve rows are reproduced by BOTH -- so those rows
    // cannot decide it, which is why this is a note and not a change. Altering
    // it blind would move half of all quadratic tangents with no evidence.
    //
    // *** TO SETTLE IT: *** capture GetTangentOnCurve on a quadratic segment
    // (one control point with a zero tangent) whose handles are NOT round
    // numbers -- e.g. offsets like 3 and 7 against a 173-wide frame, so the
    // pixel coordinates carry a fraction. One row decides it.
    // *** SETTLED, from the Roblox binary rather than from a capture. *** The
    // arc-length solver at rva 0x5129210 evaluates the derivative as
    //
    //     ((3*c3)*t + 2*c2)*t + c1        -- power basis, rounded PER STEP
    //
    // building 2*c2 with `addss xmm9,xmm9` and 3*c3 with `mulss ... 3.0`. For a
    // degree-2 segment c3 is zero, so that is r(r(2*c2 * t) + c1) -- NOT the
    // exact derivative rounded once, which is what this branch used to do.
    //
    // The sample's own GetTangentOnCurveArcLength(0.5) decides it. At the
    // marched parameter t = 0.9111137986183167 on its quadratic segment:
    //     round once  8 - 74*t  in double   -> -59.422420501708984
    //     per step    r(-74*t) then + 8     -> -59.42242431640625   <- a client
    // The note above asked for a capture with non-round handles to settle this;
    // the binary answers it directly and the sample confirms it.
    if (seg.degree == 2)
    {
        const auto horner2 = [&r, t](double p0, double p1, double p3) {
            const double c1 = r(2.0 * r(p1 - p0));
            const double c2 = r(r(p0 - r(2.0 * p1)) + p3);
            const double d2 = r(c2 + c2);
            return r(r(d2 * t) + c1);
        };
        return Point2{horner2(seg.p0.x, seg.p1.x, seg.p3.x),
                      horner2(seg.p0.y, seg.p1.y, seg.p3.y)};
    }
    if (seg.degree != 3)
    {
        const Point2 exact = bezierDerivativeAt(seg, t);
        return Point2{r(exact.x), r(exact.y)};
    }
    const auto horner = [&r, t](double p0, double p1, double p2, double p3) {
        // Same regrouping as bezierAt: (p3 - p0) + 3*(p1 - p2). The derivative
        // shares the cubic's coefficients, so if the position needs this grouping
        // the tangent does too -- and RBX_69 has 33 Roblox TOC values per shape to
        // check it against rather than assume it.
        // *** READ OUT OF THE STUDIO BINARY, not fitted. *** The coefficient
        // builder is at RVA 0x51252d1 (RobloxStudioBeta version-268c7d941ba34c1a),
        // found by the 3.0f/6.0f pair in the same code region as the arc-length
        // solver's RK4 constant, and it writes c0..c3 into a struct as:
        //     c0 = p0
        //     c1 = 3*(p1 - p0)                    subss then mulss
        //     c2 = 3*(p2 + p0) - 6*p1             addss, mulss, subss
        //     c3 = (3*(p1 - p2) + p3) - p0        subss, mulss, addss, subss
        // all float32 (ss), rounding at every step. Two of those differ from
        // what this host used to do and they are NOT equivalent in float32:
        //   c1 was (-3*p0) + (3*p1) -- scale then add, rather than subtract
        //     then scale;
        //   c3 was (p3-p0) + 3*(p1-p2) -- a different association of the same
        //     four terms.
        // c2 is unchanged in effect: the old form added -6*p1 where the binary
        // subtracts 6*p1, and negation is exact, so those are identical.
        const double c3 = r(r(r(3.0 * r(p1 - p2)) + p3) - p0);
        const double c2 = r(r(3.0 * r(p2 + p0)) - r(6.0 * p1));
        const double c1 = r(3.0 * r(p1 - p0));
        // *** SOLVED FROM THE STUDIO BINARY, 2026-08-29. ***
        // This was the last unexplained thing in Path2D and fitting could not
        // close it, so the route is worth keeping.
        //
        // Two REAL client corpora disagreed about the cubic derivative --
        // V15GT1 (26 curves) preferred (3*c3)*t, RBX_69 (4 shapes) preferred
        // 3*(c3*t) -- and every explanation for the disagreement was measured
        // and killed: not edit-vs-Play (EDITVAL1 matched Play-mode GT_126 12/12
        // bit-exact), not a stale capture (RBX_69 re-captured today is
        // BYTE-IDENTICAL to the 2026-08-25 file), not the frame size or the
        // scale round trip (POW2FRAME ran one shape on 173x293, 256x256 and
        // 512x512 and the position was exact on all three), not the shape of
        // the evaluation, not the rounding depth. Twenty forms, none fitting
        // both corpora. A DERIVSEP1 sweep then showed the client sitting
        // strictly BETWEEN the two candidates, and an empirical single-rounding
        // form (3*c3*t) fitted all four corpora better than either -- and was
        // still wrong.
        //
        // It was wrong because NONE of those forms scales t. Reading the actual
        // code settled in minutes what fitting could not settle at all, and the
        // rule that follows is: when a numeric form resists four corpora, stop
        // permuting and go read the binary.
        //
        // *** READ OUT OF THE BINARY: the 3 multiplies t, not c3. ***
        // Evaluator at RVA 0x512591a, the cubic arm of the same routine whose
        // linear arm is at 0x51258de (it branches on the degree tag the builder
        // writes at [struct+0x20]):
        //     mulss xmm0, 3.0      ; xmm0 = 3*t          <-- t is scaled, not c3
        //     mulss xmm5, xmm0     ; c3 * (3*t)
        //     addss xmm1, xmm1     ; 2*c2  (doubling, exact)
        //     addss xmm1, xmm5     ; 2*c2 + c3*(3*t)
        //     mulss xmm1, xmm9     ; * t
        //     addss xmm1, xmm6     ; + c1
        // so d = ((2*c2 + c3*(3*t)) * t) + c1, float32 throughout.
        //
        // This is why fitting could not settle it. Both candidates that the two
        // client corpora seemed to argue for -- 3*(c3*t) and (3*c3)*t -- scale
        // c3 or the product; NEITHER scales t, so neither was ever going to be
        // right, and each was merely the better approximation on one corpus.
        // An empirical single-rounding form (3*c3*t) fitted all four corpora
        // better still and was also wrong, for the same reason.
        const double scaledT = r(3.0 * t);
        return r(r(r(r(2.0 * c2) + r(c3 * scaledT)) * t) + c1);
    };
    return Point2{horner(seg.p0.x, seg.p1.x, seg.p2.x, seg.p3.x),
                  horner(seg.p0.y, seg.p1.y, seg.p2.y, seg.p3.y)};
}

// The same curve without the per-term rounding.
//
// The rounding above belongs to the QUERY path, where a client's own float32
// arithmetic is what has to be reproduced. It must not be used to measure the
// curve: subdivision drives spans down until the midpoint's offset from the
// chord is smaller than a float32 can represent, at which point the offset is
// pure quantisation noise, never falls under the threshold, and recurses to the
// depth cap -- and summing a million noisy chords reports a curve LONGER than it
// is, which no polyline can be.
Point2 bezierAtExact(const CurveSegment& seg, double t)
{
    const double u = 1.0 - t;
    if (seg.degree == 1)
        return Point2{seg.p0.x + (seg.p3.x - seg.p0.x) * t,
                      seg.p0.y + (seg.p3.y - seg.p0.y) * t};
    if (seg.degree == 2)
    {
        const double a = u * u, b = 2.0 * u * t, c = t * t;
        return Point2{a * seg.p0.x + b * seg.p1.x + c * seg.p3.x,
                      a * seg.p0.y + b * seg.p1.y + c * seg.p3.y};
    }
    const double a = u * u * u, b = 3.0 * u * u * t;
    const double c = 3.0 * u * t * t, d = t * t * t;
    return Point2{a * seg.p0.x + b * seg.p1.x + c * seg.p2.x + d * seg.p3.x,
                  a * seg.p0.y + b * seg.p1.y + c * seg.p2.y + d * seg.p3.y};
}

// The true derivative for the segment's own degree.
// Rounded per term for the same reason bezierAt is: the result is packed into
// four bytes, so the arithmetic has to round where a client's rounds.
Point2 bezierDerivativeAt(const CurveSegment& seg, double t)
{
    // Accumulated at full precision and rounded once at the end. Rounding every
    // term instead lands one ULP out in each component -- measured against the
    // bytes the sample packs.
    const double u = 1.0 - t;
    if (seg.degree == 1)
        return Point2{seg.p3.x - seg.p0.x, seg.p3.y - seg.p0.y};
    if (seg.degree == 2)
        return Point2{2.0 * u * (seg.p1.x - seg.p0.x) + 2.0 * t * (seg.p3.x - seg.p1.x),
                      2.0 * u * (seg.p1.y - seg.p0.y) + 2.0 * t * (seg.p3.y - seg.p1.y)};
    const double a = 3.0 * u * u, b = 6.0 * u * t, c = 3.0 * t * t;
    return Point2{a * (seg.p1.x - seg.p0.x) + b * (seg.p2.x - seg.p1.x) + c * (seg.p3.x - seg.p2.x),
                  a * (seg.p1.y - seg.p0.y) + b * (seg.p2.y - seg.p1.y) + c * (seg.p3.y - seg.p2.y)};
}
} // namespace

// AbsoluteSize is Size resolved against the parent's own AbsoluteSize, all the
// way up to the screen. A GuiObject whose parent is not itself a GuiObject --
// one directly under a ScreenGui -- resolves its scale against the viewport.
Point2 Environment::Impl::guiAbsoluteSize(const Instance* instance) const
{
    // The emulator draws nothing, so there is no real viewport to ask. A client
    // answers its window: 1920x1080 is a 1080p client's ScreenGui. A SERVER has
    // no window and answers 800x600 -- measured in a Studio server Script
    // (probe LPHP2, 2026-10-17): an unparented ScreenGui's AbsoluteSize is
    // 800, 600 there. (Luraph v15.1 reads it; switching the server to 800x600
    // did NOT change that sample's RC4 key -- tested 2026-10-18 -- so this is a
    // parity fix, not the v15.1 decrypt fix.) Only a Size with a scale
    // component sees the difference; the offset half is exact either way.
    const bool onClient = config.clientContext || config.executor;
    const double kViewportWidth = onClient ? 1920.0 : 800.0;
    const double kViewportHeight = onClient ? 1080.0 : 600.0;
    if (!instance || !DataModel::isGuiBase2d(instance->className()))
        return Point2{kViewportWidth, kViewportHeight};

    Point2 parent{kViewportWidth, kViewportHeight};
    const std::shared_ptr<Instance> owner = instance->parent();
    if (owner && DataModel::isGuiBase2d(owner->className()))
        parent = guiAbsoluteSize(owner.get());

    const Value* size = instance->property("Size");
    const UDim2* value = size ? std::get_if<UDim2>(size) : nullptr;
    if (!value)
        return parent;
    return resolveUDim2(*value, parent);
}

Point2 Environment::Impl::path2dParentSize(const std::shared_ptr<Instance>& self) const
{
    const std::shared_ptr<Instance> owner = self ? self->parent() : nullptr;
    if (!owner || !DataModel::isGuiObject(owner->className()))
        return Point2{0.0, 0.0}; // unparented: no rectangle, so no area
    return guiAbsoluteSize(owner.get());
}

int Environment::Impl::dispatchFloatCurveMethod(
    lua_State* state, const std::shared_ptr<Instance>& self, std::string_view method)
{
    // -1 means "not a FloatCurve method", so the normal dispatch continues.
    static const std::unordered_set<std::string_view> owned = {
        "SetKeys", "GetKeys", "GetKeyAtIndex", "GetValueAtTime",
        "InsertKey", "RemoveKeyAtIndex"};
    if (owned.count(method) == 0)
        return -1;

    std::vector<FloatCurveKeyData>& keys = floatCurveKeys[self.get()];

    const auto readKey = [&](int index) {
        RecordBox* record = testRecordBox(state, index);
        if (!record || record->typeName != "FloatCurveKey")
        {
            raiseLuaError(state, "Unable to cast %s to FloatCurveKey",
                          luaL_typename(state, index));
            return FloatCurveKeyData{};
        }
        const auto number = [&](const char* name) {
            const Value* value = recordField(*record, name);
            const double* found = value ? std::get_if<double>(value) : nullptr;
            return found ? *found : 0.0;
        };
        const Value* mode = recordField(*record, "Interpolation");
        const EnumValue* item = mode ? std::get_if<EnumValue>(mode) : nullptr;
        return FloatCurveKeyData{number("Time"), number("Value"),
            item ? *item : enumItem("KeyInterpolationMode", "Linear"),
            number("LeftTangent"), number("RightTangent")};
    };

    const auto pushKey = [&](const FloatCurveKeyData& key) {
        pushRecord(state, "FloatCurveKey", {
            {"Time", key.time},
            {"Value", key.value},
            {"Interpolation", key.interpolation},
            {"LeftTangent", key.leftTangent},
            {"RightTangent", key.rightTangent},
        });
    };

    // Length is read back as an ordinary property, so it is kept in step here.
    const auto publishLength = [&]() {
        self->setProperty("Length", static_cast<double>(keys.size()));
    };
    const auto byTime = [](const FloatCurveKeyData& a, const FloatCurveKeyData& b) {
        return a.time < b.time;
    };

    if (method == "SetKeys")
    {
        luaL_checktype(state, 2, LUA_TTABLE);
        std::vector<FloatCurveKeyData> replacement;
        const int count = static_cast<int>(lua_objlen(state, 2));
        for (int index = 1; index <= count; ++index)
        {
            lua_rawgeti(state, 2, index);
            replacement.push_back(readKey(lua_gettop(state)));
            lua_pop(state, 1);
        }
        // A client keeps them in time order however they arrive.
        std::stable_sort(replacement.begin(), replacement.end(), byTime);
        keys = std::move(replacement);
        publishLength();
        lua_pushinteger(state, static_cast<int>(keys.size()));
        return 1;
    }

    if (method == "GetKeys")
    {
        lua_createtable(state, static_cast<int>(keys.size()), 0);
        for (std::size_t index = 0; index < keys.size(); ++index)
        {
            pushKey(keys[index]);
            lua_rawseti(state, -2, static_cast<int>(index) + 1);
        }
        return 1;
    }

    if (method == "GetKeyAtIndex")
    {
        const int index = static_cast<int>(luaL_checkinteger(state, 2));
        if (index < 1 || static_cast<std::size_t>(index) > keys.size())
        {
            lua_pushnil(state);
            return 1;
        }
        pushKey(keys[static_cast<std::size_t>(index) - 1]);
        return 1;
    }

    if (method == "InsertKey")
    {
        const FloatCurveKeyData key = readKey(2);
        const auto at = std::upper_bound(keys.begin(), keys.end(), key, byTime);
        const int index = static_cast<int>(at - keys.begin()) + 1;
        keys.insert(at, key);
        publishLength();
        lua_pushinteger(state, index);
        return 1;
    }

    if (method == "RemoveKeyAtIndex")
    {
        const int first = static_cast<int>(luaL_checkinteger(state, 2));
        const int wanted = lua_isnoneornil(state, 3)
            ? 1 : static_cast<int>(luaL_checkinteger(state, 3));
        if (first < 1 || wanted <= 0 || static_cast<std::size_t>(first) > keys.size())
        {
            lua_pushinteger(state, 0);
            return 1;
        }
        const std::size_t start = static_cast<std::size_t>(first) - 1;
        const std::size_t removed =
            std::min(static_cast<std::size_t>(wanted), keys.size() - start);
        keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(start),
                   keys.begin() + static_cast<std::ptrdiff_t>(start + removed));
        publishLength();
        lua_pushinteger(state, static_cast<int>(removed));
        return 1;
    }

    // GetValueAtTime. Outside the span the keys cover there is nothing to
    // sample and a client answers nil, which is why the return is optional.
    const double when = luaL_checknumber(state, 2);
    if (keys.empty() || when < keys.front().time || when > keys.back().time)
    {
        lua_pushnil(state);
        return 1;
    }
    std::size_t index = 0;
    while (index + 1 < keys.size() && keys[index + 1].time <= when)
        ++index;
    if (index + 1 >= keys.size())
    {
        lua_pushnumber(state, keys.back().value);
        return 1;
    }
    const FloatCurveKeyData& left = keys[index];
    const FloatCurveKeyData& right = keys[index + 1];
    const double span = right.time - left.time;
    const double at = span > 0.0 ? (when - left.time) / span : 0.0;
    if (left.interpolation.itemName == "Constant")
    {
        lua_pushnumber(state, left.value);
        return 1;
    }
    if (left.interpolation.itemName == "Cubic")
    {
        // Hermite, with the tangents either side of the span.
        const double t2 = at * at;
        const double t3 = t2 * at;
        const double h00 = 2.0 * t3 - 3.0 * t2 + 1.0;
        const double h10 = t3 - 2.0 * t2 + at;
        const double h01 = -2.0 * t3 + 3.0 * t2;
        const double h11 = t3 - t2;
        lua_pushnumber(state, h00 * left.value + h10 * span * left.rightTangent
                            + h01 * right.value + h11 * span * right.leftTangent);
        return 1;
    }
    lua_pushnumber(state, left.value + (right.value - left.value) * at);
    return 1;
}

int Environment::Impl::dispatchPath2DMethod(
    lua_State* state, const std::shared_ptr<Instance>& self, std::string_view method)
{
    // -1 means "not a Path2D method", so the normal dispatch continues.
    static const std::unordered_set<std::string_view> owned = {
        "SetControlPoints", "GetControlPoints", "GetControlPoint", "GetMaxControlPoints",
        "UpdateControlPoint", "InsertControlPoint", "RemoveControlPoint",
        "GetPositionOnCurve", "GetPositionOnCurveArcLength",
        "GetTangentOnCurve", "GetTangentOnCurveArcLength", "GetLength", "GetBoundingRect",
        "GetSegmentCount"};
    if (owned.count(method) == 0)
        return -1;

    // *** A Path2D WITH NO GuiBase2d ANCESTOR IS REFUSED, NOT ANSWERED. ***
    //
    // Every one of these methods resolves control points against the parent
    // rectangle's pixels, so without a parent there is no rectangle and no
    // meaningful answer. This host used to answer anyway -- SetControlPoints
    // and GetTangentOnCurve(0.5) both succeeded on an orphan and returned
    // {52, 134} -- while Studio warns "Attempting to use Path2D with invalid
    // parent" and yields nothing usable.
    //
    // BEING TOO PERMISSIVE IS THE DANGEROUS DIRECTION. A host that is too
    // STRICT raises something a script can catch and compare, and an error-text
    // audit finds it. A host that invents a plausible number where a client
    // refuses produces a divergence that nothing errors on and no environment
    // instrument can see. That is why this is a refusal rather than a silent
    // best guess.
    //
    // Path2D is ITSELF a GuiBase2d, so this looks at ancestors only.
    {
        bool valid = false;
        for (std::shared_ptr<Instance> ancestor = self->parent(); ancestor;
             ancestor = ancestor->parent())
        {
            if (DataModel::isGuiBase2d(ancestor->className())) { valid = true; break; }
        }
        if (!valid)
        {
            std::fputs("[Roblox warning] Attempting to use Path2D with invalid parent\n", stderr);
            lua_pushnil(state);
            return 1;
        }
    }

    std::vector<Path2DPoint>& points = path2dPoints[self.get()];

    const auto readControlPoint = [&](int index) {
        RecordBox* record = testRecordBox(state, index);
        if (!record || record->typeName != "Path2DControlPoint")
        {
            // Not luaL_typeerror: for an element inside the array there is no
            // call argument at that position, so it would cite an argument
            // number the caller never passed. Roblox reports a cast failure.
            raiseLuaError(state, "Unable to cast %s to Path2DControlPoint",
                          luaL_typename(state, index));
            return Path2DPoint{};
        }
        const auto field = [&](const char* name) {
            const Value* value = recordField(*record, name);
            const UDim2* dimension = value ? std::get_if<UDim2>(value) : nullptr;
            return dimension ? *dimension : UDim2{};
        };
        return Path2DPoint{field("Position"), field("LeftTangent"), field("RightTangent")};
    };

    const auto pushControlPoint = [&](const Path2DPoint& point) {
        pushRecord(state, "Path2DControlPoint", {
            {"Position", point.position},
            {"LeftTangent", point.leftTangent},
            {"RightTangent", point.rightTangent},
        });
    };

    if (method == "SetControlPoints")
    {
        luaL_checktype(state, 2, LUA_TTABLE);
        std::vector<Path2DPoint> replacement;
        const int count = lua_objlen(state, 2);
        replacement.reserve(static_cast<std::size_t>(count));
        for (int index = 1; index <= count; ++index)
        {
            lua_rawgeti(state, 2, index);
            replacement.push_back(readControlPoint(lua_gettop(state)));
            lua_pop(state, 1);
        }
        points = std::move(replacement);
        fireSignal(self, "ControlPointChanged");
        return 0;
    }

    if (method == "GetControlPoints")
    {
        lua_createtable(state, static_cast<int>(points.size()), 0);
        int index = 1;
        for (const Path2DPoint& point : points)
        {
            pushControlPoint(point);
            lua_rawseti(state, -2, index++);
        }
        return 1;
    }

    if (method == "GetControlPoint")
    {
        const lua_Integer index = luaL_checkinteger(state, 2);
        if (index < 1 || static_cast<std::size_t>(index) > points.size())
            return raiseLuaError(state, "index out of range");
        pushControlPoint(points[static_cast<std::size_t>(index) - 1]);
        return 1;
    }

    if (method == "GetSegmentCount")
    {
        // The member exists on a client but is gated: saying it is not a valid
        // member is itself the tell, so this reports the capability error.
        // BARE: a client's capability errors carry NO "chunk:line:" prefix, and
        // these samples harvest error strings as fingerprint material, so a prefix
        // Roblox omits is itself a mismatch. Measured on all three of the methods
        // modelled here -- GetSegmentCount (RobloxScript), IsEdit and GetJobsInfo
        // (Plugin) -- so it is the capability family, not one method.
        return raiseBareLuaError(state,
            "The current thread cannot call 'GetSegmentCount' (lacking capability RobloxScript)");
    }

    if (method == "GetMaxControlPoints")
    {
        // Measured against a live client.
        lua_pushinteger(state, 100);
        return 1;
    }

    if (method == "UpdateControlPoint")
    {
        const lua_Integer index = luaL_checkinteger(state, 2);
        if (index < 1 || static_cast<std::size_t>(index) > points.size())
            return raiseLuaError(state, "index out of range");
        points[static_cast<std::size_t>(index) - 1] = readControlPoint(3);
        fireSignal(self, "ControlPointChanged");
        return 0;
    }

    if (method == "InsertControlPoint")
    {
        const lua_Integer index = luaL_checkinteger(state, 2);
        if (index < 1 || static_cast<std::size_t>(index) > points.size() + 1)
            return raiseLuaError(state, "index out of range");
        points.insert(points.begin() + (static_cast<std::ptrdiff_t>(index) - 1), readControlPoint(3));
        fireSignal(self, "ControlPointChanged");
        return 0;
    }

    if (method == "RemoveControlPoint")
    {
        const lua_Integer index = luaL_checkinteger(state, 2);
        if (index < 1 || static_cast<std::size_t>(index) > points.size())
            return raiseLuaError(state, "index out of range");
        points.erase(points.begin() + (static_cast<std::ptrdiff_t>(index) - 1));
        fireSignal(self, "ControlPointChanged");
        return 0;
    }

    // *** SUBSTITUTION HOOK for the Path2D queries (--path2d-substitute). ***
    //
    // A Luraph v15 sample cannot be instrumented from Lua: its runtime checks
    // that Instance.new is the original C function via debug.info, and a Lua
    // closure cannot fake "[C]", line -1 or the name. All five v15 samples carry
    // it. So feeding a query a client's recorded answer has to happen here.
    //
    // The question it exists to answer is narrow: if the arc-length family
    // returns a client's values, does the sample get further? That is worth
    // knowing BEFORE the arc-length parameter map is solved, because it says
    // whether the map is the whole remaining blocker or merely one of several.
    //
    // Off unless the flag is given, and it never fabricates: only queries listed
    // in the file are substituted, and every other call computes as before.
    if (vmCaptureHasPath2DSubstitutions())
    {
        const bool hasArgument = lua_isnumber(state, 2) != 0;
        const double argument = hasArgument ? lua_tonumber(state, 2) : 0.0;
        const std::string key =
            vmCapturePath2DKey(method, hasArgument ? &argument : nullptr);
        if (const std::vector<double>* replacement = vmCapturePath2DSubstitution(key))
        {
            if (method == "GetLength" && replacement->size() >= 1)
            {
                lua_pushnumber(state, (*replacement)[0]);
                return 1;
            }
            if ((method == "GetPositionOnCurve" || method == "GetPositionOnCurveArcLength")
                && replacement->size() >= 2)
            {
                // A position comes back as the parent-rectangle FRACTION, which is
                // what the capture records, so the pair is used as the two scales.
                pushValue(state, UDim2{{(*replacement)[0], 0}, {(*replacement)[1], 0}});
                return 1;
            }
            if ((method == "GetTangentOnCurve" || method == "GetTangentOnCurveArcLength")
                && replacement->size() >= 2)
            {
                pushValue(state, Vector2{(*replacement)[0], (*replacement)[1]});
                return 1;
            }
        }
    }
    // Curve queries do not report a Luau argument error. A client says
    // "Argument 1 missing or nil" for a missing one and "Unable to cast string
    // to float" for a wrong type -- note it counts the argument WITHOUT self.
    const auto readCurveParameter = [&](lua_State* target, int index) -> double {
        // BARE, both of them: a client emits no "chunk:line:" prefix here either.
        // Measured on the sample's own probe -- "Argument 1 missing or nil" and
        // "Unable to cast string to float", neither prefixed. Same family as the
        // capability errors and the Path2D zero-segment message.
        if (lua_isnoneornil(target, index))
            raiseBareLuaError(target, "Argument 1 missing or nil");
        if (!lua_isnumber(target, index))
            raiseBareLuaError(target, "Unable to cast "
                + std::string(luaL_typename(target, index)) + " to float");
        return lua_tonumber(target, index);
    };

    // The remaining calls evaluate the curve, in the parent rectangle's pixels.
    //
    // Roblox resolves every control point against the parent GuiObject's
    // AbsoluteSize before doing any curve maths, and reports positions back as a
    // fraction of that rectangle. A host that works in raw UDim2 numbers -- and
    // this one did, adding scale to offset as though they were the same unit --
    // produces a curve unrelated to the drawn one and, worse, gives the same
    // answer whatever the parent is. Measured against a real client, every one
    // of the values a Luraph v15 sample harvests differed.
    const Point2 parentSize = path2dParentSize(self);
    const bool zeroArea = !(parentSize.x > 0.0) || !(parentSize.y > 0.0);

    std::vector<CurveSegment> segments;
    if (points.size() >= 2)
    {
        // Closed adds the segment from the last control point back to the
        // first, which is why setting it changes GetLength on a client.
        bool closed = false;
        if (const Value* value = self->property("Closed"))
            if (const bool* flag = std::get_if<bool>(value))
                closed = *flag;
        const std::size_t spanCount = closed ? points.size() : points.size() - 1;
        segments.reserve(spanCount);
        for (std::size_t index = 0; index < spanCount; ++index)
        {
            const Path2DPoint& from = points[index];
            const Path2DPoint& to = points[(index + 1) % points.size()];
            const auto isZero = [](const UDim2& value) {
                return value.x.scale == 0.0 && value.x.offset == 0
                    && value.y.scale == 0.0 && value.y.offset == 0;
            };
            const bool noRight = isZero(from.rightTangent);
            const bool noLeft = isZero(to.leftTangent);
            const Point2 start = resolveUDim2(from.position, parentSize);
            const Point2 end = resolveUDim2(to.position, parentSize);
            // EXPERIMENT (fu152): resolve the position and the tangent to pixels
            // SEPARATELY and add, instead of adding in UDim2 space and resolving
            // once. Same value in exact arithmetic, different in float32.
            const auto addPixels = [](const Point2& a, const Point2& b) {
                const auto r = [](double v) { return static_cast<double>(static_cast<float>(v)); };
                return Point2{r(a.x + b.x), r(a.y + b.y)};
            };
            const Point2 rightHandle =
                addPixels(resolveUDim2(from.position, parentSize),
                          resolveUDim2(from.rightTangent, parentSize));
            const Point2 leftHandle =
                addPixels(resolveUDim2(to.position, parentSize),
                          resolveUDim2(to.leftTangent, parentSize));
            if (noRight && noLeft)
                segments.push_back(CurveSegment{start, start, end, end, 1});
            else if (noRight)
                segments.push_back(CurveSegment{start, leftHandle, leftHandle, end, 2});
            else if (noLeft)
                segments.push_back(CurveSegment{start, rightHandle, rightHandle, end, 2});
            else
                segments.push_back(CurveSegment{start, rightHandle, leftHandle, end, 3});
        }
    }

    // t spans the whole path; segment i covers [i/n, (i+1)/n].
    const auto locate = [&](double t, bool clampParam = true) {
        // The span product is computed in float32, and the parameter arrives as
        // a float32 too, so it is rounded BEFORE the multiply -- rounding only
        // the product gives a different span for a non-dyadic t, which is a few
        // ULP in the answer. That much is the mechanism and it is uniform: there
        // is deliberately no special case for dyadic t anywhere below.
        //
        // WHAT IS MEASURED: on a 5-segment path (6 control points) dyadic t
        // matched and 5/6, 7/13, 3/7 did not. On a 2-SEGMENT path every t
        // matched or missed independently of dyadic-ness -- 2/3 and 2/7 exact,
        // 7/15 and 0.8 one ULP out, none of them dyadic.
        //
        // WHY, and this part IS established rather than fitted: the multiply
        // here is by the SEGMENT COUNT. Multiplying a float32 by a power of two
        // is exact for every input, so on a 2, 4 or 8 segment path this rounding
        // contributes NOTHING and any residual difference comes from the curve
        // evaluation instead. The earlier "dyadic t is exact" reading was a
        // consequence of that one path having 5 segments, not a law about t.
        // Do not add a dyadic special case on the strength of it.
        // Plain GetPositionOnCurve/GetTangentOnCurve CLAMP the parameter -- t = 2
        // answers the endpoint on a client. The arc-length march, however, can
        // return t > 1 near a cusp: a client's fixed 32-step RK4 is inaccurate
        // where |C'| swings hard and OVERSHOOTS the end of the curve, evaluating
        // the cubic past t = 1 (measured, rx = -0.0625: POCa lands 6.28 px beyond
        // POC1 at u = 1, and host/client agree bit-for-bit up to the overshoot).
        // So the arc-length callers pass clampParam = false and the overshoot
        // flows into the Horner extrapolation; the low end is still floored at 0,
        // and for any t in [0,1] the two branches are identical, so smooth curves
        // -- where the march never returns t > 1 -- are unaffected.
        const double bounded = clampParam ? std::clamp(t, 0.0, 1.0)
                                          : std::max(t, 0.0);
        const double span = asFloat32(asFloat32(bounded)
            * static_cast<double>(segments.size()));
        std::size_t index = static_cast<std::size_t>(span);
        if (index >= segments.size())
            index = segments.size() - 1;
        return std::pair<std::size_t, double>{index, span - static_cast<double>(index)};
    };

    // A polyline table of cumulative length, used both to answer GetLength and
    // to reparameterise the ArcLength variants. Roblox's arc-length calls are
    // genuinely reparameterised -- measured against a client, uniform and
    // arc-length answers differ at every t -- so aliasing them, as this host
    // used to, was wrong rather than merely approximate.
    // Measured against a client, Roblox does not integrate this exactly: it
    // subdivides until the arc looks flat and then takes the chord. The test is
    // whether routing through the midpoint ADDS any distance -- flat when
    // |am| + |mb| exceeds |ab| by no more than the tolerance -- and that
    // particular test is pinned by two measurements it alone explains:
    //
    //   * An S-curve's midpoint sits exactly ON its chord, so the two halves add
    //     nothing, the whole curve is flat on the very first test whatever its
    //     curvature, and a client answers precisely the chord: 40, 400 and 4000
    //     for curves 41.99, 419.92 and 4199.17 long. So it is not an
    //     approximation to improve on -- being more accurate is what made this
    //     host disagree.
    //   * On a true cusp -- a curve that runs out along a line and back, so the
    //     speed passes through zero -- a client answers EXACTLY 2656.25 for an
    //     arc of 2711.51, 2% short, and 2656.25 is exactly the four-span chord
    //     sum. This test reproduces that number bit for bit, because it is
    //     fooled in exactly the same way: at the span holding the reversal the
    //     three samples 1625, 1826.17 and 1828.13 rise monotonically, so the
    //     halves add nothing, and the peak at 1855.79 between them is never
    //     seen. A midpoint-versus-chord-midpoint test resolves the reversal
    //     instead and lands 2% long.
    //
    // Nothing else tried does both. A control-point or perpendicular test calls
    // the cusp flat but subdivides the S-curve; a midpoint-offset test does the
    // reverse.
    //
    // The tolerance is ABSOLUTE, in the parent rectangle's pixels -- not a
    // fraction of the span's chord. Relative was the assumption and it does not
    // survive the measurements: it left every single-segment curve SHORT by
    // 8-14 ulp while the sample's five-segment path came out LONG, and no
    // relative constant fixes a split like that. Absolute does, because the
    // shortfall a client shows against exact arc length is itself absolute --
    // between 4e-05 and 9e-04 whether the curve is 350 long or 2700.
    //
// *** REFITTED TWICE, AND BOTH TIMES BECAUSE THE CORPUS WAS TOO NARROW. ***
//
// It was 1.3e-6, fitted over nine SINGLE-SEGMENT lengths. The twenty sweep
// shapes are one cubic with one control point moved, so they are one correlated
// family rather than twenty independent facts.
//
// Three MULTI-SEGMENT paths now constrain it, and they are what pin it down:
//
//     the Luraph sample's real path   104x267, 3 control points, 2 segments
//     an older six-point path         173x293, 5 segments
//     that path closed                6 segments
//
//     deep_tol      sweep    2-seg    5-seg    closed
//     1.2320e-06    13/20    1 ULP    exact    exact     <- was
//     *** 1.2410e-06  13/20  exact    exact    exact     <- shipped ***
//     1.2420e-06    12/20    exact    exact    exact
//     1.2500e-06    13/20    exact    1 ULP    exact
//     1.3000e-06     8/20    exact    1 ULP    1 ULP
//
// All three are exact only on [1.2400e-06, 1.2420e-06] -- a window a tenth the
// width of the one two shapes gave -- and this is its middle. *** Every earlier
// value, including the one fitted to two of the three, sits outside it. ***
//
// The sweep score is unchanged at 13/20 and the worst case is 1 ULP, so the
// third shape cost nothing and closed a row that was 1 ULP high.
//
// A fit either way -- the true constant is not known. What keeps changing is how
// many genuinely independent shapes are in the corpus.
//
// The ROOT threshold is measured and unaffected: swept 3e-05 to 1e-04, no
// multi-segment shape moves.
//
// The earlier reading that the threshold "scales tenfold with a tenfold frame"
// came from the S-curves, which are flat at ANY tolerance -- so that experiment
// never constrained this at all.
    constexpr double kFlatnessTolerance = 1.2410e-6;
    // THE ROOT TEST USES A DIFFERENT, MUCH LOOSER THRESHOLD -- MEASURED, not fitted.
    //
    // A client's whole-segment flatness threshold was pinned directly by walking a
    // near-S curve's root excess across the decision boundary and watching
    // GetLength step from the bare chord to the subdivided length:
    //
    //     still the chord at root excess 4.577756e-05
    //     subdivided     at root excess 4.582398e-05
    //
    // so a client's root threshold is inside that 0.1%-wide bracket, and this
    // constant is its midpoint. It is 35x LOOSER than the value used deeper.
    //
    // WHY THE TWO DIFFER, and why this is not a fudge: applying the measured root
    // value at every depth is off by 295 ULP on the twenty shapes whose lengths we
    // have from a client, where 1.3e-6 is off by 2. Applying 1.3e-6 at the root
    // subdivides curves a client returns the chord for. Both numbers come from a
    // client and no single threshold reproduces both -- scaling by chord, chord^2,
    // sqrt(chord) and by the cell's parameter span to any power were all tried and
    // all fail on one side or the other.
    //
    // WHAT WAS WRONG BEFORE THIS, and it was not a last-bit error: any curve whose
    // ROOT excess landed between 1.3e-6 and 4.58e-05 was subdivided here and
    // returned as the chord by a client. On the measured example that is 541.36
    // against 512 -- 29 px, 5.7% of the length. The band was never probed because
    // ordinary curves sit far above it and exact S-curves sit at zero; it takes a
    // curve deliberately placed between the two.
    //
    // The deeper thresholds cannot be pinned the same way, and that is a property
    // of the criterion rather than a gap in the data: the threshold BOUNDS the
    // length a cell loses by stopping, so changing it at depth 1 moves the total by
    // about 2 ULP whatever it is. The root is visible only because a root pass
    // collapses the entire curve to its chord, and on an S-curve that gap is 29 px
    // rather than 2 ULP. So this split is checked where it is checkable: it changes
    // NO measured length -- 26 of them, 11 exact and worst 2 ULP, identical before
    // and after -- and it repairs every row of the ladder.
    constexpr double kRootFlatnessTolerance = 4.5800e-05;
    std::vector<double> sampleT;      // global t at each polyline vertex
    std::vector<double> cumulative;   // arc length up to that vertex
    double totalLength = 0.0;
    // Each piece's own reported length (float32), kept so the t = 1 run-off walk
    // in byArcLength does not re-subdivide every segment on every query.
    std::vector<float> segmentReported;
    // Only GetLength and the two ArcLength queries need this, so it is built on
    // first use -- a plain GetPositionOnCurve should not pay for a subdivision
    // that can run to hundreds of vertices.
    bool lengthBuilt = false;
    const auto ensureLength = [&]() {
        if (lengthBuilt || segments.empty())
            return;
        lengthBuilt = true;
        sampleT.push_back(0.0);
        cumulative.push_back(0.0);
        const double segmentSpan = 1.0 / static_cast<double>(segments.size());
        for (std::size_t index = 0; index < segments.size(); ++index)
        {
            const CurveSegment& segment = segments[index];
            const double base = static_cast<double>(index) * segmentSpan;
            // Iterative subdivision over a stack, so a pathological curve cannot
            // recurse without bound.
            struct Span { double from, to; int depth; };
            std::vector<Span> pending{{1.0, 0.0, 0}}; // processed back-to-front
            pending.clear();
            pending.push_back(Span{0.0, 1.0, 0});
            while (!pending.empty())
            {
                const Span span = pending.back();
                pending.pop_back();
                const Point2 a = bezierAtExact(segment, span.from);
                const Point2 b = bezierAtExact(segment, span.to);
                const Point2 mid = bezierAtExact(segment, (span.from + span.to) / 2.0);
                const double dx = b.x - a.x;
                const double dy = b.y - a.y;
                const double chord = std::sqrt(dx * dx + dy * dy);
                // Flat when going by way of the midpoint is no further than
                // going straight there.
                const double firstX = mid.x - a.x;
                const double firstY = mid.y - a.y;
                const double secondX = b.x - mid.x;
                const double secondY = b.y - mid.y;
                const double halves = std::sqrt(firstX * firstX + firstY * firstY)
                                    + std::sqrt(secondX * secondX + secondY * secondY);
                const double flatnessLimit =
                    span.depth == 0 ? kRootFlatnessTolerance : kFlatnessTolerance;
                if (span.depth >= 20 || halves - chord <= flatnessLimit)
                {
                    totalLength += chord;
                    sampleT.push_back(base + span.to * segmentSpan);
                    cumulative.push_back(totalLength);
                    continue;
                }
                const double middle = (span.from + span.to) / 2.0;
                // Push the far half first so the near half is handled next and
                // the vertices come out in order.
                pending.push_back(Span{middle, span.to, span.depth + 1});
                pending.push_back(Span{span.from, middle, span.depth + 1});
            }
        }
        // *** totalLength is then REPLACED by Roblox's own figure. *** The walk
        // above still builds sampleT/cumulative, which other things read, but the
        // number GetLength reports and the number the arc target is scaled by must
        // be a client's, and the flatness walk lands one float32 ULP away on 6 of
        // the 10 P145 shapes (83.397430419921875 against a client's
        // 83.397422790527344). That ULP is not cosmetic: it feeds u*totalLength
        // into a 32-step march, and substituting a client's length into the march
        // offline takes rx=+0.37 from 151 to 255 of 255 bit-exact POCa values.
        // Roblox sums the per-segment lengths in FLOAT32, rounding after each add,
        // not in double with a single round at the end. Measured against a client:
        // the sample's open 5-segment path sums to 349.68853759765625 under
        // float32 accumulation and 349.68850708007812 (one ULP low) under double.
        // It is invisible on 1- and 2-segment paths (RBX_126 stays
        // 109.99821472167969, the closed 6-segment path stays 394.49200439453125)
        // and shows only on longer paths where the intermediate roundings pile up.
        // The ULP is not cosmetic: totalLength feeds the arc-length target
        // u * totalLength, and whether the reported length lands inside the true
        // arc (stop short) or past it (wrap) at t = 1 turns on exactly this bit --
        // it is why a client wraps the sample path's POCarc(1) back to the first
        // control point where this host used to stop a hair short of the end.
        float robloxTotal = 0.0f;
        segmentReported.clear();
        segmentReported.reserve(segments.size());
        for (const CurveSegment& segment : segments)
        {
            const float pieceLength = static_cast<float>(robloxSegmentLength(segment));
            segmentReported.push_back(pieceLength);
            robloxTotal = static_cast<float>(robloxTotal + pieceLength);
        }
        totalLength = static_cast<double>(robloxTotal);
    };

    // The distance is walked along the TRUE curve, even when the length
    // short-circuited.
    //
    // The adaptive table above answers GetLength, and on a curve the flatness
    // test calls flat it holds a single sample spanning the whole segment -- so
    // interpolating within it degenerates to the uniform parameterisation, which
    // is exactly what made POCArcLen return the same point as POC and land t=1
    // on the endpoint. A client keeps walking the real curve: it uses the
    // short-circuited length only as the distance to travel, so on the S-curve
    // t=1 walks 400 of a 419.917-long arc -- 95.2568% -- and stops short of the
    // end.
    //
    // The walk is INTEGRATED rather than sampled. Fitting a sampled table to the
    // four measured arc-length queries, the residual stops improving at about
    // 128 steps per segment and then sits on a floor no step count clears, so
    // the sampling was never what was left; and probing a client at 1/2000 in t
    // shows no piecewise-linear structure at all, which a table of any size
    // would show at its breakpoints. Integrating has no breakpoints to find, and
    // costs a few hundred evaluations per query instead of a table of thousands
    // per call.
    constexpr int kArcPanels = 64;   // per segment, for the initial bracket
    // Five-point Gauss-Legendre, exact to degree nine. The speed is a square
    // root and so not a polynomial, but over a panel this narrow the error is
    // far below a float32 ulp.
    static constexpr double kGaussX[5] = {-0.90617984593866399, -0.53846931010568309,
                                          0.0, 0.53846931010568309, 0.90617984593866399};
    static constexpr double kGaussW[5] = {0.23692688505618908, 0.47862867049936647,
                                          0.56888888888888889, 0.47862867049936647,
                                          0.23692688505618908};
    const auto arcOver = [](const CurveSegment& segment, double from, double to) {
        const double half = (to - from) / 2.0;
        const double middle = (to + from) / 2.0;
        double sum = 0.0;
        for (int point = 0; point < 5; ++point)
        {
            const Point2 speed = bezierDerivativeAt(segment, middle + half * kGaussX[point]);
            sum += kGaussW[point] * std::sqrt(speed.x * speed.x + speed.y * speed.y);
        }
        return sum * half;
    };

    std::vector<std::vector<double>> panelPrefix; // per segment, kArcPanels + 1 long
    std::vector<double> segmentStart;             // arc length before each segment
    double trueLength = 0.0;
    bool walkBuilt = false;
    const auto ensureWalk = [&]() {
        if (walkBuilt || segments.empty())
            return;
        walkBuilt = true;
        panelPrefix.resize(segments.size());
        segmentStart.resize(segments.size());
        for (std::size_t index = 0; index < segments.size(); ++index)
        {
            segmentStart[index] = trueLength;
            std::vector<double>& prefix = panelPrefix[index];
            prefix.assign(kArcPanels + 1, 0.0);
            double running = 0.0;
            for (int panel = 0; panel < kArcPanels; ++panel)
            {
                running += arcOver(segments[index],
                                   static_cast<double>(panel) / kArcPanels,
                                   static_cast<double>(panel + 1) / kArcPanels);
                prefix[panel + 1] = running;
            }
            trueLength += running;
        }
    };

    // WHAT THIS DOES NOT REPRODUCE, and what has already been ruled out.
    //
    // Five arc-length calls on the sample's path still differ from a client.
    // This host is ESSENTIALLY EXACT -- it lands at the requested arc fraction
    // to seven decimals -- and a client is not:
    //
    //     asked 0.20   a client lands at arc fraction 0.199588   0.21% SHORT
    //     asked 0.25   a client lands at arc fraction 0.251005   0.40% LONG
    //
    // Short one way and long the other, so it is not a bias that a tolerance or
    // a stopping rule would explain.
    //
    // THE STRUCTURAL RESULT, which rules out an entire family at once: solve
    // each landing for the length a client would have to have been walking, and
    // the two disagree --
    //
    //     from the 0.20 landing   implied total 109.771838
    //     from the 0.25 landing   implied total 110.440664
    //     the true arc is         109.998340,  GetLength reports 109.998215
    //
    // No single length reproduces both. So a client is NOT computing
    // "travel frac x L along the arc" for ANY L, exactly or otherwise, and
    // every model of that shape is dead regardless of how L is measured.
    //
    // TRIED AND REJECTED against those two landings:
    //   * this exact quadrature                     total error 0.000855
    //   * inverting the adaptive polyline that
    //     GetLength already walks -- the obvious
    //     candidate, since that total matches       WORSE at 0.25
    //   * uniform chord tables with linear
    //     interpolation, 130+ resolutions, both
    //     whole-path and per-segment               best 0.000704, no match;
    //                                              none lands near 0.331706
    //   * fixed-iteration Newton from t = frac,
    //     1..8 iterations, against both the true
    //     and the reported length                  converges to the exact answer
    //
    // Left as is deliberately: being exact is defensible, the model a client
    // uses is not known, and the last change made here on a partial fit had to
    // be reverted. This is CORRECTNESS work only -- substituting a client's
    // values for all eight scalars was measured to change the derived keys and
    // then nothing else at all, so it is not what stops the sample.

    // Turn a fraction of arc length into the uniform t that reaches it.
    // *** THE ARC-LENGTH WALK'S OWN (piece, t-in-piece) PAIR, CARRIED WHOLE. ***
    // byArcLength packs its answer into one global parameter, (index + local)/n,
    // and the caller used to hand that to locate(), which recovers the pair with
    // f32(f32(t) * n). That round trip is LOSSLESS ONLY WHEN n IS A POWER OF TWO
    // -- which is exactly why curve 126 (2 pieces) and every single-piece shape
    // were bit-exact while curve 118 (5 pieces) was not. Measured on 118: the
    // repack moved `local` by 4.5e-08 at u=0.2 and 1.2e-07 at u=1/3, and the
    // derivative at the TRUE local reproduces a real client exactly. So the march
    // and the evaluation were both already right; the packing was destroying the
    // answer between them. Keep the pair.
    std::size_t arcIndex = 0;
    double arcLocal = 0.0;
    bool arcResolved = false;
    const auto byArcLength = [&](double t) {
        ensureLength();
        ensureWalk();
        if (segments.empty() || trueLength <= 0.0 || totalLength <= 0.0)
            return std::clamp(t, 0.0, 1.0);
        // t is CLAMPED, not wrapped: on one measured path t = 1 and t = 2 answer
        // the same point, which a wrap could not do.
        if (std::isnan(t))
            return 0.0;
        // The parameter is a float32 on a client, and it is rounded to one BEFORE
        // anything else happens to it. That is measurable rather than assumed: a
        // client's wrap on the sample path fires exactly at
        // t = 1 - 2^-25, which is the round-to-nearest midpoint between the
        // largest float32 below 1 and 1.0 itself -- i.e. at the first t whose
        // float32 IS 1.0, and nothing to do with arc length. Anything in
        // [1 - 2^-25, 1] therefore has to behave exactly as t = 1 does.
        const double clamped = std::clamp(asFloat32(t), 0.0, 1.0);

        // The distance to travel comes from the REPORTED length; the walk itself
        // follows the real curve. Those are two measurements of the same curve,
        // and the gap between them is what happens at t = 1:
        //
        //   * S-curve   reported 400 of a 419.92 arc, so the distance runs out
        //               95.2568% along and stops there: {0.93793, 0.99457}.
        //   * smooth    reported 1460.9038 of a 1460.9041 arc -- a hair short,
        //               so it stops a hair short: {0.999998, 1.000001}.
        //   * straight  the two are the same number, so it reaches the end.
        //
        // The reported length can never exceed the arc, so this stops at the end
        // rather than wrapping past it. Forcing a wrap at t = 1 was wrong on all
        // seven curves measured, and so was wrapping once the distance passed a
        // COARSER sampled total: no sampling resolution both overruns on the
        // sample's five-segment path and stays inside the end on the
        // single-segment ones, which the two together would require.
        //
        // One measurement is still unexplained by this: on the sample's own path
        // a client answers the FIRST control point for t of -1, 0, 1, 2 and
        // 1e300 alike, where this stops just short of the last. It is the sole
        // outlier among ten, and it disagrees with a five-segment path in the
        // same probe that lands at the end, so it wants re-measuring before
        // anything is built to reproduce it.
        // The arc-length walk wraps in DISTANCE: t * totalLength is taken modulo
        // the walkable length. totalLength comes from the flatness walk and can
        // OVERSTATE the curve; where it does, t=1 runs past the end and comes back.
        //
        // WHAT THIS DOES AND DOES NOT EXPLAIN, because a previous version of this
        // comment overclaimed. It reproduces S1 (RBX_69, 1 segment), where a client
        // answers 0.99999445676803589 at t=1 -- near the END -- to within a few ULP.
        // It does NOT reproduce the sample's own 5-segment path, where a client
        // answers the FIRST control point at t=1 (RBX_18 sweep, bit-identical to
        // POCarc(0)) and this returns a point near the end.
        //
        // A parameter-space frac(t) gets the sample path right and S1 wrong by 1.0;
        // that was shipped briefly and withdrawn. Both rules are half-right, so a
        // third mechanism exists and neither should be treated as settled.
        // Formed in FLOAT32, as a client does. The march that consumes this runs
        // 32 RK4 steps off it, so a double-precision product here leaves the
        // largest-arc query a few ULP out even when the integration itself is
        // right -- it was the last of the sample's four scalars to disagree.
        double target = static_cast<double>(asFloat32(clamped) == 0.0 ? 0.0f
                        : static_cast<float>(asFloat32(clamped))
                          * static_cast<float>(asFloat32(totalLength)));
        if (trueLength > 0.0 && target > trueLength)
            target = std::fmod(target, trueLength);
        if (!std::isfinite(target))
            return 0.0;
        if (target < 0.0)
            target = 0.0;
        // ZERO DISTANCE IS THE START, EXACTLY. The bisection below always runs
        // its full 24 steps and returns the midpoint of the surviving bracket,
        // so a target of 0 converged to a tiny POSITIVE parameter -- 5.6e-10 --
        // and GetPositionOnCurveArcLength(0) answered a point just off the
        // start. A client answers 0. Measured, RBX_69.
        //
        // Only the zero end is special-cased: at u=1 a client does NOT land on
        // the end either (0.99999445676803589 on the same shape), so there is no
        // matching short circuit at the top and adding one would be wrong.
        if (target <= 0.0)
            return 0.0;
        if (target > trueLength)
            target = trueLength;
        // THE t = 1 WRAP. A client walks the pieces subtracting each piece's own
        // REPORTED length from the remaining distance, in float32. On a path whose
        // float32-accumulated GetLength comes out a hair ABOVE the exact sum of its
        // pieces, that walk consumes every piece and still has a sliver left over --
        // it has run off the end of the path -- and a client then answers the START.
        // Measured: the sample's 5-segment path reports 349.68853759765625 while its
        // pieces sum to 349.68851852416992, so at t = 1 the walk ends 1.9e-05 past
        // the last piece and a client answers its first control point exactly
        // ({0.25, 0.023890785872936249}, RBX_18/RBX_23), where this host used to
        // stop a hair short of the end.
        //
        // This CANNOT fire on a single-segment path: there `rem > segLen` is false
        // on the first test, so the straight (lands at the end), the scale shapes
        // (stop short) and the cusp (overshoot past t = 1) are untouched -- all
        // three are bit-exact against a client and must stay that way. It also
        // cannot fire away from the end, since the leftover only appears once every
        // piece has been consumed. n-segment straights are exact under the
        // subtraction (160+160, 80+80+80+80) and so do not wrap either.
        // *** THE SAME WALK ALSO LOCATES THE PIECE AND MEASURES THE ARC INTO IT. ***
        // It used to be run only to detect the run-off, and then the piece index and
        // the remaining distance were recomputed from segmentStart/panelPrefix --
        // i.e. from the TRUE arc, integrated per panel in double. Those are two
        // different numbers, and handing the march the wrong one moves the answer:
        // the reported piece lengths are float32 and the subtraction is float32, so
        // the arc a client marches into piece N carries N roundings this host was
        // not making. Invisible on a 1- or 2-piece curve, visible by 1e-4 on five:
        // curve 118 (the 5-CP path, GetLength 349.68853759765625) had all four of
        // its arc-length answers off against a real client -- e.g.
        // GetTangentOnCurveArcLength(0.5) 71.333442687988281 against 71.333564758300781 --
        // while its eight non-arc-length answers were already bit-exact.
        //
        // A single-segment path is unaffected by construction: the loop breaks on
        // its first test, rem is the (already float32) target, and segmentStart[0]
        // is zero, so both forms give the same number. That is what keeps the cusp,
        // straight and scale shapes exactly where they were.
        float rem = static_cast<float>(target);
        std::size_t index = 0;
        for (; index < segmentReported.size(); ++index)
        {
            const float pieceLength = segmentReported[index];
            if (!(rem > pieceLength))
                break;
            rem = static_cast<float>(rem - pieceLength);
        }
        // Every piece consumed with distance still in hand: the walk ran off the end
        // of the path. A client answers the START -- see the t = 1 wrap above.
        if (index >= segmentReported.size())
        {
            arcIndex = 0;
            arcLocal = 0.0;
            arcResolved = true;
            return 0.0;
        }

        // A client MARCHES the parameter from the START OF THE PIECE -- see
        // marchArcRK4 above -- so the arc handed to it is what the walk has left,
        // not a slice of a doubly-integrated total.
        const double remaining = static_cast<double>(rem);
        const double local = marchArcRK4(segments[index], remaining);
        arcIndex = index;
        arcLocal = local;
        arcResolved = true;
        return (static_cast<double>(index) + local) / static_cast<double>(segments.size());
    };

    if (method == "GetPositionOnCurve" || method == "GetPositionOnCurveArcLength")
    {
        // A client raises rather than answering zero when there is no curve.
        if (segments.empty())
            // Bare: a client's Path2D zero-segment message carries NO "chunk:line:"
            // prefix. These samples harvest error strings as fingerprint material,
            // so a prefix Roblox omits is itself a mismatch. Measured, RBX_54.
            return raiseBareLuaError(state,
                "Path2D:" + std::string(method) + "() attempting to query with zero segments");
        double t = readCurveParameter(state, 2);
        // NaN is crossed between the two families on a client: the plain query
        // answers the start, the arc-length one answers NaN. This host had the
        // two the wrong way round.
        if (std::isnan(t))
        {
            if (method == "GetPositionOnCurveArcLength")
            {
                pushValue(state, UDim2{{std::nan(""), 0}, {std::nan(""), 0}});
                return 1;
            }
            t = 0.0;
        }
        else if (method == "GetPositionOnCurveArcLength")
        {
            t = byArcLength(t);
        }
        if (segments.empty() || zeroArea)
        {
            // Roblox warns and answers zero when the parent has no area: the
            // result is a fraction of a rectangle that does not exist.
            if (zeroArea && !segments.empty())
                std::fputs("[Roblox warning] Path2D parent rectangle has zero area\n",
                           stderr);
            pushValue(state, UDim2{});
            return 1;
        }
        // THE LAST THREE DIVERGENT VALUES IN THE WHOLE PATH2D SURFACE LIVE HERE
        // (2026-08-29). After the binary-derived coefficients, RBX_69 is 0/532
        // and V15GT1 is 3/300; those three are all GetPositionOnCurveArcLength,
        // 4-5 ULP, on v15_inf2 u=2/3, v15_s3 u=0.375 and v15_s4 u=4/7.
        //
        // ALREADY NARROWED, so start here rather than from scratch:
        //   * GetPositionOnCurve is 0/82 -- bezierAt and the /parentSize
        //     conversion below are both exact, and this line is shared.
        //   * GetTangentOnCurveArcLength is 0/66 -- so the ARC MARCH and the
        //     carried (arcIndex, arcLocal) pair are right where the tangent can
        //     see them.
        // Same evaluator, same conversion, same carried pair, and only the
        // position differs: what is left is a sub-ULP difference in the marched
        // parameter that the position surfaces and the tangent does not. Worth
        // checking first whether those three arc targets land near a SEGMENT
        // BOUNDARY, where an index chosen one piece early or late moves the
        // position while barely moving the tangent.
        const auto located = locate(t, method == "GetPositionOnCurve");
        const std::size_t index = arcResolved ? arcIndex : located.first;
        const double local = arcResolved ? arcLocal : located.second;
        const Point2 position = bezierAt(segments[index], local);
        // Reported as a fraction of the parent rectangle, which is why the
        // answer depends on the parent at all.
        pushValue(state, UDim2{{asFloat32(position.x / parentSize.x), 0},
                               {asFloat32(position.y / parentSize.y), 0}});
        return 1;
    }

    if (method == "GetTangentOnCurve" || method == "GetTangentOnCurveArcLength")
    {
        if (segments.empty())
            // Bare: a client's Path2D zero-segment message carries NO "chunk:line:"
            // prefix. These samples harvest error strings as fingerprint material,
            // so a prefix Roblox omits is itself a mismatch. Measured, RBX_54.
            return raiseBareLuaError(state,
                "Path2D:" + std::string(method) + "() attempting to query with zero segments");
        double t = readCurveParameter(state, 2);
        if (std::isnan(t))
        {
            if (method == "GetTangentOnCurveArcLength")
            {
                pushValue(state, Vector2{std::nan(""), std::nan("")});
                return 1;
            }
            t = 0.0;
        }
        else if (method == "GetTangentOnCurveArcLength")
        {
            t = byArcLength(t);
        }
        const auto located = locate(t, method == "GetTangentOnCurve");
        const std::size_t index = arcResolved ? arcIndex : located.first;
        const double local = arcResolved ? arcLocal : located.second;
        // Roblox answers a Vector2 in parent pixels, per segment: the derivative
        // with respect to this segment's own parameter.
        const Point2 derivative = bezierDerivativeAtFloat32(segments[index], local);
        pushValue(state, Vector2{derivative.x, derivative.y});
        return 1;
    }

    if (method == "GetLength")
    {
        ensureLength();
        lua_pushnumber(state, asFloat32(totalLength));
        return 1;
    }

    if (method == "GetBoundingRect")
    {
        // An empty path answers an infinite box. This used to seed it the way the
        // "inverted empty box" idiom does -- Min at +FLT_MAX, Max at -FLT_MAX, so
        // that including any point fixes it up. A client returns the OTHER way
        // round: Min at -FLT_MAX and Max at +FLT_MAX. Magnitudes were already
        // right, only the two were swapped, which is invisible unless something
        // reads the signs. Measured on both hosts, RBX_54.
        if (segments.empty())
        {
            constexpr double kFloatMax = 3.4028234663852886e+38;
            pushValue(state, Rect{Vector2{-kFloatMax, -kFloatMax},
                                  Vector2{kFloatMax, kFloatMax}});
            return 1;
        }

        // The box of the CURVE in parent pixels -- not of the control points,
        // which ignores where the curve actually goes -- inflated on every side,
        // which is what makes the rect respond to Thickness at all.
        //
        // The turning points are SOLVED, not sampled. A component of the curve
        // turns where its derivative vanishes, which is a quadratic for a cubic
        // span and linear for a quadratic one. Sampling can only ever miss the
        // turn and report a box too small, and at 256 steps per segment it did:
        // every side of the measured rect came out short, by up to 8e-4.
        const Point2 start = bezierAt(segments.front(), 0.0);
        double minX = start.x, maxX = start.x;
        double minY = start.y, maxY = start.y;
        const auto include = [&](const CurveSegment& segment, double t) {
            const Point2 point = bezierAt(segment, t);
            minX = std::min(minX, point.x); maxX = std::max(maxX, point.x);
            minY = std::min(minY, point.y); maxY = std::max(maxY, point.y);
        };
        for (const CurveSegment& segment : segments)
        {
            include(segment, 0.0);
            include(segment, 1.0);
            for (int axis = 0; axis < 2; ++axis)
            {
                const double p0 = axis == 0 ? segment.p0.x : segment.p0.y;
                const double p1 = axis == 0 ? segment.p1.x : segment.p1.y;
                const double p2 = axis == 0 ? segment.p2.x : segment.p2.y;
                const double p3 = axis == 0 ? segment.p3.x : segment.p3.y;
                const auto turn = [&](double t) {
                    if (t > 0.0 && t < 1.0)
                        include(segment, t);
                };
                if (segment.degree == 2)
                {
                    // B'(t)/2 = (p1 - p0) + t * (p3 - 2*p1 + p0)
                    const double slope = p3 - 2.0 * p1 + p0;
                    if (slope != 0.0)
                        turn((p0 - p1) / slope);
                }
                else if (segment.degree == 3)
                {
                    // B'(t)/3 = a + t*2*(b - a) + t^2*(a - 2b + c)
                    const double a = p1 - p0, b = p2 - p1, c = p3 - p2;
                    const double square = a - 2.0 * b + c;
                    const double linear = 2.0 * (b - a);
                    if (std::fabs(square) < 1e-12)
                    {
                        if (linear != 0.0)
                            turn(-a / linear);
                    }
                    else
                    {
                        const double discriminant = linear * linear - 4.0 * square * a;
                        if (discriminant >= 0.0)
                        {
                            const double root = std::sqrt(discriminant);
                            turn((-linear + root) / (2.0 * square));
                            turn((-linear - root) / (2.0 * square));
                        }
                    }
                }
            }
        }
        // The inflation is (Thickness + 1) / 2 per side.
        //
        // *** NO LONGER A FITTED CONSTANT. *** It was fitted to three measured
        // rows; solving the curve extremes exactly and differencing against a
        // client's box derives it directly -- 1.0 per side at Thickness 1, 1.5 at
        // 2, 10.5 at 20. The MAX corner is reproduced exactly on both components,
        // which is what confirms the box logic and the turning-point solve as
        // well as this constant.
        //
        // The MIN corner is still about 2 ULP out, and a client is not
        // float32(exact) either -- it sits ~1 ULP below on X and ~0.5 above on Y,
        // opposite directions, so it is a float32 grouping rather than a rounding
        // mode. Two components is too thin to identify one; see CLI REPLY 202.
        double thicknessValue = 1.0;
        if (const Value* thickness = self->property("Thickness"))
            if (const double* value = std::get_if<double>(thickness))
                thicknessValue = *value;
        const double half = (thicknessValue + 1.0) / 2.0;
        pushValue(state, Rect{Vector2{asFloat32(minX - half), asFloat32(minY - half)},
                              Vector2{asFloat32(maxX + half), asFloat32(maxY + half)}});
        return 1;
    }

    return -1;
}

namespace { Vector3 checkVector3(lua_State* state, int index); }

int Environment::Impl::dispatchInstanceMethod(lua_State* state, std::string_view method)
{
    const std::shared_ptr<Instance> self = readInstance(state, 1);
    // xdebug.add_method / add_class: the host's callback, called with the
    // instance and the arguments, in this method's own frame -- a host
    // function, so its frames are not the guest's (CustomLuauHost.h) and the
    // call costs the guest the one frame a built-in method does. What it
    // returns is what the method returns; what it raises, the method raises.
    if (self)
        if (const AddedMethod* added = addedMethod(*self, method))
        {
            const int argc = lua_gettop(state);
            debuggerGetRef(state, added->callbackRef);
            lua_insert(state, 1);
            lua_call(state, argc, LUA_MULTRET);
            return lua_gettop(state);
        }
    if (self && self->className() == "Path2D")
        if (const int handled = dispatchPath2DMethod(state, self, method); handled >= 0)
            return handled;
    if (self && self->className() == "FloatCurve")
        if (const int handled = dispatchFloatCurveMethod(state, self, method); handled >= 0)
            return handled;
    if (const int serviceResult = dispatchServiceMethod(state, self, method); serviceResult >= 0)
        return serviceResult;

    // The deprecated lowercase spellings share this implementation rather than
    // getting one of their own: an alias that can drift from the member it
    // aliases is the childAdded trap again, one indirection further along.
    if (method == "GetService" || method == "getService" || method == "service")
    {
        // MEASURED against a client, three ways:
        //   no argument            Argument 1 missing or nil
        //   an unknown name        'X' is not a valid Service name
        //   the SPACED name        'Run Service' is not a valid Service name
        // none of them carrying a position prefix.
        //
        // The third is the one worth naming: a RunService instance reports its
        // Name as "Run Service", with a space, and this host used to accept
        // that spelling as a LOOKUP KEY as well. It is not one -- the key is
        // the class name, and the spaced form is only ever an answer, never a
        // question. Resolving it was my invention and it fabricated a service
        // for a string a client rejects.
        if (lua_isnoneornil(state, 2))
            return raiseBareLuaError(state, "Argument 1 missing or nil");

        // A NON-STRING IS STRINGIFIED, NOT REFUSED. luaL_checkstring raised a
        // Luau argument error for a table or a boolean; a client reports
        // '{}' and 'true' through the ordinary Service-name message.
        // Measured SVC1: GetService(5) -> '5', ({}) -> '{}', (true) -> 'true'.
        std::string name;
        if (lua_isstring(state, 2))
            name = lua_tostring(state, 2);
        else if (lua_isboolean(state, 2))
            name = lua_toboolean(state, 2) != 0 ? "true" : "false";
        else if (lua_istable(state, 2))
            name = "{}";
        else
            name = luaL_typename(state, 2);

        // *** GetService HAS FOUR OUTCOMES, not two. *** All measured through
        // the studio harness (probes SVC1-SVC4), each with controls:
        //
        //   a real service            the service
        //   a settings singleton      RAISES "Invalid parent for Service."
        //   a known class, not a      nil -- Part, Folder, Model, Humanoid,
        //     service                 TextLabel, Accessory, BindableEvent, and
        //                             the abstract Instance, BasePart,
        //                             GuiObject all answer nil
        //   a name Roblox knows       RAISES "'X' is not a valid Service name"
        //     nothing about
        //
        // This host raised for every non-service, so it turned two of those
        // four into an error. Samples read the difference: three corpus samples
        // ask for RenderSettings, NetworkSettings and UserGameSettings, which
        // are the RAISING kind, and this host handed back a service instead.
        // *** ONLY WHEN THE RECEIVER IS THE DataModel. *** The settings
        // singletons are reached through settings() and UserSettings(), where
        // they are perfectly valid -- settings():GetService("NetworkSettings")
        // answers an object named "Network" (measured SVCNAME1, and asserted by
        // service_names_runtime). The refusal is about parenting them to the
        // PLACE, which is why the message names it. Applying the rule to every
        // receiver broke that test, which is what caught this.
        const bool onDataModel = self && self->className() == "DataModel";

        for (const std::string_view unparentable : {
                 std::string_view{"DebugSettings"}, std::string_view{"GameSettings"},
                 std::string_view{"LuaSettings"}, std::string_view{"NetworkSettings"},
                 std::string_view{"PhysicsSettings"}, std::string_view{"RenderSettings"},
                 std::string_view{"SlimDebugSettings"}, std::string_view{"Studio"},
                 std::string_view{"UserGameSettings"}})
        {
            if (!onDataModel || name != unparentable)
                continue;
            // Verbatim, including the space before the full stop, which is what
            // an empty parent path leaves behind. 73 characters for
            // RenderSettings on a place named Place1 (SVC4 measured the length
            // and the last two bytes, 32 then 46, to pin exactly that).
            return raiseBareLuaError(state,
                "Invalid parent for Service. " + name + " cannot be parented to "
                    + (self ? self->name() : std::string("game")) + " .");
        }

        // Dump-derived services() lists this, but a client does not serve it --
        // it answers nil, like any other known non-service class. Measured
        // (SVC4). Others may be wrong the same way and simply have not been
        // measured; this is the one that has.
        if (onDataModel && name == "AvatarSettings")
        {
            lua_pushnil(state);
            return 1;
        }

        if (customluau::robloxclasses::isService(name))
        {
            pushInstance(state, model.getService(name));
            return 1;
        }
        // Also DataModel-only: what settings() answers for a non-service class
        // has not been measured, so it keeps the behaviour it had.
        if (onDataModel && roblox::isKnownClassName(name))
        {
            lua_pushnil(state);
            return 1;
        }
        return raiseBareLuaError(state, "'" + name + "' is not a valid Service name");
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
        // A MISSING OR NON-STRING SELECTOR IS AN ERROR, not an empty selector.
        // This host accepted nil and no-argument alike and answered zero results,
        // where a client raises. An empty STRING is still legal and still matches
        // nothing -- that distinction is what the capture shows. Measured, RBX_20.
        if (lua_isnoneornil(state, 2))
            return raiseBareLuaError(state, lua_gettop(state) < 2
                ? "missing argument #2 (string expected)"
                : "invalid argument #2 (string expected, got nil)");
        if (!lua_isstring(state, 2))
            return raiseBareLuaError(state,
                std::string("invalid argument #2 (string expected, got ")
                + luaL_typename(state, 2) + ")");
        const char* selectorText = lua_tostring(state, 2);
        std::vector<SelectorBranch> branches;
        try
        {
            branches = SelectorParser(selectorText ? selectorText : "").parse();
        }
        catch (const SelectorParseError& failure)
        {
            // A client raises selector parse errors WITHOUT a chunk:line prefix.
            // The message text was already right on all 24 captured cases and the
            // parse results all match; only the raise site was wrong, which made
            // every one of them differ on comparison. Measured, RBX_20.
            return raiseBareLuaError(state, failure.message);
        }

        // An empty selector matches nothing on a client -- it does not mean
        // "everything", which is what this host used to answer.
        std::vector<std::shared_ptr<Instance>> matched;
        if (!branches.empty())
        {
            for (const std::shared_ptr<Instance>& child : self->descendants())
            {
                if (!child)
                    continue;
                for (const SelectorBranch& branch : branches)
                {
                    if (selectorChainMatches(child, branch, self))
                    {
                        matched.push_back(child);
                        break; // a union counts an instance once
                    }
                }
            }
        }
        pushInstanceArray(state, matched);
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
        const std::string name = checkMethodString(state, 2);
        const bool recursive = method != "WaitForChild" && lua_toboolean(state, 3) != 0;
        pushInstance(state, self->findFirstChild(name, recursive));
        return 1;
    }
    if (method == "FindFirstChildOfClass" || method == "FindFirstChildWhichIsA")
    {
        const std::string className = checkMethodString(state, 2);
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
    if (method == "IsA" || method == "isA")   // isA: the deprecated alias
    {
        // Roblox uses its own wording for a missing/nil Instance-method argument.
        if (lua_isnoneornil(state, 2))
            // No position prefix: measured, a client answers the bare text.
            return raiseBareLuaError(state, "Argument 1 missing or nil");
        // A non-string is ANSWERED, not refused: part:IsA({}) is false on a
        // client, where this host raised a Luau type error. Measured 2026-08-30
        // (ARGMISS1). Only a MISSING argument is an error; a present one of the
        // wrong type simply cannot name a class, so nothing IsA.
        if (!lua_isstring(state, 2))
        {
            lua_pushboolean(state, 0);
            return 1;
        }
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
        std::shared_ptr<Instance> copy = self->clone();
        // what a script assigned to an added property (xdebug.add_property)
        // is the copy's too, as a property's value is
        if (copy && !addedValues.empty())
        {
            const std::function<void(const Instance&, const Instance&)> carry = [&](const Instance& from, const Instance& to) {
                if (const auto values = addedValues.find(from.id()); values != addedValues.end())
                {
                    // copied first: the map may move as the copy's entry is made
                    const std::unordered_map<std::string, PropertyOverride> held = values->second;
                    auto& into = addedValues[to.id()];
                    for (const auto& [name, value] : held)
                    {
                        PropertyOverride copied;
                        copied.isNil = value.isNil;
                        if (value.ref != LUA_NOREF)
                        {
                            debuggerGetRef(state, value.ref);
                            copied.ref = debuggerRef(state, -1);
                            lua_pop(state, 1);
                        }
                        into[name] = copied;
                    }
                }
                // Instance::clone copies the archivable children, in order
                const auto& children = to.children();
                std::size_t next = 0;
                for (const std::shared_ptr<Instance>& child : from.children())
                    if (child && child->archivable() && next < children.size())
                        carry(*child, *children[next++]);
            };
            carry(*self, *copy);
        }
        pushInstance(state, copy);
        return 1;
    }
    if (method == "Destroy" || method == "Remove" || method == "destroy" || method == "remove")
    {
        // MEASURED: game:Destroy() RAISES on a client rather than succeeding,
        // and the message names Workspace -- the DataModel refuses to unparent
        // its own service. This host used to destroy the DataModel silently,
        // which leaves a probe holding a game object that answers nothing.
        if (self->className() == "DataModel")
            return raiseBareLuaError(state, "The Parent property of Workspace is locked");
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
    // *** THE STYLESHEET ACCESSORS. *** Reachable on a client (Security=None in
    // the API dump) and absent here, so an ordinary call was a nil index rather
    // than a working query.
    //
    // *** THE RETURNS ARE NOW MEASURED, AND ALL THREE GUESSES WERE WRONG. ***
    // This used to read "the RETURNS are unverified ... answering nil is the
    // honest floor". Captured 2026-08-30 (probes UNMEASURED1 / STYLED1):
    //
    //   GetStyled answers the property's REAL VALUE, not nil -- a Part answers
    //     Transparency 0, a Frame answers its BackgroundColor3.
    //   A property the class does NOT have RAISES, backticks round the name:
    //     GetStyled(): No such property named `Nope`
    //   The changed-signal is named "<Property>Changed", not
    //     "StyledPropertyChanged:<Property>", and an unknown name raises
    //     "Nope is not a valid property name."  (trailing full stop)
    //
    // Nothing is styled here, so "the property's real value" IS its current
    // value, which is what a client answers for an instance no rule applies to.
    // See the implementation below and tests/instance_properties fixture.
    // *** RETURNS DOCUMENTED, NOT MEASURED. *** This host does not resimulate and
    // has no prediction, so IsResimulating is false and the rest are no-ops --
    // which is what a client reports for a session with neither. Being absent was
    // the defect; the values should be captured before anything relies on them.
    if (method == "GetMass" || method == "getMass")
    {
        const Value* mass = self->property("Mass");
        const double* found = mass ? std::get_if<double>(mass) : nullptr;
        lua_pushnumber(state, found ? *found : 0.0);
        return 1;
    }
    if (method == "GetRenderCFrame")
    {
        const Value* frame = self->property("CFrame");
        pushValue(state, frame ? *frame : Value{CFrame{}});
        return 1;
    }
    if (method == "MakeJoints" || method == "makeJoints"
        || method == "BreakJoints" || method == "breakJoints")
        return 0;   // no joint system here, so there is nothing to make or break
    if (method == "GetConnectedParts" || method == "GetJoints"
        || method == "GetTouchingParts" || method == "GetNoCollisionConstraints")
    {
        lua_newtable(state);
        return 1;
    }
    if (method == "IsGrounded")
    {
        lua_pushboolean(state, 0);
        return 1;
    }
    if (method == "GetPredictionStatus" || method == "SetPredictionMode"
        || method == "BindToSimulation" || method == "CreateWebStreamClient" || method == "GetLayoutNodeTree")
    {
        lua_pushnil(state);
        return 1;
    }
    // *** THE STYLED ACCESSORS ANSWER THE PROPERTY'S REAL VALUE AND VALIDATE
    // THE NAME. *** Measured 2026-08-30 (probe STYLED1) against a real client;
    // the previous behaviour was written from the API dump and the comment said
    // as much ("the RETURNS are unverified"):
    //
    //   part:GetStyled("Transparency")            0            not nil
    //   frame:GetStyled("BackgroundColor3")       the Color3
    //   part:GetStyled("Nope")                    GetStyled(): No such property
    //                                             named `Nope`      (BACKTICKS)
    //   part:GetStyledPropertyChangedSignal("Transparency")
    //                                             Signal TransparencyChanged
    //                                             not "StyledPropertyChanged:X"
    //   part:GetStyledPropertyChangedSignal("Nope")
    //                                             Nope is not a valid property
    //                                             name.              (FULL STOP)
    //   either, with no argument                  Argument 1 missing or nil
    //
    // Nothing is ever styled here, so "the property's real value" is its current
    // value -- which is what a client answers for an instance no rule applies to.
    // Validity is decided by the ordinary property READ -- there is no schema to
    // consult, so the check is "would indexing this instance with that name
    // work". The read is done under pcall because __index RAISES for an unknown
    // member, and its wording ("Nope is not a valid member of Part \"...\"") is
    // not the one these two use.
    if (method == "GetStyled" || method == "GetStyledPropertyChangedSignal")
    {
        const std::string name = checkMethodString(state, 2);
        lua_pushcfunction(state, [](lua_State* L) -> int {
            lua_gettable(L, 1);
            return 1;
        }, "styledprobe");
        lua_pushvalue(state, 1);            // the instance
        lua_pushlstring(state, name.data(), name.size());
        const bool exists = lua_pcall(state, 2, 1, 0) == LUA_OK;
        if (!exists)
        {
            lua_pop(state, 1);              // the error
            if (method == "GetStyled")
                return raiseLuaError(state,
                    "GetStyled(): No such property named `%s`", name.c_str());
            return raiseLuaError(state, "%s is not a valid property name.",
                name.c_str());
        }
        if (method == "GetStyled")
            return 1;                       // the value the read already pushed
        lua_pop(state, 1);
        pushSignal(state, self, name + "Changed");
        return 1;
    }
    if (method == "GetAttributeChangedSignal")
    {
        pushSignal(state, self, "AttributeChanged:" + std::string(luaL_checkstring(state, 2)));
        return 1;
    }
    if (method == "GetAttribute")
    {
        const Value* value = self->attribute(checkMethodString(state, 2));
        pushValue(state, value ? *value : Value{});
        return 1;
    }
    if (method == "SetAttribute")
    {
        const std::string name = checkMethodString(state, 2);
        // *** THE NAME IS VALIDATED, AND THIS HOST ACCEPTED ANYTHING. ***
        // Measured 2026-08-30 (probes ATTRTAG1 / ATTRRULE1 / ATTRCHAR1) by
        // walking every printable ASCII character:
        //
        //   legal    A-Z a-z 0-9 _ - . /        (66 characters)
        //   illegal  everything else, including SPACE and all other punctuation
        //            -- 28 of them -- at any position, leading or trailing
        //
        //     p:SetAttribute("has space", 1)
        //       Attribute name contains illegal character ' ' ("has space")
        //     p:SetAttribute("", 1)
        //       Attribute name cannot be empty ("")
        //     p:SetAttribute("RBXfoo", 1)
        //       Attempt to assign attribute RBXfoo. CoreScript permission required
        //
        // The reserved prefix is "RBX" and it is CASE SENSITIVE: rbxfoo, Rbxfoo,
        // ROBLOX and ROBLOXfoo are all accepted. Only the RBX form is reserved,
        // so a case-insensitive test would wrongly refuse three of those.
        //
        // *** ORDER: empty, then the RBX PREFIX, then the characters. ***
        // Measured 2026-08-30 (probe ATTRORDER1) -- the prefix check wins over
        // the character check, which is the opposite of the order that reads
        // naturally:
        //
        //   "RBX bad"   Attempt to assign attribute RBX bad. CoreScript permission required
        //   "RBX!bad"   ...the same, NOT the illegal-character message
        //   "rbx bad"   Attribute name contains illegal character ' ' ("rbx bad")
        //
        // So a reserved name is refused as reserved even when it is also
        // malformed, and only a name WITHOUT the prefix reaches the character
        // scan. This was written the other way round first, from an assumption
        // the source admitted to; one probe settled it.
        if (name.empty())
            return raiseLuaError(state, "Attribute name cannot be empty (\"\")");
        if (name.rfind("RBX", 0) == 0)
            return raiseLuaError(state,
                "Attempt to assign attribute %s. CoreScript permission required",
                name.c_str());
        for (const char c : name)
        {
            const bool legal = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                            || (c >= '0' && c <= '9')
                            || c == '_' || c == '-' || c == '.' || c == '/';
            if (!legal)
                return raiseLuaError(state,
                    "Attribute name contains illegal character '%c' (\"%s\")",
                    c, name.c_str());
        }
        // isNONEornil: SetAttribute("a") with the value OMITTED is the same as
        // setting it to nil on a client -- it removes the attribute and raises
        // nothing. lua_isnil alone is false for a missing argument, so the call
        // fell through to readValue and answered "unsupported Roblox property
        // value of type no value". Measured 2026-08-30 (ARGMISS1).
        if (lua_isnoneornil(state, 3))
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
    // THE TAG METHODS EXIST ON AN INSTANCE, NOT ONLY ON CollectionService.
    //
    // These four were in the member-name list, so `type(part.HasTag)` answered
    // "function" and a probe checking for their presence was satisfied -- but
    // nothing dispatched them, so the CALL raised "HasTag is not a valid member
    // of Part". Present-but-uncallable is the worst of both: it passes a
    // capability check and then fails at the point of use.
    //
    // They share the CollectionService tag store, so a tag added through either
    // route is visible from the other. Measured, RBX_20.
    if (method == "AddTag" || method == "RemoveTag" || method == "HasTag")
    {
        const std::string tag = luaL_checkstring(state, 2);
        auto& instanceTags = tags[self->id()];
        if (method == "HasTag")
        {
            lua_pushboolean(state, instanceTags.count(tag) != 0);
            return 1;
        }
        if (method == "AddTag")
        {
            if (instanceTags.insert(tag).second)
                fireSignal(model.getService("CollectionService"), "TagAdded:" + tag,
                           [&](lua_State* callbackState) {
                               pushInstance(callbackState, self);
                               return 1;
                           });
        }
        else if (instanceTags.erase(tag) != 0)
        {
            fireSignal(model.getService("CollectionService"), "TagRemoved:" + tag,
                       [&](lua_State* callbackState) {
                           pushInstance(callbackState, self);
                           return 1;
                       });
        }
        return 0;
    }
    if (method == "GetTags")
    {
        const auto found = tags.find(self->id());
        const std::size_t count = found == tags.end() ? 0 : found->second.size();
        lua_createtable(state, static_cast<int>(count), 0);
        int index = 1;
        if (found != tags.end())
            for (const std::string& tag : found->second)
            {
                lua_pushlstring(state, tag.data(), tag.size());
                lua_rawseti(state, -2, index++);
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
    if ((method == "MoveTo" || method == "moveTo"))
    {
        Value value;
        std::string error;
        if (!readValue(state, 2, value, error) || !std::holds_alternative<Vector3>(value))
            return raiseLuaError(state, "MoveTo expects a Vector3");
        const Vector3 goal = std::get<Vector3>(value);

        // A Humanoid walks; a Model or part is repositioned. Roblox's
        // Humanoid:MoveTo returns immediately and the character travels over
        // the following frames, firing MoveToFinished when it arrives.
        if (self->isA("Humanoid"))
        {
            WalkState walk;
            walk.humanoid = self;
            walk.goal = goal;
            walk.active = true;
            walks[self->id()] = walk;
            self->setProperty("WalkToPoint", goal);
            return 0;
        }

        CFrame frame;
        frame.position = goal;
        self->setProperty(self->isA("Model") ? "WorldPivot" : "CFrame", frame);
        return 0;
    }
    // ---- WorldRoot spatial queries -------------------------------------
    //
    // Parts are axis-aligned boxes here: this host models Size and a CFrame
    // position but not orientation, so the overlap test is an AABB test. That
    // is exact for unrotated parts, which is what a detection probe builds, and
    // is documented rather than presented as a full physics query.
    if (method == "GetPartBoundsInBox" || method == "GetPartBoundsInRadius"
        || method == "GetPartsInPart")
    {
        const auto centreOf = [&](const std::shared_ptr<Instance>& part) {
            const Value* value = part ? part->property("CFrame") : nullptr;
            return value ? valueToCFrame(*value).position : Vector3{};
        };
        const auto sizeOf = [&](const std::shared_ptr<Instance>& part) {
            const Value* value = part ? part->property("Size") : nullptr;
            return value ? valueToVector3(*value) : Vector3{};
        };

        Vector3 centre;
        // The query box carries an ORIENTATION as well as a centre. Ignoring it
        // made a rotated query box behave as its axis-aligned bounds.
        std::array<double, 9> basis{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
        Vector3 half;
        std::shared_ptr<Instance> subject;
        if (method == "GetPartBoundsInBox")
        {
            ValueBox* box = requireValueBox(state, 2);
            const auto* frame = std::get_if<CFrame>(&box->value);
            if (!frame)
                return raiseLuaTypeError(state, 2, "CFrame");
            centre = frame->position;
            basis = frame->rotation;
            const Vector3 size = checkVector3(state, 3);
            half = Vector3{size.x / 2.0, size.y / 2.0, size.z / 2.0};
        }
        else if (method == "GetPartBoundsInRadius")
        {
            centre = checkVector3(state, 2);
            const double radius = luaL_checknumber(state, 3);
            half = Vector3{radius, radius, radius};
        }
        else
        {
            subject = readInstance(state, 2);
            centre = centreOf(subject);
            if (const Value* value = subject ? subject->property("CFrame") : nullptr)
                basis = valueToCFrame(*value).rotation;
            const Vector3 size = sizeOf(subject);
            half = Vector3{size.x / 2.0, size.y / 2.0, size.z / 2.0};
        }

        // The OverlapParams, if one was passed. Ignoring it made every query
        // answer the whole workspace, so a filtered query and an unfiltered one
        // could not be told apart.
        const int paramsIndex = method == "GetPartsInPart" ? 3 : 4;
        bool include = false;              // Exclude is the default mode
        bool filtered = false;             // was a list given at all
        std::vector<const Instance*> listed;
        std::size_t maxParts = 0;
        bool respectCanCollide = false;
        if (RecordBox* params = testRecordBox(state, paramsIndex);
            params && (params->typeName == "OverlapParams"
                       || params->typeName == "RaycastParams"))
        {
            for (const RecordField& field : params->fields)
            {
                if (field.name == "FilterType")
                {
                    if (const auto* item = std::get_if<EnumValue>(&field.value))
                        include = item->itemName == "Include";
                }
                else if (field.name == "RespectCanCollide")
                {
                    if (const auto* flag = std::get_if<bool>(&field.value))
                        respectCanCollide = *flag;
                }
                else if (field.name == "MaxParts")
                {
                    if (const auto* count = std::get_if<double>(&field.value))
                        if (*count > 0.0)
                            maxParts = static_cast<std::size_t>(*count);
                }
            }
            // The list lives beside the record, so it is read back through Lua.
            lua_getfield(state, LUA_REGISTRYINDEX, kRecordTableFieldsKey);
            if (lua_istable(state, -1))
            {
                lua_pushlightuserdata(state, params);
                lua_rawget(state, -2);
                if (lua_istable(state, -1))
                {
                    lua_getfield(state, -1, "FilterDescendantsInstances");
                    if (lua_istable(state, -1))
                    {
                        filtered = true;
                        const int count = static_cast<int>(lua_objlen(state, -1));
                        for (int index = 1; index <= count; ++index)
                        {
                            lua_rawgeti(state, -1, index);
                            if (const std::shared_ptr<Instance> entry = readInstance(state, -1))
                                listed.push_back(entry.get());
                            lua_pop(state, 1);
                        }
                    }
                    lua_pop(state, 1);
                }
                lua_pop(state, 1);
            }
            lua_pop(state, 1);
        }

        // An instance is filtered by itself OR by any of its ancestors, which is
        // what "FilterDescendantsInstances" means.
        const auto isListed = [&](const std::shared_ptr<Instance>& part) {
            for (const Instance* at = part.get(); at != nullptr; at = at->parent().get())
                if (std::find(listed.begin(), listed.end(), at) != listed.end())
                    return true;
            return false;
        };

        std::vector<std::shared_ptr<Instance>> hits;
        for (const std::shared_ptr<Instance>& part : model.root()->descendants())
        {
            if (!part || !part->isA("BasePart") || part == subject)
                continue;
            // *** CanQuery DOES NOT GATE THE BOUNDS QUERIES. *** This host skipped
            // any part with CanQuery=false, and a client returns it: with the flag
            // cleared on one of four parts a client still answers all four.
            // Measured, RBX_20. The casts keep their own CanQuery gate.
            //
            // RespectCanCollide, by contrast, IS honoured and was ignored here --
            // with it set and CanCollide cleared on one part, a client drops that
            // part and this host kept it.
            if (respectCanCollide)
                if (const Value* canCollide = part->property("CanCollide"))
                    if (const bool* flag = std::get_if<bool>(canCollide); flag && !*flag)
                        continue;
            // An Include filter with an empty list matches nothing -- it is a
            // list of what to keep, and it keeps none of it.
            if (filtered && include != isListed(part))
                continue;
            const Vector3 other = centreOf(part);
            const Vector3 size = sizeOf(part);
            // *** ORIENTED boxes, by the separating-axis test. *** Both the query
            // box and the part carry a rotation, and comparing axis-aligned
            // extents made a rotated thin part a much bigger target than it is:
            // a probe placed beside a 45-degree bar hit it here and misses on a
            // client. Measured, RBX_20.
            //
            // Fifteen candidate axes: the three faces of each box and the nine
            // cross products of their edges. A gap on any one of them means no
            // overlap. Parallel edges give a zero-length cross product, which is
            // skipped rather than normalised.
            std::array<double, 9> otherBasis{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
            if (const Value* value = part->property("CFrame"))
                otherBasis = valueToCFrame(*value).rotation;
            const Vector3 otherHalf{size.x / 2.0, size.y / 2.0, size.z / 2.0};
            const auto axisOf = [](const std::array<double, 9>& r, int column) {
                return Vector3{r[column], r[column + 3], r[column + 6]};
            };
            const auto dot = [](const Vector3& a, const Vector3& b) {
                return a.x * b.x + a.y * b.y + a.z * b.z;
            };
            const auto cross = [](const Vector3& a, const Vector3& b) {
                return Vector3{a.y * b.z - a.z * b.y,
                               a.z * b.x - a.x * b.z,
                               a.x * b.y - a.y * b.x};
            };
            const Vector3 delta{other.x - centre.x, other.y - centre.y, other.z - centre.z};
            const std::array<Vector3, 3> queryAxes{axisOf(basis, 0), axisOf(basis, 1),
                                                   axisOf(basis, 2)};
            const std::array<Vector3, 3> partAxes{axisOf(otherBasis, 0), axisOf(otherBasis, 1),
                                                  axisOf(otherBasis, 2)};
            const std::array<double, 3> queryHalf{half.x, half.y, half.z};
            const std::array<double, 3> partHalf{otherHalf.x, otherHalf.y, otherHalf.z};
            const auto separated = [&](const Vector3& axis) {
                const double length = std::sqrt(dot(axis, axis));
                if (length < 1e-9)
                    return false;   // parallel edges span no candidate axis
                double reach = 0.0;
                for (int k = 0; k < 3; ++k)
                    reach += queryHalf[k] * std::fabs(dot(queryAxes[k], axis))
                           + partHalf[k] * std::fabs(dot(partAxes[k], axis));
                return std::fabs(dot(delta, axis)) > reach + 1e-9;
            };
            bool overlaps = true;
            for (int k = 0; k < 3 && overlaps; ++k)
            {
                if (separated(queryAxes[k]) || separated(partAxes[k]))
                    overlaps = false;
            }
            for (int a = 0; a < 3 && overlaps; ++a)
                for (int b = 0; b < 3 && overlaps; ++b)
                    if (separated(cross(queryAxes[a], partAxes[b])))
                        overlaps = false;
            if (!overlaps)
                continue;
            hits.push_back(part);
            if (maxParts != 0 && hits.size() >= maxParts)
                break;
        }
        pushInstanceArray(state, hits);
        return 1;
    }

    // Camera projection. A sample that draws an ESP calls this every frame and
    // stopped on "WorldToViewportPoint is not a valid member of Camera", which
    // no client answers -- the API dump lists it with Security None.
    //
    // This is the real perspective projection, not a stub, because every input
    // it needs is already modelled: the Camera carries CFrame, FieldOfView and
    // ViewportSize, so answering a constant would be a worse lie than the error
    // it replaces. Roblox's camera looks down its own -Z with +Y up, and
    // FieldOfView is the VERTICAL angle in degrees, so the horizontal extent
    // follows from the viewport's aspect ratio.
    //
    // Returns (Vector3 position, bool onScreen). Z is the depth in studs along
    // the view direction and stays NEGATIVE behind the camera, which is what
    // callers test; onScreen additionally requires the point to land inside the
    // viewport rectangle. VIEWPORT coordinates, so no GUI inset is applied --
    // that is WorldToScreenPoint's job and it is a separate member.
    // TextBox focus. Nothing in this host takes keyboard focus, so the honest
    // answer is false -- and false is what a client answers for a TextBox the
    // user has not clicked into, which is every TextBox here.
    if (method == "IsFocused")
    {
        lua_pushboolean(state, 0);
        return 1;
    }
    // Layout passes. This host does not render, so there is nothing to lay
    // out; accepting them and doing nothing is what lets a GUI finish
    // building, where raising stopped it mid-construction.
    if (method == "ApplyLayout" || method == "SetCustomSortFunction"
        || method == "ResetScrollVelocity")
        return 0;
    if (method == "GetScrollVelocity")
    {
        pushValue(state, Vector2{0.0, 0.0});
        return 1;
    }

    if (method == "WorldToViewportPoint" && self && self->className() == "Camera")
    {
        const Vector3 world = checkVector3(state, 2);
        const Value* cframeValue = self->property("CFrame");
        const CFrame camera = cframeValue ? valueToCFrame(*cframeValue) : CFrame{};
        const Value* viewportValue = self->property("ViewportSize");
        const Vector2 viewport = viewportValue ? valueToVector2(*viewportValue)
                                               : Vector2{1280.0, 720.0};
        const Value* fovValue = self->property("FieldOfView");
        const double fov = fovValue ? valueToNumber(*fovValue, 70.0) : 70.0;

        // World offset expressed in the camera's own axes. The rotation array is
        // row-major with the basis vectors in its COLUMNS, so projecting onto an
        // axis is a dot with that column.
        const Vector3 d{world.x - camera.position.x,
                        world.y - camera.position.y,
                        world.z - camera.position.z};
        const auto& m = camera.rotation;
        const double localX = d.x * m[0] + d.y * m[3] + d.z * m[6];
        const double localY = d.x * m[1] + d.y * m[4] + d.z * m[7];
        const double localZ = d.x * m[2] + d.y * m[5] + d.z * m[8];
        const double depth = -localZ;   // looking down -Z

        const double halfHeight = std::tan(fov * 0.5 * 3.14159265358979323846 / 180.0);
        const double aspect = viewport.y != 0.0 ? viewport.x / viewport.y : 1.0;
        // Behind the camera (or exactly on the plane) there is no projection;
        // Roblox still returns a point, so divide by the magnitude and let the
        // sign of depth carry the "behind" information.
        const double scale = depth != 0.0 ? depth : 1e-6;
        const double ndcX = localX / (scale * halfHeight * aspect);
        const double ndcY = localY / (scale * halfHeight);
        const double screenX = (ndcX * 0.5 + 0.5) * viewport.x;
        const double screenY = (0.5 - ndcY * 0.5) * viewport.y;

        const bool onScreen = depth > 0.0 && screenX >= 0.0 && screenX <= viewport.x
                              && screenY >= 0.0 && screenY <= viewport.y;
        pushValue(state, Vector3{screenX, screenY, depth});
        lua_pushboolean(state, onScreen ? 1 : 0);
        return 2;
    }

    if (method == "Raycast" || method == "Blockcast" || method == "Spherecast"
        || method == "Shapecast")
    {
        // Cast against the same boxes the bounds queries use. Answering nil
        // unconditionally was defensible while there was no geometry to hit, but
        // the overlap queries model parts as boxes, so the geometry is there and
        // a cast that never hits anything is a tell rather than a limitation.
        //
        // Rotation is not modelled here, exactly as it is not for the overlap
        // queries: a part is its axis-aligned box. A rotated thin part is
        // therefore a bigger target here than on a client.
        const auto centreOf = [&](const std::shared_ptr<Instance>& part) {
            const Value* value = part ? part->property("CFrame") : nullptr;
            return value ? valueToCFrame(*value).position : Vector3{};
        };
        const auto sizeOf = [&](const std::shared_ptr<Instance>& part) {
            const Value* value = part ? part->property("Size") : nullptr;
            return value ? valueToVector3(*value) : Vector3{};
        };

        // Origin, direction, and the swept shape's own half-extent. A swept box
        // or sphere is a ray against every target grown by that half-extent,
        // which is exact for boxes and the enclosing box for a sphere.
        Vector3 origin;
        Vector3 direction;
        Vector3 grow;
        std::shared_ptr<Instance> subject;
        int paramsIndex = 4;
        if (method == "Raycast")
        {
            origin = checkVector3(state, 2);
            direction = checkVector3(state, 3);
        }
        else if (method == "Blockcast")
        {
            ValueBox* box = requireValueBox(state, 2);
            const auto* frame = std::get_if<CFrame>(&box->value);
            if (!frame)
                return raiseLuaTypeError(state, 2, "CFrame");
            origin = frame->position;
            const Vector3 size = checkVector3(state, 3);
            grow = Vector3{size.x / 2.0, size.y / 2.0, size.z / 2.0};
            direction = checkVector3(state, 4);
            paramsIndex = 5;
        }
        else if (method == "Spherecast")
        {
            origin = checkVector3(state, 2);
            const double radius = luaL_checknumber(state, 3);
            grow = Vector3{radius, radius, radius};
            direction = checkVector3(state, 4);
            paramsIndex = 5;
        }
        else
        {
            subject = readInstance(state, 2);
            origin = centreOf(subject);
            const Vector3 size = sizeOf(subject);
            grow = Vector3{size.x / 2.0, size.y / 2.0, size.z / 2.0};
            direction = checkVector3(state, 3);
        }

        bool include = false;
        bool filtered = false;
        std::vector<const Instance*> listed;
        if (RecordBox* params = testRecordBox(state, paramsIndex);
            params && (params->typeName == "RaycastParams"
                       || params->typeName == "OverlapParams"))
        {
            for (const RecordField& field : params->fields)
                if (field.name == "FilterType")
                    if (const auto* item = std::get_if<EnumValue>(&field.value))
                        include = item->itemName == "Include";
            lua_getfield(state, LUA_REGISTRYINDEX, kRecordTableFieldsKey);
            if (lua_istable(state, -1))
            {
                lua_pushlightuserdata(state, params);
                lua_rawget(state, -2);
                if (lua_istable(state, -1))
                {
                    lua_getfield(state, -1, "FilterDescendantsInstances");
                    if (lua_istable(state, -1))
                    {
                        filtered = true;
                        const int count = static_cast<int>(lua_objlen(state, -1));
                        for (int index = 1; index <= count; ++index)
                        {
                            lua_rawgeti(state, -1, index);
                            if (const std::shared_ptr<Instance> entry = readInstance(state, -1))
                                listed.push_back(entry.get());
                            lua_pop(state, 1);
                        }
                    }
                    lua_pop(state, 1);
                }
                lua_pop(state, 1);
            }
            lua_pop(state, 1);
        }
        const auto isListed = [&](const std::shared_ptr<Instance>& part) {
            for (const Instance* at = part.get(); at != nullptr; at = at->parent().get())
                if (std::find(listed.begin(), listed.end(), at) != listed.end())
                    return true;
            return false;
        };

        // Slab method. The ray is origin + t * direction for t in [0, 1], so a
        // hit's Distance is that fraction of the direction's length -- which is
        // why the direction carries the range rather than being normalised.
        std::shared_ptr<Instance> hit;
        double nearest = 0.0;
        int nearestAxis = 0;
        double nearestSign = 0.0;
        for (const std::shared_ptr<Instance>& part : model.root()->descendants())
        {
            if (!part || !part->isA("BasePart") || part == subject)
                continue;
            if (filtered && include != isListed(part))
                continue;
            if (const Value* canQuery = part->property("CanQuery"))
                if (const bool* flag = std::get_if<bool>(canQuery); flag && !*flag)
                    continue;

            const Vector3 centre = centreOf(part);
            const Vector3 size = sizeOf(part);
            const double half[3] = {size.x / 2.0 + grow.x, size.y / 2.0 + grow.y,
                                    size.z / 2.0 + grow.z};
            const double middle[3] = {centre.x, centre.y, centre.z};
            const double from[3] = {origin.x, origin.y, origin.z};
            const double along[3] = {direction.x, direction.y, direction.z};

            // Starts below zero, not at it: a ray whose origin is already
            // INSIDE the box never crosses an entry surface, and reporting that
            // as a hit at distance zero would make every cast from inside a part
            // -- the character's own root part, most of the time -- return that
            // part and nothing beyond it.
            double entry = -std::numeric_limits<double>::infinity();
            double exit = 1.0;
            int entryAxis = 0;
            double entrySign = 0.0;
            bool misses = false;
            for (int axis = 0; axis < 3 && !misses; ++axis)
            {
                const double low = middle[axis] - half[axis];
                const double high = middle[axis] + half[axis];
                if (std::fabs(along[axis]) < 1e-12)
                {
                    if (from[axis] < low || from[axis] > high)
                        misses = true;
                    continue;
                }
                double near = (low - from[axis]) / along[axis];
                double far = (high - from[axis]) / along[axis];
                double sign = -1.0;
                if (near > far)
                {
                    std::swap(near, far);
                    sign = 1.0;
                }
                if (near > entry)
                {
                    entry = near;
                    entryAxis = axis;
                    entrySign = sign;
                }
                exit = std::min(exit, far);
                if (entry > exit)
                    misses = true;
            }
            if (misses || entry < 0.0 || entry > 1.0)
                continue;
            if (!hit || entry < nearest)
            {
                hit = part;
                nearest = entry;
                nearestAxis = entryAxis;
                nearestSign = entrySign;
            }
        }

        if (!hit)
        {
            lua_pushnil(state);
            return 1;
        }

        const double length = std::sqrt(direction.x * direction.x
            + direction.y * direction.y + direction.z * direction.z);
        Vector3 normal;
        (nearestAxis == 0 ? normal.x : nearestAxis == 1 ? normal.y : normal.z) = nearestSign;
        Value material = Value{EnumValue{"Material", "Plastic",
            customluau::robloxenums::value("Material", "Plastic")}};
        if (const Value* found = hit->property("Material"))
            if (std::holds_alternative<EnumValue>(*found))
                material = *found;
        pushRecord(state, "RaycastResult", {
            {"Instance", InstanceRef{hit}},
            {"Position", Vector3{origin.x + direction.x * nearest,
                                 origin.y + direction.y * nearest,
                                 origin.z + direction.z * nearest}},
            {"Normal", normal},
            {"Distance", nearest * length},
            {"Material", material},
        });
        return 1;
    }

    if (method == "ArePartsTouchingOthers")
    {
        lua_pushboolean(state, 0);
        return 1;
    }

    // ---- DataStore*Options metadata ------------------------------------
    if (method == "SetMetadata" || method == "GetMetadata")
    {
        if (method == "SetMetadata")
        {
            luaL_checktype(state, 2, LUA_TTABLE);
            lua_pushvalue(state, 2);
            if (const auto existing = optionMetadata.find(self->id());
                existing != optionMetadata.end())
                lua_unref(state, existing->second);
            optionMetadata[self->id()] = lua_ref(state, -1);
            return 0;
        }
        const auto found = optionMetadata.find(self->id());
        if (found == optionMetadata.end())
            lua_newtable(state);
        else
            lua_getref(state, found->second);
        return 1;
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
    // ---- GetMemStats -------------------------------------------------------
    // Obscura reads this off a service (AnimationClipProvider in the traced
    // run) during its environment check and treats a raise as detection.
    //
    // THE CONTRACT IS READ OUT OF OBSCURA ITSELF, not guessed: proto 13 of the
    // recovered v4.0 disassembly (work/obscura/recovered) does
    //
    //     FORIN_LOOP over the returned table
    //       type(key)   == "string"   (instr 76-84)
    //       type(value) == "number"   (instr 42-32)
    //       a counter incremented per entry (instr 22-25)
    //
    // so it must be a NON-EMPTY map of string -> number. An empty table passes
    // both type tests vacuously and still fails, which is what was measured.
    // The tag names below are ordinary Roblox memory-stat categories; only
    // their types and non-emptiness are load-bearing.
    if (method == "GetMemStats")
    {
        static const struct { const char* tag; double mb; } kMemStats[] = {
            {"Internal", 12.0}, {"HttpCache", 1.0}, {"Instances", 8.0},
            {"Signals", 2.0}, {"LuaHeap", 16.0}, {"Script", 4.0},
            {"PhysicsCollision", 3.0}, {"PhysicsParts", 5.0},
            {"GraphicsTexture", 24.0}, {"GraphicsMeshParts", 6.0},
        };
        lua_newtable(state);
        for (const auto& row : kMemStats)
        {
            lua_pushnumber(state, row.mb);
            lua_setfield(state, -2, row.tag);
        }
        return 1;
    }

    // ---- DataStoreService --------------------------------------------------
    //
    // *** BOTH REFUSALS ARE MEASURED, AND THEY NAME DIFFERENT THINGS. ***
    // Captured 2026-08-30 (probe VELOIX2) against a real client:
    //
    //     GetDataStore("")           DataStore name can't be empty string
    //     GetDataStore("test", "")   DataStore scope can't be empty string
    //     GetDataStore("test")       answers an Instance, ClassName "DataStore",
    //                                Name = the store's name
    //
    // The third is the one that matters most: a sample reads GetDataStore and
    // this host raised "GetDataStore is not a valid member of DataStoreService",
    // which no client ever says.
    if (self->className() == "DataStoreService"
        && (method == "GetDataStore" || method == "GetOrderedDataStore"))
    {
        // *** DATASTORES ARE SERVER-ONLY. *** Adding GetDataStore made this host
        // accept the call on a CLIENT too, and an anti-tamper sample caught it
        // immediately -- its check passes only when the call RAISES, so a
        // working DataStore in a LocalScript is itself the tell.
        //
        // *** THIS MESSAGE IS NOT MEASURED. *** The capture ran in Studio's edit
        // context, which is server-side and where the call is accepted, so the
        // client-side text could not be captured there -- confirming it needs a
        // Play-mode run at LocalScript level. The wording below is the sample's
        // own expected string, which is the best evidence available and is at
        // least the right shape; treat it as unverified until captured.
        const bool onClient = config.clientContext || config.executor;
        if (onClient)
            return raiseBareLuaError(state, "DataStore can't be accessed from client");
        const std::string name = luaL_checkstring(state, 2);
        if (name.empty())
            return raiseBareLuaError(state, "DataStore name can't be empty string");
        std::string scope = "global";
        if (!lua_isnoneornil(state, 3))
        {
            scope = luaL_checkstring(state, 3);
            if (scope.empty())
                return raiseBareLuaError(state, "DataStore scope can't be empty string");
        }
        const bool ordered = method == "GetOrderedDataStore";
        const std::string className = ordered ? "OrderedDataStore" : "DataStore";
        const std::string cacheKey = className + "" + name + "" + scope;
        auto found = dataStoreObjects.find(cacheKey);
        if (found == dataStoreObjects.end())
        {
            std::shared_ptr<Instance> store = model.createInstance(className);
            store->setName(name);
            dataStoreKeys[store.get()] = name + "" + scope;
            found = dataStoreObjects.emplace(cacheKey, store).first;
        }
        pushInstance(state, found->second);
        return 1;
    }

    // The store methods themselves. *** THEIR RETURN SHAPES ARE NOT MEASURED,
    // AND THAT IS NOT FOR WANT OF TRYING. *** The capture ran in Studio, where
    // every one of them refuses:
    //
    //     SetAsync  403: Cannot write to DataStore from studio if API access is
    //               not enabled.
    //     GetAsync  502: API Services rejected request with error. Error code: 7
    //               Reason: Studio access to APIs is not allowed.
    //
    // So what a client answers on SUCCESS is unknown here. What IS measured is
    // that all seven exist and are functions, and that reading them off the
    // store must not raise -- which is what a sample checks. The behaviour below
    // is the one a real game SERVER has (a working key-value store), chosen
    // because an emulator that accepts a write and loses it would be worse than
    // one that refuses, and refusing is Studio's behaviour rather than a game's.
    // If a sample turns out to compare the 403/502 text, this is the place to
    // change, and the exact strings are above.
    if (self->isA("GlobalDataStore")
        && (method == "SetAsync" || method == "GetAsync" || method == "RemoveAsync"
            || method == "IncrementAsync" || method == "UpdateAsync"
            || method == "GetVersionAsync" || method == "ListKeysAsync"))
    {
        const auto keyed = dataStoreKeys.find(self.get());
        const std::string storeKey =
            keyed == dataStoreKeys.end() ? self->name() : keyed->second;
        auto& bucket = dataStores[storeKey];

        if (method == "ListKeysAsync")
        {
            // A client answers a DataStoreKeyPages object. Its shape is not
            // captured, so this answers an empty table rather than inventing a
            // pages API that a script would then call methods on and get a
            // different wrong answer from.
            lua_newtable(state);
            return 1;
        }

        const std::string key = luaL_checkstring(state, 2);
        const auto found = bucket.find(key);

        if (method == "GetAsync" || method == "GetVersionAsync")
        {
            if (found == bucket.end())
                lua_pushnil(state);
            else
                lua_getref(state, found->second);
            return 1;
        }
        if (method == "SetAsync")
        {
            if (found != bucket.end())
                lua_unref(state, found->second);
            lua_pushvalue(state, 3);
            bucket[key] = lua_ref(state, -1);
            lua_pop(state, 1);
            return 0;
        }
        if (method == "RemoveAsync")
        {
            if (found == bucket.end())
            {
                lua_pushnil(state);
                return 1;
            }
            lua_getref(state, found->second);
            lua_unref(state, found->second);
            bucket.erase(key);
            return 1;
        }
        if (method == "IncrementAsync")
        {
            const double delta = lua_isnoneornil(state, 3) ? 1.0 : luaL_checknumber(state, 3);
            double current = 0.0;
            if (found != bucket.end())
            {
                lua_getref(state, found->second);
                current = lua_tonumber(state, -1);
                lua_pop(state, 1);
                lua_unref(state, found->second);
            }
            const double updated = current + delta;
            lua_pushnumber(state, updated);
            lua_pushvalue(state, -1);
            bucket[key] = lua_ref(state, -1);
            lua_pop(state, 1);
            return 1;
        }
        // UpdateAsync(key, transform): the transform sees the old value and its
        // result becomes the new one. A nil result leaves the value alone, which
        // is how Roblox documents an aborted update.
        luaL_checktype(state, 3, LUA_TFUNCTION);
        lua_pushvalue(state, 3);
        if (found == bucket.end())
            lua_pushnil(state);
        else
            lua_getref(state, found->second);
        lua_pushnil(state);   // the DataStoreKeyInfo second argument
        lua_call(state, 2, 1);
        if (lua_isnil(state, -1))
        {
            lua_pop(state, 1);
            if (found == bucket.end())
                lua_pushnil(state);
            else
                lua_getref(state, found->second);
            return 1;
        }
        if (found != bucket.end())
            lua_unref(state, found->second);
        lua_pushvalue(state, -1);
        bucket[key] = lua_ref(state, -1);
        lua_pop(state, 1);
        return 1;
    }

    // ---- MemStorageService -------------------------------------------------
    if (self->className() == "MemStorageService"
        && (method == "SetItem" || method == "GetItem"
            || method == "HasItem" || method == "RemoveItem"))
    {
        const std::string key = luaL_checkstring(state, 2);
        if (method == "SetItem")
        {
            memStorage[key] = luaL_checkstring(state, 3);
            return 0;
        }
        if (method == "HasItem")
        {
            lua_pushboolean(state, memStorage.count(key) != 0);
            return 1;
        }
        if (method == "RemoveItem")
        {
            memStorage.erase(key);
            return 0;
        }
        // GetItem on a key that was never set: this host answers the empty string.
        //
        // *** MEASURED 2026-08-30 (probe UNMEASURED1), and the answer does not
        // settle this. *** At plugin level a client refuses the call outright:
        //     The current thread cannot call 'GetItem' (lacking capability RobloxScript)
        // So MemStorageService is capability-gated and nothing at ordinary script
        // level ever sees a value, let alone the never-set case. Matching that
        // would mean modelling the capability system for one service, and would
        // make every MemStorage call fail rather than answer -- a bigger change
        // than the gap it closes. Left answering plainly, now for a stated reason
        // rather than for want of a measurement.
        const auto found = memStorage.find(key);
        const std::string value = found == memStorage.end() ? std::string() : found->second;
        lua_pushlstring(state, value.data(), value.size());
        return 1;
    }

    // ---- PhysicsService collision groups -----------------------------------
    if (self->className() == "PhysicsService")
    {
        const auto registered = [this](const std::string& name) {
            return std::find(collisionGroups.begin(), collisionGroups.end(), name)
                != collisionGroups.end();
        };
        const auto pairKey = [](std::string a, std::string b) {
            if (b < a) std::swap(a, b);
            // *** THE SEPARATOR HAS TO BE A std::string. *** This was
            // `a + "<NUL>" + b` with a RAW NUL byte in the literal, and
            // `std::string + const char*` measures the pointer with
            // strlen -- which is 0 for a literal that begins with NUL. So
            // nothing was appended and the key was just a + b:
            //     pairKey("ab","c") == pairKey("a","bc") == "abc"
            // Setting one pair's collidability silently changed the
            // other's. Measured: CollisionGroupSetCollidable("ab","c",false)
            // also reported ("a","bc") as non-collidable.
            //
            // The raw NUL also made every text tool treat this file as
            // BINARY -- grep refused to print matches from it -- which is
            // how the bug stayed invisible.
            return a + std::string(1, '\0') + b;
        };
        if (method == "GetMaxCollisionGroups")
        {
            lua_pushinteger(state, 32);
            return 1;
        }
        if (method == "RegisterCollisionGroup")
        {
            const std::string name = luaL_checkstring(state, 2);
            if (registered(name))
                return raiseBareLuaError(state, "CollisionGroup " + name + " already exists");
            if (collisionGroups.size() >= 32)
                return raiseBareLuaError(state, "Maximum number of collision groups reached");
            collisionGroups.push_back(name);
            return 0;
        }
        if (method == "UnregisterCollisionGroup")
        {
            const std::string name = luaL_checkstring(state, 2);
            // Default is permanent on a client.
            if (name == "Default") return 0;
            collisionGroups.erase(
                std::remove(collisionGroups.begin(), collisionGroups.end(), name),
                collisionGroups.end());
            return 0;
        }
        if (method == "IsCollisionGroupRegistered")
        {
            lua_pushboolean(state, registered(luaL_checkstring(state, 2)));
            return 1;
        }
        if (method == "GetRegisteredCollisionGroups")
        {
            lua_createtable(state, static_cast<int>(collisionGroups.size()), 0);
            int index = 1;
            for (const std::string& name : collisionGroups)
            {
                lua_createtable(state, 0, 2);
                lua_pushlstring(state, name.data(), name.size());
                lua_setfield(state, -2, "name");
                lua_pushinteger(state, index - 1);
                lua_setfield(state, -2, "mask");
                lua_rawseti(state, -2, index++);
            }
            return 1;
        }
        if (method == "CollisionGroupSetCollidable")
        {
            const std::string a = luaL_checkstring(state, 2);
            const std::string b = luaL_checkstring(state, 3);
            luaL_checkany(state, 4);
            collisionGroupPairs[pairKey(a, b)] = lua_toboolean(state, 4) != 0;
            return 0;
        }
        if (method == "CollisionGroupsAreCollidable")
        {
            const std::string a = luaL_checkstring(state, 2);
            const std::string b = luaL_checkstring(state, 3);
            const auto found = collisionGroupPairs.find(pairKey(a, b));
            // Groups collide by default until told otherwise.
            lua_pushboolean(state, found == collisionGroupPairs.end() ? 1 : (found->second ? 1 : 0));
            return 1;
        }
    }

    if ((method == "GetPlayers" || method == "getPlayers" || method == "players"))
    {
        std::vector<std::shared_ptr<Instance>> players;
        for (const std::shared_ptr<Instance>& child : self->children())
            if (child->isA("Player")) players.push_back(child);
        pushInstanceArray(state, players);
        return 1;
    }
    // *** GetCharacterAppearanceInfoAsync -- CAPTURED, NOT INVENTED. *** An
    // anti-tamper sample reads it and checks the shape in detail: every asset
    // must have a numeric id, a string name, and an assetType TABLE with a
    // string name. It was absent, so the read raised and the sample "detected".
    //
    // Captured 2026-08-30 (Studio harness, probes VELOIX1/2/3) from a real
    // client for userId 1 -- all 17 assets with their real ids, version ids and
    // asset types, the six bodyColors ids, the six bodyColor3s, and the scales.
    // Inventing this was the alternative and would have been wrong in every
    // number; the sample only checks types, but a stricter one checks values.
    //
    // *** THE SAME ANSWER IS GIVEN FOR EVERY userId. *** A client fetches the
    // requested user's avatar over the web; this host is offline, so it answers
    // the one avatar it has a capture for. A sample that asks for two different
    // users and compares would see through that -- it is a known limit, not an
    // oversight, and the fix is another capture rather than a guess.
    if (self->className() == "Players" && method == "GetCharacterAppearanceInfoAsync")
    {
        // A plain 1 is a DOUBLE in Luau, and luaL_checkinteger64 refused it with
        // "integer expected, got number" -- a message no client produces here,
        // and the sample passes exactly that literal. Any number is accepted.
        luaL_checknumber(state, 2);
        struct Asset
        {
            long long id;
            long long currentVersionId;
            int typeId;
            const char* typeName;
            const char* name;
        };
        static constexpr Asset kAssets[] = {
            {301811432LL, 10151325111LL, 12, "Pants", "Oakley Pants"},
            {607702162LL, 1171146069LL, 8, "Hat", "Roblox Baseball Cap"},
            {607785314LL, 955993454LL, 11, "Shirt", "ROBLOX Jacket"},
            {2510230574LL, 13806699923LL, 48, "ClimbAnimation", "Rthro Climb"},
            {2510233257LL, 13806699941LL, 50, "FallAnimation", "Rthro Fall"},
            {2510235063LL, 17686818829LL, 51, "IdleAnimation", "Rthro Idle"},
            {2510236649LL, 13806699943LL, 52, "JumpAnimation", "Rthro Jump"},
            {2510238627LL, 13806699940LL, 53, "RunAnimation", "Rthro Run"},
            {2510240941LL, 13806699946LL, 54, "SwimAnimation", "Rthro Swim"},
            {2510242378LL, 13806699951LL, 55, "WalkAnimation", "Rthro Walk"},
            {10638267973LL, 39165652861187LL, 79, "DynamicHead", "Stevie Standard - Head"},
            {10647852134LL, 70169831179700LL, 78, "MoodAnimation", "DefaultFallBackMood"},
            {12995014400LL, 16754708924LL, 29, "LeftArm", "Man - Left Arm"},
            {12995015868LL, 16754710931LL, 30, "LeftLeg", "Man - Left Leg"},
            {12995017412LL, 16754713361LL, 28, "RightArm", "Man - Right Arm"},
            {12995018829LL, 16754715470LL, 31, "RightLeg", "Man - Right Leg"},
            {12995020128LL, 16754717279LL, 27, "Torso", "Man - Torso"},
        };

        lua_newtable(state);

        lua_newtable(state);
        int index = 1;
        for (const Asset& asset : kAssets)
        {
            lua_newtable(state);
            lua_pushnumber(state, static_cast<double>(asset.id));
            lua_setfield(state, -2, "id");
            lua_pushnumber(state, static_cast<double>(asset.currentVersionId));
            lua_setfield(state, -2, "currentVersionId");
            lua_pushstring(state, asset.name);
            lua_setfield(state, -2, "name");
            lua_newtable(state);
            lua_pushnumber(state, asset.typeId);
            lua_setfield(state, -2, "id");
            lua_pushstring(state, asset.typeName);
            lua_setfield(state, -2, "name");
            lua_setfield(state, -2, "assetType");
            lua_rawseti(state, -2, index++);
        }
        lua_setfield(state, -2, "assets");

        // The six colour ids, and the six Color3s beside them. Both are present
        // on a client; bodyColor3s is the newer spelling and neither replaces
        // the other.
        // *** THE CHANNELS ARE n/255, NOT THE PRINTED DECIMALS. *** Typing the
        // captured 0.050980 back in loses a digit: the real channel is 13/255 =
        // 0.05098039..., which prints as 0.0509804, while 0.050980 prints as
        // 0.05098. The capture shows six significant digits because that is
        // what %g gives, so it is the palette fraction that must be stored.
        // Palette ids 194 (163,162,165), 102 (110,153,202) and 23 (13,105,172).
        struct BodyColor { const char* idField; int id; const char* colorField;
                           double r, g, b; };
        static constexpr BodyColor kBodyColors[] = {
            {"headColorId",     194, "headColor3",     163 / 255.0, 162 / 255.0, 165 / 255.0},
            {"leftArmColorId",  194, "leftArmColor3",  163 / 255.0, 162 / 255.0, 165 / 255.0},
            {"leftLegColorId",  102, "leftLegColor3",  110 / 255.0, 153 / 255.0, 202 / 255.0},
            {"rightArmColorId", 194, "rightArmColor3", 163 / 255.0, 162 / 255.0, 165 / 255.0},
            {"rightLegColorId", 102, "rightLegColor3", 110 / 255.0, 153 / 255.0, 202 / 255.0},
            {"torsoColorId",     23, "torsoColor3",     13 / 255.0, 105 / 255.0, 172 / 255.0},
        };
        lua_newtable(state);
        for (const BodyColor& row : kBodyColors)
        {
            lua_pushnumber(state, row.id);
            lua_setfield(state, -2, row.idField);
        }
        lua_setfield(state, -2, "bodyColors");
        lua_newtable(state);
        for (const BodyColor& row : kBodyColors)
        {
            pushValue(state, Color3{row.r, row.g, row.b});
            lua_setfield(state, -2, row.colorField);
        }
        lua_setfield(state, -2, "bodyColor3s");

        // bodyType and proportion are 0; the other four are 1.
        static constexpr struct { const char* name; double value; } kScales[] = {
            {"bodyType", 0.0}, {"depth", 1.0}, {"head", 1.0},
            {"height", 1.0}, {"proportion", 0.0}, {"width", 1.0},
        };
        lua_newtable(state);
        for (const auto& row : kScales)
        {
            lua_pushnumber(state, row.value);
            lua_setfield(state, -2, row.name);
        }
        lua_setfield(state, -2, "scales");

        lua_newtable(state);
        lua_setfield(state, -2, "emotes");   // empty on this avatar
        lua_pushstring(state, "R15");
        lua_setfield(state, -2, "playerAvatarType");
        lua_pushboolean(state, 0);
        lua_setfield(state, -2, "defaultShirtApplied");
        lua_pushboolean(state, 0);
        lua_setfield(state, -2, "defaultPantsApplied");
        return 1;
    }

    // MarketplaceService:PromptPremiumPurchase(player). A sample only checks
    // that it IS a function -- typeof(...) == "function" -- and the read raised
    // because the member was absent, killing the script outright rather than
    // failing a check. Measured present on a real client (VELOIX1). Prompting
    // is a UI action with nothing to show here, so it accepts the call and does
    // nothing, which is also what it does for a player who owns Premium.
    if (self->className() == "MarketplaceService" && method == "PromptPremiumPurchase")
    {
        return 0;
    }

    // ---- BasePart physics ----------------------------------------------------
    // Captured 2026-08-31 (probe BASEPART1). These were absent on EVERY part
    // class -- 40 members were missing from Part, Seat and VehicleSeat alike --
    // so they are handled at BasePart level and close the gap on all of them.
    if (self->isA("BasePart"))
    {
        const auto partSize = [&]() -> Vector3 {
            if (const Value* value = self->property("Size"))
                if (const Vector3* size = std::get_if<Vector3>(value))
                    return *size;
            return Vector3{4.0, 1.2, 2.0};
        };
        // *** THE INERTIA TENSOR OF A UNIFORM BOX, AND IT IS EXACT. *** For a
        // box of mass m and size (a, b, c) the diagonal is
        //     Ixx = m(b^2 + c^2)/12,  Iyy = m(a^2 + c^2)/12,  Izz = m(a^2 + b^2)/12
        // Checked against the client's own answers on a default part rather than
        // assumed: AngularAccelerationToTorque(1, 2, 3) came back as
        // 3.0464000701904297, 22.39999771118164, 29.299198150634766, and the
        // formula reproduces the X component EXACTLY. The two methods are exact
        // inverses of each other, which is the other thing that had to hold.
        //
        // *** Y AND Z ARE ~2e-7 OUT, AND THE REASON IS NOT KNOWN. *** Recorded
        // rather than fitted:
        //
        //     AngularAccelerationToTorque(1, 2, 3)
        //       client  3.0464000701904297, 22.39999771118164, 29.299198150634766
        //       here    3.0464000701904297, 22.400001525878906, 29.29920196533203
        //
        // EIGHT precision models were tried -- mass as a double, as float32, as
        // volume x density with the rounding at each of three places, and the
        // whole tensor in float32 versus double -- and NOT ONE reproduces the
        // client's Y. Working backwards, its Iyy is about 11.1999989, which is
        // not the float32 of 11.2 (11.199999809), so the difference is in the
        // MASS the client uses, not in the arithmetic here. That points at the
        // collision geometry rather than the ideal box, and settling it needs a
        // capture of Mass at full precision alongside these, which is a separate
        // measurement. The form of the tensor is right; the last two digits are
        // not, and the test asserts only what is verified.
        const auto inertia = [&]() -> Vector3 {
            const Vector3 size = partSize();
            double mass = 0.0;
            if (const Value* value = self->property("Mass"))
                if (const double* found = std::get_if<double>(value))
                    mass = *found;
            const double a = size.x, b = size.y, c = size.z;
            return Vector3{mass * (b * b + c * c) / 12.0,
                           mass * (a * a + c * c) / 12.0,
                           mass * (a * a + b * b) / 12.0};
        };

        if (method == "GetRootPart")
        {
            // A part with no assembly is its own root -- measured.
            pushInstance(state, self);
            return 1;
        }
        if (method == "CanSetNetworkOwnership")
        {
            lua_pushboolean(state, 0);
            return 1;
        }
        if (method == "GetNetworkOwner" || method == "GetNetworkOwnershipAuto")
        {
            // *** MEASURED REFUSAL, note the trailing full stop. *** A client
            // refused both in the captured context. What a real game SERVER
            // answers is NOT captured -- the probe ran at plugin level -- so if
            // a sample calls these under --roblox server and expects a value,
            // this is the line to revisit.
            return raiseBareLuaError(state,
                "Network Ownership API can only be called from the Server.");
        }
        if (method == "GetVelocityAtPosition" || method == "CanCollideWith")
        {
            if (lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");
            if (method == "CanCollideWith")
            {
                lua_pushboolean(state, 1);
                return 1;
            }
            // Nothing here moves, so every point on the part is at rest.
            pushValue(state, Vector3{});
            return 1;
        }
        if (method == "GetClosestPointOnSurface")
        {
            if (lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");
            const Vector3 point = checkVector3(state, 2);
            const Vector3 size = partSize();
            Vector3 origin{};
            if (const Value* value = self->property("Position"))
                if (const Vector3* found = std::get_if<Vector3>(value))
                    origin = *found;
            // Clamped to the box's half extents. Measured: a default 4 x 1.2 x 2
            // part at the origin answers 2, 0.6, 1 for the point (10, 10, 10),
            // which is the corner. Rotation is NOT applied -- an unrotated part
            // is what this host ever has, and applying a rotation this model
            // does not track would be worse than the axis-aligned answer.
            const auto clamp = [](double v, double half) {
                return v < -half ? -half : (v > half ? half : v);
            };
            pushValue(state, Vector3{
                origin.x + clamp(point.x - origin.x, size.x / 2.0),
                origin.y + clamp(point.y - origin.y, size.y / 2.0),
                origin.z + clamp(point.z - origin.z, size.z / 2.0)});
            return 1;
        }
        if (method == "TorqueToAngularAcceleration"
            || method == "AngularAccelerationToTorque")
        {
            if (lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");
            const Vector3 input = checkVector3(state, 2);
            const Vector3 i = inertia();
            const bool toTorque = method == "AngularAccelerationToTorque";
            const auto apply = [&](double v, double moment) {
                if (toTorque)
                    return static_cast<double>(static_cast<float>(v * moment));
                return static_cast<double>(
                    static_cast<float>(moment != 0.0 ? v / moment : 0.0));
            };
            pushValue(state, Vector3{apply(input.x, i.x), apply(input.y, i.y),
                                     apply(input.z, i.z)});
            return 1;
        }
    }

    // ---- Player --------------------------------------------------------------
    // Captured 2026-08-31 (probe PLAYER9) against a real client's LocalPlayer.
    // Only the methods that answer a VALUE are here; the other forty are network
    // and data-persistence ACTIONS (LoadCharacter, SaveString, GetFriendsOnline)
    // that this host has nothing to perform, and they stay absent.
    if (self->isA("Player"))
    {
        if (method == "IsVerified")
        {
            // *** MEASURED, AND NOT WHAT I WOULD HAVE WRITTEN. *** A client
            // refuses this outright from a script, with a LOWERCASE i in the
            // method name it reports:
            //     isVerified() can only be called by the backend server
            // Answering false -- the obvious implementation -- would have been a
            // divergence on a member an account-checking sample reads.
            return raiseBareLuaError(state,
                "isVerified() can only be called by the backend server");
        }
        if (method == "HasAppearanceLoaded")
        {
            lua_pushboolean(state, 0);
            return 1;
        }
        if (method == "GetNetworkPing")
        {
            // A real client answers a small varying figure (0.064 s measured).
            // Fixed here: this host has no network, and a plausible constant
            // beats a random number that could never be reproduced.
            lua_pushnumber(state, 0.064);
            return 1;
        }
        if (method == "IsInGroup" || (method == "IsFriendsWith" || method == "isFriendsWith")
            || method == "GetRankInGroup" || method == "GetRoleInGroup")
        {
            // All four take a required first argument and refuse without one --
            // "Argument 1 missing or nil", measured with IsInGroup().
            if (lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");
            if (method == "GetRankInGroup")
            {
                lua_pushnumber(state, 0);
                return 1;
            }
            if (method == "GetRoleInGroup")
            {
                // "Guest" is the role a non-member has -- measured, and not
                // the empty string an implementation would reach for.
                lua_pushliteral(state, "Guest");
                return 1;
            }
            lua_pushboolean(state, 0);
            return 1;
        }
        if (method == "DistanceFromCharacter")
        {
            // Zero when there is no character to measure from -- measured.
            lua_pushnumber(state, 0);
            return 1;
        }
    }

    // ---- Humanoid ------------------------------------------------------------
    // Captured 2026-08-31 (probe HUM1) on a fresh Instance.new("Humanoid").
    // Nothing here simulates: a Humanoid with no character is not moving, has no
    // accessories and is in no state, which is what a client answers for the
    // same object.
    if (self->isA("Humanoid"))
    {
        if (method == "GetState")
        {
            pushValue(state, EnumValue{"HumanoidStateType", "None", 18});
            return 1;
        }
        if (method == "GetMoveVelocity")
        {
            pushValue(state, Vector3{});
            return 1;
        }
        if (method == "GetAccessories" || method == "GetStatuses"
            || method == "GetPlayingAnimationTracks")
        {
            lua_newtable(state);
            return 1;
        }
        if (method == "GetStateEnabled")
        {
            // Every state is enabled on a fresh Humanoid -- measured with
            // Jumping. Which state is asked for is not modelled: this host has
            // no state machine to disable one, so the answer is the same for
            // all of them, which is what a client answers for a Humanoid that
            // has never had SetStateEnabled called on it.
            if (lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");
            lua_pushboolean(state, 1);
            return 1;
        }
        if (method == "GetLimb")
        {
            // "Argument 1 missing or nil" with no argument -- measured. With a
            // part it answers which limb that part is, which needs a rig this
            // host does not build, so only the refusal is modelled.
            if (lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");
            // UNMEASURED: with a real limb part a client answers which limb it is,
            // which needs a rig this host does not build. Only the no-argument
            // refusal above is captured.
            pushValue(state, EnumValue{"Limb", "Unknown", 6});
            return 1;
        }
    }

    if ((method == "GetPlayerFromCharacter" || method == "playerFromCharacter"))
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
    if ((method == "Play" || method == "play") || method == "Resume")
    {
        if (const auto found = tweens.find(self->id()); found != tweens.end())
        {
            TweenState& tween = found->second;
            // Record where each property starts, and let the scheduler advance
            // it. Completed fires when the time is up, not here.
            tween.origins.clear();
            if (std::shared_ptr<Instance> target = tween.target.lock())
                for (const auto& [name, goal] : tween.goals)
                    if (const Value* current = target->property(name))
                        tween.origins[name] = *current;
            tween.elapsed = 0.0;
            tween.completed = false;
            tween.playing = true;
            self->setProperty("PlaybackState", EnumValue{"PlaybackState", "Playing", 2});
            if (tween.duration <= 0.0 && tween.delay <= 0.0)
                advanceTweens(0.0); // a zero-length tween still finishes at once
        }
        else
        {
            self->setProperty("Playing", true);
        }
        return 0;
    }
    if ((method == "Pause" || method == "pause"))
    {
        self->setProperty("Playing", false);
        return 0;
    }
    if ((method == "Stop" || method == "stop") || method == "Cancel")
    {
        if (auto found = tweens.find(self->id()); found != tweens.end())
            found->second.playing = false;
        self->setProperty("Playing", false);
        fireSignal(self, "Stopped");
        return 0;
    }
    if ((method == "TakeDamage" || method == "takeDamage"))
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
    if ((method == "Fire" || method == "fire") || method == "FireServer" || method == "FireClient" || method == "FireAllClients")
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
        // ONLY the BindableFunction case is wired, and only because it was
        // measured: bf.OnInvoke = f; bf:Invoke(21) answers 42 (probe CALLBACK1).
        //
        // InvokeServer/InvokeClient are deliberately NOT dispatched to
        // OnServerInvoke/OnClientInvoke. Local is not where a client sends them:
        // under --executor the script IS the client, so InvokeServer goes on the
        // wire to a real server and never reaches a local OnServerInvoke, which
        // is a server-side member a client cannot usefully set anyway. Wiring it
        // would also mean guessing the calling convention -- a real
        // OnServerInvoke receives the PLAYER first and then the arguments -- and
        // a wrong argument POSITION shifts every argument silently instead of
        // failing.
        //
        // What WAS measured (INVOKE3 row I) is edit-context, not client-context,
        // and so does not settle it: there rf:InvokeServer(7) reached a local
        // OnServerInvoke, which saw select("#", ...) == 2 for the one argument
        // passed, i.e. the player really is prepended. That is plugin-level
        // behaviour in a DataModel with no client/server split, which is not the
        // context this host emulates, so it is recorded rather than copied.
        // Nothing in the corpus reaches this -- all four samples mentioning
        // InvokeServer call it on a remote from real game content and die
        // indexing nil long before.
        if (method != "Invoke")
        {
            lua_pushnil(state);
            return 1;
        }
        const auto found =
            callbackRefs.find(std::to_string(self->id()) + ":OnInvoke");
        if (found == callbackRefs.end())
        {
            // No callback assigned. A bare Invoke answered nil before any of
            // this existed and still does.
            lua_pushnil(state);
            return 1;
        }
        // Called without a type check on purpose: Luau's own "attempt to call a
        // number value" is exactly the client's message, and a check here would
        // turn a raise into a silent nil.
        lua_getref(state, found->second);
        // Forward every argument after the receiver, in order.
        const int top = lua_gettop(state);
        const int first = 2;
        const int arguments = top - first;   // top includes the pushed callback
        for (int index = 0; index < arguments; ++index)
            lua_pushvalue(state, first + index);
        const int before = lua_gettop(state) - arguments - 1;
        if (lua_pcall(state, arguments, LUA_MULTRET, 0) != 0)
        {
            // The callback raised. Re-raise with its message rather than
            // swallowing it, which is what a client does.
            lua_error(state);
            return 0;
        }
        return lua_gettop(state) - before;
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

    // Unmeasured, kept in step with the measured read path above.
    return raiseBareLuaError(state,
        std::string(method) + " is not a valid member of "
        + std::string(self->className()) + " \"" + self->fullName() + "\"");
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
            {
                // A client reports ONE message for every malformed document --
                // "Can't parse JSON" -- with no position and no detail. This host
                // reported its parser's own diagnostic, e.g. "invalid JSON literal
                // at byte 0", which is more useful and completely wrong.
                // The parse itself is unchanged and valid documents are unaffected.
                // Measured, RBX_26.
                (void)error;
                return raiseBareLuaError(state, "Can't parse JSON");
            }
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
        if (method == "GetSecret")
        {
            SecretBox secret;
            secret.owner = this;
            secret.name = luaL_checkstring(state, 2);
            pushBox<SecretBox>(state, kSecretMeta, std::move(secret));
            return 1;
        }
        if (method == "GetAsync" || method == "PostAsync" || method == "RequestAsync")
        {
            // *** THE ARGUMENT IS CHECKED BEFORE THE CONTEXT REFUSAL. *** A
            // client validates argument 1 first, so GetAsync() with no
            // arguments answers "Argument 1 missing or nil" there and answered
            // "Http requests can only be executed by game server" here -- the
            // refusal fired before anything looked at the arguments.
            //
            // Measured for GetAsync (RBX_26). PostAsync and RequestAsync share
            // the ordering here on the assumption the check is common to the
            // three; their exact texts for a missing argument are NOT measured.
            if (lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");

            // A client REFUSES an outbound request; only a server may make one.
            // This host used to answer a fabricated success, so a script
            // branching on pcall took the opposite path here from a client -- a
            // control-flow divergence rather than a precision one. The refusal
            // follows from the same fact as IsClient(): it is a client, so it
            // cannot.
            //
            // The executor case is exempt, and that is a JUDGEMENT CALL rather
            // than a measurement. An executor also runs on a client, so a
            // faithful client would refuse there too -- executors ship their own
            // request function precisely because this one does not work. But
            // nothing has been measured for that context, and scripts run under
            // --executor here may depend on the call succeeding, so it is left
            // alone until someone measures it.
            if (config.clientContext && !config.executor)
            {
                // No position prefix -- measured on a client for all three.
                return raiseBareLuaError(state,
                    "Http requests can only be executed by game server");
            }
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
        if (const int handled = dispatchEncodingServiceMethod(state, method); handled >= 0)
            return handled;

    if (className == "CollectionService")
    {
        if (method == "AddTag" || method == "RemoveTag")
        {
            const std::shared_ptr<Instance> instance = readInstance(state, 2);
            // *** OMITTED IS FINE; AN EXPLICIT nil IS NOT -- AND THE ARGUMENT
            // NUMBER COUNTS THE STACK, INCLUDING self. *** Measured 2026-08-30
            // (probes ATTRTAG1 / ATTRRULE1) against a real client:
            //
            //   CS:AddTag(p)         OK, no error       (tag simply omitted)
            //   CS:AddTag(p, nil)    Argument 3 missing or nil
            //   CS:HasTag(p)         OK
            //   CS:HasTag(p, nil)    Argument 3 missing or nil
            //   CS:GetTagged()       Argument 1 missing or nil
            //
            // Note GetTagged says "Argument 1" for ITS first argument while
            // these say "Argument 3" for their second -- the numbering is not
            // consistent between the two, so each is written as measured rather
            // than through a shared helper. Instance methods use yet another
            // convention ("Argument 1" for the first argument after self); see
            // checkMethodString.
            //
            // This host used luaL_checkstring, which raised Luau's
            // "missing argument #3 to 'AddTag' (string expected)" for BOTH the
            // omitted and the explicit-nil case.
            if (lua_isnone(state, 3))
                return 0;                       // omitted: a client does nothing
            if (lua_isnil(state, 3))
                return raiseBareLuaError(state, "Argument 3 missing or nil");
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
            // Same rule as AddTag above: omitted answers, explicit nil raises.
            if (lua_isnone(state, 3))
            {
                lua_pushboolean(state, 0);
                return 1;
            }
            if (lua_isnil(state, 3))
                return raiseBareLuaError(state, "Argument 3 missing or nil");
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
            // "Argument 1", not 3 -- the numbering differs from AddTag/HasTag
            // above. Measured, not inferred.
            if (lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");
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
        // The TweenInfo drives how long it takes and how it eases; without it
        // the tween cannot be anything but instant.
        TweenState created;
        created.target = target;
        created.goals = std::move(goals);
        if (RecordBox* info = testRecordBox(state, 3); info && info->typeName == "TweenInfo")
        {
            const auto number = [&](const char* name, double fallback) {
                const Value* value = recordField(*info, name);
                const double* found = value ? std::get_if<double>(value) : nullptr;
                return found ? *found : fallback;
            };
            const auto enumItem = [&](const char* name, const char* fallback) {
                const Value* value = recordField(*info, name);
                const EnumValue* found = value ? std::get_if<EnumValue>(value) : nullptr;
                return found ? found->itemName : std::string(fallback);
            };
            created.duration = number("Time", 1.0);
            created.delay = number("DelayTime", 0.0);
            created.easingStyle = enumItem("EasingStyle", "Quad");
            created.easingDirection = enumItem("EasingDirection", "Out");
        }
        std::shared_ptr<Instance> tween = model.createInstance("Tween");
        tween->setName("Tween");
        tween->setProperty("PlaybackState", EnumValue{"PlaybackState", "Begin", 0});
        created.self = tween;
        tweens[tween->id()] = std::move(created);
        pushInstance(state, tween);
        return 1;
    }

    if (className == "Debris" && (method == "AddItem" || method == "addItem"))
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
        // False until game.Loaded fires, 100 ms into the script (gameLoaded).
        lua_pushboolean(state, gameLoaded ? 1 : 0);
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

    // Present on a client and gated behind a capability rather than missing.
    // The distinction matters: an absent member and a refused one fail
    // differently, and a probe reads which.
    if (self && self->className() == "DataModel" && method == "GetJobsInfo")
    {
        // BARE: a client's capability errors carry NO "chunk:line:" prefix, and
        // these samples harvest error strings as fingerprint material, so a prefix
        // Roblox omits is itself a mismatch. Measured on all three of the methods
        // modelled here -- GetSegmentCount (RobloxScript), IsEdit and GetJobsInfo
        // (Plugin) -- so it is the capability family, not one method.
        return raiseBareLuaError(state,
            "The current thread cannot call 'GetJobsInfo' (lacking capability Plugin)");
    }

    if (className == "RunService")
    {
        // Its Name is "Run Service", with a space -- measured. The class name has
        // none, so the two differ and a probe reading .Name sees the spaced form.
        if (method == "IsEdit" || method == "Run" || method == "Reset")
        {
            // Present on a client but gated: it reports a missing capability
            // rather than being an unknown member, and the difference between
            // those two failures is exactly what a probe looks at.
            // BARE: a client's capability errors carry NO "chunk:line:" prefix, and
            // these samples harvest error strings as fingerprint material, so a prefix
            // Roblox omits is itself a mismatch. Measured on all three of the methods
            // modelled here -- GetSegmentCount (RobloxScript), IsEdit and GetJobsInfo
            // (Plugin) -- so it is the capability family, not one method.
            return raiseBareLuaError(state,
                "The current thread cannot call '" + std::string(method)
                    + "' (lacking capability Plugin)");
        }
        // Not Studio. The emulator presents itself as a real player client --
        // the User-Agent it sends says `Roblox/WinInet`, not RobloxStudio -- and
        // an anti-tamper check that asks both would catch the two disagreeing.
        if (method == "IsStudio")
        {
            lua_pushboolean(state, 0);
            return 1;
        }
        // Nothing here resimulates, and a client with no resimulation in flight
        // answers false too. Measured 2026-08-30 (RESIM1) -- the value was
        // previously taken from the API dump rather than captured.
        if (method == "IsResimulating")
        {
            lua_pushboolean(state, 0);
            return 1;
        }
        if (method == "IsRunning")
        {
            lua_pushboolean(state, 1);
            return 1;
        }
        // Which side this is follows the MODE. It used to follow whether an
        // executor environment happened to be loaded, so `--roblox local` --
        // whose script IS a LocalScript, correctly -- told that LocalScript it
        // was a server. An anti-tamper check asks this before it asks anything
        // expensive, and the two answers have to agree with script.ClassName.
        const bool onClient = config.clientContext || config.executor;
        if (method == "IsClient")
        {
            lua_pushboolean(state, onClient ? 1 : 0);
            return 1;
        }
        if (method == "IsServer")
        {
            lua_pushboolean(state, onClient ? 0 : 1);
            return 1;
        }
        // IsRunMode is the Studio Run button specifically, which a play session
        // is not. IsEdit is handled above: a client gates it behind a capability
        // rather than answering the complement of IsRunning.
        if (method == "IsRunMode")
        {
            lua_pushboolean(state, 0);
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

    // TestService's five reporting methods. All are functions on a client and
    // return NOTHING; the interesting half is their arity, which is not uniform:
    // Message/Check/Error/Fail refuse with "Argument 1 missing or nil" while
    // **Warn refuses with Argument 2** -- measured (probe GAPS2), not guessed.
    // Nothing offline consumes a test report, so they accept and do nothing.
    if (className == "TestService")
    {
        if (method == "Message" || method == "Check" || method == "Error"
            || method == "Fail")
        {
            if (lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");
            return 0;
        }
        if (method == "Warn")
        {
            if (lua_isnoneornil(state, 3))
                return raiseBareLuaError(state, "Argument 2 missing or nil");
            return 0;
        }
    }

    // MarketplaceService was entirely absent -- every member answered "not a
    // valid member", which no client does. Captured 2026-09-03 (probe MPS1) in
    // edit context, where the catalogue endpoints are reachable and still fail,
    // so these ARE a client's answers rather than offline substitutes:
    //
    //     GetProductInfo()            Argument 1 missing or nil
    //     GetProductInfo(0)           ... 0 is not a valid assetId
    //     GetProductInfo(1)           ... failed because HTTP 400
    //     GetDeveloperProductsAsync() HTTP 404 (Not Found)
    //     UserOwnsGamePassAsync(1, 1) false
    //
    // Note GetProductInfo's message spells the method lowercase -- getProductInfo
    // -- while the assetId one spells it GetProductInfo. Both are verbatim.
    if (className == "MarketplaceService")
    {
        if (method == "GetProductInfo")
        {
            if (lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");
            const double asset = lua_tonumber(state, 2);
            if (asset == 0.0)
                return raiseBareLuaError(state,
                    "MarketplaceService:GetProductInfo() 0 is not a valid assetId");
            return raiseBareLuaError(state,
                "MarketplaceService:getProductInfo() failed because HTTP 400");
        }
        if (method == "GetDeveloperProductsAsync")
            return raiseBareLuaError(state, "HTTP 404 (Not Found)");
        if (method == "GetSubscriptionProductInfoAsync")
        {
            if (lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");
            return raiseBareLuaError(state, "HTTP 404 (Not Found)");
        }
        if (method == "UserOwnsGamePassAsync" || method == "PlayerOwnsAsset"
            || method == "PlayerOwnsBundle" || method == "PromptPurchase"
            || method == "PromptGamePassPurchase"
            || method == "PromptProductPurchase"
            || method == "PromptSubscriptionPurchase")
        {
            // All five refuse on the SECOND argument, not the first.
            if (lua_isnoneornil(state, 3))
                return raiseBareLuaError(state, "Argument 2 missing or nil");
            // *** THE SECOND ARGUMENT IS CHECKED BEFORE THE FIRST. *** Measured
            // on both ownership queries (probes MPS2, MPS3):
            //     m:PlayerOwnsAsset()        Argument 2 missing or nil
            //     m:PlayerOwnsAsset(nil, 1)  Argument 1 missing or nil
            // so a missing player is only reported once the asset id is there.
            if ((method == "PlayerOwnsAsset" || method == "PlayerOwnsBundle")
                && lua_isnoneornil(state, 2))
                return raiseBareLuaError(state, "Argument 1 missing or nil");
            if (method == "UserOwnsGamePassAsync" || method == "PlayerOwnsAsset"
                || method == "PlayerOwnsBundle")
            {
                // Nobody owns anything here, which is what a client answers for
                // a user who owns nothing.
                lua_pushboolean(state, 0);
                return 1;
            }
            // The prompts open UI a client has and this host does not; they
            // return nothing either way.
            return 0;
        }
    }

    if (className == "UserInputService")
    {
        // *** NOTHING IS PRESSED, AND THAT IS THE HONEST ANSWER. *** There is no
        // keyboard, mouse, gamepad or accelerometer here, so each query answers
        // what a client answers when the user is touching nothing -- which is
        // exactly what the harness captured (probe UIS1). These are not stubs
        // standing in for a device; they are the real answer for a session that
        // has none.
        if (method == "GetKeysPressed" || method == "GetMouseButtonsPressed"
            || method == "GetConnectedGamepads"
            || method == "GetSupportedGamepadKeyCodes")
        {
            lua_createtable(state, 0, 0);
            return 1;
        }
        if (method == "GetGamepadConnected" || method == "IsGamepadButtonDown"
            || method == "GamepadSupports")
        {
            lua_pushboolean(state, 0);
            return 1;
        }
        // No TextBox holds focus, which is also true of every TextBox a client
        // has not been clicked into -- the reasoning IsFocused already uses.
        if (method == "GetFocusedTextBox")
        {
            lua_pushnil(state);
            return 1;
        }
        // GetMouseDelta is (0, 0) on a client whenever the pointer has not moved
        // since the last frame, which offline is always.
        //
        // *** GetMouseLocation IS A CHOICE, NOT A CAPTURE. *** A client answers
        // the pointer's real position; the harness saw (886, 431), which is one
        // machine's cursor and would differ on any other. There is no pointer
        // here, so (0, 0) is reported -- a position a client can genuinely
        // return. Inventing a plausible centre-of-screen value would be the
        // worse lie, the same call the WorldToViewportPoint note makes.
        if (method == "GetMouseLocation" || method == "GetMouseDelta")
        {
            pushValue(state, Vector2{0.0, 0.0});
            return 1;
        }
        // The three device queries all answer an InputObject, even on a machine
        // with no accelerometer -- which every desktop is, and which is what the
        // harness captured (probe INPUTOBJ1). Two details here would have been
        // wrong if guessed:
        //
        //   * GetDeviceGravity reports UserInputType **Accelerometer**, not
        //     Gravity. Only GetDeviceRotation differs, reporting Gyro.
        //   * GetDeviceRotation returns TWO values, the InputObject and an
        //     identity CFrame. The other two return one.
        //
        // The SAME object comes back on every call (`a() == a()` is true on a
        // client), so they are cached rather than rebuilt; Parent stays nil, so
        // they are not parented anywhere the way GetMouse's Mouse is.
        if (method == "GetDeviceAcceleration" || method == "GetDeviceGravity"
            || method == "GetDeviceRotation")
        {
            const bool rotation = method == "GetDeviceRotation";
            const std::string key = std::string("__InputObject:") + std::string(method);
            auto found = singletons.find(key);
            if (found == singletons.end())
            {
                std::shared_ptr<Instance> input = model.createInstance("InputObject");
                input->setName("InputObject");
                input->setProperty("Position", Vector3{});
                input->setProperty("Delta", Vector3{});
                input->setProperty("KeyCode", EnumValue{"KeyCode", "None", 0});
                input->setProperty("UserInputType",
                    rotation ? EnumValue{"UserInputType", "Gyro", 11}
                             : EnumValue{"UserInputType", "Accelerometer", 10});
                input->setProperty("UserInputState",
                    EnumValue{"UserInputState", "Change", 1});
                found = singletons.emplace(key, std::move(input)).first;
            }
            pushInstance(state, found->second);
            if (!rotation)
                return 1;
            pushValue(state, CFrame{});
            return 2;
        }
        if (method == "GetStringForKeyCode")
        {
            std::int64_t code = -1;
            if (ValueBox* box = testValueBox(state, 2))
                if (const EnumValue* item = std::get_if<EnumValue>(&box->value))
                    if (item->enumName == "KeyCode")
                        code = item->value;
            const auto& legends = keyCodeLegends();
            const auto found = legends.find(code);
            const std::string_view text =
                found == legends.end() ? std::string_view{} : found->second;
            lua_pushlstring(state, text.data(), text.size());
            return 1;
        }
        // *** IT EXISTS AND IS REFUSED, WHICH IS NOT THE SAME AS ABSENT. ***
        // `uis.GetPlatform` READS as a function on a client, and CALLING it from
        // an ordinary script raises a capability error -- not "not a valid
        // member of UserInputService", which is what this host answered.
        // Measured 2026-09-03 (probe GAPS2).
        if (method == "GetPlatform")
        {
            // ...but the refusal is CONTEXT-dependent, and --executor is not
            // that context. Measured twice in Studio (probes GAPS2 and PLAT2),
            // both at plugin/edit level, where it is refused. An executor runs
            // its script with RobloxScript-equivalent access, and THIS HOST
            // ALREADY GRANTS THAT under --executor: game:GetService("CoreGui")
            // answers and a ScreenGui parents into it, which a real client gates
            // behind exactly the capability named in the message below. Refusing
            // here while allowing that was internally inconsistent, and it is
            // what stopped ironbrew-prometheus-forks/unknown-obf-13, which calls
            // GetPlatform unprotected -- its author expected an executor to
            // answer.
            //
            // NOT captured from a real executor, because there is none here to
            // capture from. The refusal is kept for every other mode, where it
            // IS what a client does.
            if (config.executor)
            {
                pushValue(state, EnumValue{"Platform", "Windows", 0});
                return 1;
            }
            return raiseBareLuaError(state,
                "The current thread cannot call 'GetPlatform' "
                "(lacking capability RobloxScript)");
        }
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

namespace
{
// Row-major 3x3 helpers for the CFrame rotation block.
Vector3 rotationColumn(const std::array<double, 9>& r, int column)
{
    return Vector3{r[column], r[column + 3], r[column + 6]};
}

// *** ROBLOX'S ROTATION MATHS, IN float32, WITH THE C RUNTIME'S float TRIG. ***
//
// Every routine below was fitted bit-for-bit against Studio (probes FIT1-FIT3,
// 2026-10-16), with discriminating inputs: random frames, deliberately
// non-orthonormal ones, the gimbal edges and the six Euler orders. Two rules
// hold across all of them:
//
//  1. Every operation rounds to float32, in source order -- (a*b + c*d) + e*f,
//     never accumulated in double. This host used double for all of it, which
//     is one or more ULP out on most outputs, and a Luraph v15.1 build folds a
//     battery of these answers into its key (fromEulerAnglesYXZ, fromOrientation,
//     fromAxisAngle and fromRotationBetweenVectors were all wrong there).
//  2. sin, cos, asin and acos are the UCRT's sinf/cosf/asinf/acosf, NOT the
//     correctly rounded value. They differ on 0.26% of float inputs (sinf/cosf)
//     and on 5 of 51 measured asin/acos inputs; Studio matched the UCRT on 24/24
//     and 51/51 of those and the correctly rounded value on 0/24. This binary
//     links the same UCRT, so calling it IS the model. atan2f agrees with the
//     correctly rounded value on 100,000 random pairs, so it is called too.
//
// The structures are G3D's (Matrix3::fromAxisAngle, toEulerAngles*,
// orthonormalize, toAxisAngle), which is where Roblox's CoordinateFrame came
// from; each was confirmed against the alternatives rather than assumed.
namespace rbxf
{
using M3 = std::array<float, 9>;
struct V3
{
    float x, y, z;
};

inline M3 load(const std::array<double, 9>& r)
{
    M3 m{};
    for (std::size_t i = 0; i < 9; ++i)
        m[i] = static_cast<float>(r[i]);
    return m;
}
inline std::array<double, 9> store(const M3& m)
{
    std::array<double, 9> r{};
    for (std::size_t i = 0; i < 9; ++i)
        r[i] = static_cast<double>(m[i]);
    return r;
}
inline V3 load(const Vector3& v)
{
    return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
}
inline Vector3 store(V3 v)
{
    return {static_cast<double>(v.x), static_cast<double>(v.y), static_cast<double>(v.z)};
}
inline float dot(V3 a, V3 b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
inline V3 cross(V3 a, V3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
// A reciprocal multiply, not three divisions -- measured on fromAxisAngle's axis
// and on fromRotationBetweenVectors' inputs, the same rule unitFloat32 records.
inline V3 unit(V3 v)
{
    const float inverse = 1.0f / std::sqrt(dot(v, v));
    return {v.x * inverse, v.y * inverse, v.z * inverse};
}
inline M3 transpose(const M3& m)
{
    return {m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8]};
}
inline V3 apply(const M3& m, V3 v)
{
    return {m[0] * v.x + m[1] * v.y + m[2] * v.z,
            m[3] * v.x + m[4] * v.y + m[5] * v.z,
            m[6] * v.x + m[7] * v.y + m[8] * v.z};
}
inline M3 multiply(const M3& a, const M3& b)
{
    M3 out{};
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
            out[row * 3 + col] = a[row * 3] * b[col] + a[row * 3 + 1] * b[3 + col]
                               + a[row * 3 + 2] * b[6 + col];
    return out;
}
// G3D's aCos: clamped, so a slightly non-orthonormal trace answers 0 or pi
// rather than NaN.
inline float acosClamped(float value)
{
    if (value >= 1.0f)
        return 0.0f;
    if (value <= -1.0f)
        return static_cast<float>(3.14159265358979323846);
    return ::acosf(value);
}

// Matrix3(Quat) the Ogre way: doubled components, products, then 1 - (a + b).
inline M3 fromQuaternion(float x, float y, float z, float w)
{
    const float tx = x + x, ty = y + y, tz = z + z;
    const float twx = tx * w, twy = ty * w, twz = tz * w;
    const float txx = tx * x, txy = ty * x, txz = tz * x;
    const float tyy = ty * y, tyz = tz * y, tzz = tz * z;
    return {1.0f - (tyy + tzz), txy - twz,          txz + twy,
            txy + twz,          1.0f - (txx + tzz), tyz - twx,
            txz - twy,          tyz + twx,          1.0f - (txx + tyy)};
}

// G3D Matrix3::fromAxisAngle, the axis normalised first. Fitted 13/13 including
// non-unit axes; dividing instead of a reciprocal multiply fits 10/13.
inline M3 fromAxisAngle(V3 axis, float angle)
{
    const V3 u = unit(axis);
    const float c = ::cosf(angle);
    const float s = ::sinf(angle);
    const float omc = 1.0f - c;
    const float x2 = u.x * u.x, y2 = u.y * u.y, z2 = u.z * u.z;
    const float xym = u.x * u.y * omc, xzm = u.x * u.z * omc, yzm = u.y * u.z * omc;
    const float xs = u.x * s, ys = u.y * s, zs = u.z * s;
    return {x2 * omc + c, xym - zs,     xzm + ys,
            xym + zs,     y2 * omc + c, yzm - xs,
            xzm - ys,     yzm + xs,     z2 * omc + c};
}

// The shortest-arc quaternion between two normalised vectors (Ogre's
// getRotationTo), normalised again, then Matrix3(Quat). Antiparallel vectors
// turn pi about X cross `from` (Y cross `from` if that vanishes).
//
// *** NOT FULLY FITTED. *** It is exact for the axis-aligned cases -- including
// the (1,0,0)->(0,1,0) a Luraph v15.1 build feeds its key, whose -1.19e-07 /
// -1.0000001 shape only this construction produced -- and for the identity and
// an antiparallel pair; on random vectors it is one to three ULP away, and two
// antiparallel pairs differ in the sign of a zero. 200+ variants were searched
// (FIT1); the closest quaternion is a few ULP off the measured one in every
// component, which looks like a different normalisation inside the client.
inline M3 fromRotationBetween(V3 from, V3 to)
{
    const V3 v0 = unit(from);
    const V3 v1 = unit(to);
    const float d = dot(v0, v1);
    if (d >= 1.0f)
        return {1, 0, 0, 0, 1, 0, 0, 0, 1};
    if (d < 1e-6f - 1.0f)
    {
        V3 axis = cross(V3{1, 0, 0}, v0);
        if (dot(axis, axis) == 0.0f)
            axis = cross(V3{0, 1, 0}, v0);
        axis = unit(axis);
        return fromQuaternion(axis.x, axis.y, axis.z, 0.0f);
    }
    const float s = std::sqrt((1.0f + d) * 2.0f);
    const float inverse = 1.0f / s;
    const V3 c = cross(v0, v1);
    float q[4] = {c.x * inverse, c.y * inverse, c.z * inverse, s * 0.5f};
    const float norm = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    const float scale = 1.0f / std::sqrt(norm);
    for (float& component : q)
        component *= scale;
    return fromQuaternion(q[0], q[1], q[2], q[3]);
}

// Euler extraction, G3D's toEulerAngles* for every order, returned as (x, y, z)
// whatever the order. 16/16 per order on random and non-orthonormal frames.
inline void toEuler(const M3& m, std::string_view order, float& x, float& y, float& z)
{
    const auto e = [&m](int row, int col) { return m[row * 3 + col]; };
    const float halfPi = static_cast<float>(3.14159265358979323846 / 2.0);
    x = y = z = 0.0f;
    if (order == "XZY")
    {
        if (e(0, 1) < 1.0f)
        {
            if (e(0, 1) > -1.0f)
            {
                x = ::atan2f(e(2, 1), e(1, 1));
                z = ::asinf(-e(0, 1));
                y = ::atan2f(e(0, 2), e(0, 0));
            }
            else
            {
                x = ::atan2f(e(2, 0), e(2, 2));
                z = halfPi;
            }
        }
        else
        {
            x = ::atan2f(-e(2, 0), e(2, 2));
            z = -halfPi;
        }
        return;
    }
    if (order == "YXZ")
    {
        if (e(1, 2) < 1.0f)
        {
            if (e(1, 2) > -1.0f)
            {
                y = ::atan2f(e(0, 2), e(2, 2));
                x = ::asinf(-e(1, 2));
                z = ::atan2f(e(1, 0), e(1, 1));
            }
            else
            {
                y = ::atan2f(e(0, 1), e(0, 0));
                x = halfPi;
            }
        }
        else
        {
            y = ::atan2f(-e(0, 1), e(0, 0));
            x = -halfPi;
        }
        return;
    }
    if (order == "YZX")
    {
        if (e(1, 0) < 1.0f)
        {
            if (e(1, 0) > -1.0f)
            {
                y = ::atan2f(-e(2, 0), e(0, 0));
                z = ::asinf(e(1, 0));
                x = ::atan2f(-e(1, 2), e(1, 1));
            }
            else
            {
                y = -::atan2f(e(2, 1), e(2, 2));
                z = -halfPi;
            }
        }
        else
        {
            y = ::atan2f(e(2, 1), e(2, 2));
            z = halfPi;
        }
        return;
    }
    if (order == "ZXY")
    {
        if (e(2, 1) < 1.0f)
        {
            if (e(2, 1) > -1.0f)
            {
                z = ::atan2f(-e(0, 1), e(1, 1));
                x = ::asinf(e(2, 1));
                y = ::atan2f(-e(2, 0), e(2, 2));
            }
            else
            {
                z = -::atan2f(e(0, 2), e(0, 0));
                x = -halfPi;
            }
        }
        else
        {
            z = ::atan2f(e(0, 2), e(0, 0));
            x = halfPi;
        }
        return;
    }
    if (order == "ZYX")
    {
        if (e(2, 0) < 1.0f)
        {
            if (e(2, 0) > -1.0f)
            {
                z = ::atan2f(e(1, 0), e(0, 0));
                y = ::asinf(-e(2, 0));
                x = ::atan2f(e(2, 1), e(2, 2));
            }
            else
            {
                z = -::atan2f(e(0, 1), e(0, 2));
                y = halfPi;
            }
        }
        else
        {
            z = ::atan2f(-e(0, 1), -e(0, 2));
            y = -halfPi;
        }
        return;
    }
    // XYZ, the default.
    if (e(0, 2) < 1.0f)
    {
        if (e(0, 2) > -1.0f)
        {
            x = ::atan2f(-e(1, 2), e(2, 2));
            y = ::asinf(e(0, 2));
            z = ::atan2f(-e(0, 1), e(0, 0));
        }
        else
        {
            x = -::atan2f(e(1, 0), e(1, 1));
            y = -halfPi;
        }
    }
    else
    {
        x = ::atan2f(e(1, 0), e(1, 1));
        y = halfPi;
    }
}

// G3D Matrix3::toAxisAngle. 16/16, the trace summed left to right.
inline void toAxisAngle(const M3& m, V3& axis, float& angle)
{
    const float trace = m[0] + m[4] + m[8];
    angle = acosClamped(0.5f * (trace - 1.0f));
    const float pi = static_cast<float>(3.14159265358979323846);
    if (!(angle > 0.0f))
    {
        axis = {1.0f, 0.0f, 0.0f};
        return;
    }
    if (angle < pi)
    {
        // G3D's unitize, which leaves a vector shorter than 1e-6 alone: a
        // symmetric matrix has a zero axis here and a client answers (0, 0, 0),
        // not NaN (FIT2, 51/51).
        axis = V3{m[7] - m[5], m[2] - m[6], m[3] - m[1]};
        const float length = std::sqrt(dot(axis, axis));
        if (length > 1e-6f)
        {
            const float inverse = 1.0f / length;
            axis = {axis.x * inverse, axis.y * inverse, axis.z * inverse};
        }
        return;
    }
    // The angle is pi: the axis comes from the largest diagonal term.
    const auto e = [&m](int row, int col) { return m[row * 3 + col]; };
    if (e(0, 0) >= e(1, 1) && e(0, 0) >= e(2, 2))
    {
        axis.x = 0.5f * std::sqrt(e(0, 0) - e(1, 1) - e(2, 2) + 1.0f);
        const float half = 0.5f / axis.x;
        axis.y = half * e(0, 1);
        axis.z = half * e(0, 2);
    }
    else if (e(0, 0) < e(1, 1) && e(1, 1) >= e(2, 2))
    {
        axis.y = 0.5f * std::sqrt(e(1, 1) - e(0, 0) - e(2, 2) + 1.0f);
        const float half = 0.5f / axis.y;
        axis.x = half * e(0, 1);
        axis.z = half * e(1, 2);
    }
    else
    {
        axis.z = 0.5f * std::sqrt(e(2, 2) - e(0, 0) - e(1, 1) + 1.0f);
        const float half = 0.5f / axis.z;
        axis.x = half * e(0, 2);
        axis.y = half * e(1, 2);
    }
}

// G3D Matrix3::orthonormalize: Gram-Schmidt over the COLUMNS, the third column
// reduced by (d0*q0 + d1*q1) in one subtraction. 16/16 on non-orthonormal input;
// taking the third column as a cross product fits 4/16.
inline M3 orthonormalize(const M3& m)
{
    V3 q0{m[0], m[3], m[6]};
    V3 q1{m[1], m[4], m[7]};
    V3 q2{m[2], m[5], m[8]};
    q0 = unit(q0);
    const float d0 = dot(q0, q1);
    q1 = unit(V3{q1.x - d0 * q0.x, q1.y - d0 * q0.y, q1.z - d0 * q0.z});
    const float d1 = dot(q1, q2);
    const float d0b = dot(q0, q2);
    q2 = unit(V3{q2.x - (d0b * q0.x + d1 * q1.x),
                 q2.y - (d0b * q0.y + d1 * q1.y),
                 q2.z - (d0b * q0.z + d1 * q1.z)});
    return {q0.x, q1.x, q2.x, q0.y, q1.y, q2.y, q0.z, q1.z, q2.z};
}

// Shoemake's matrix -> quaternion, unnormalised.
inline void toQuaternion(const M3& m, float q[4])
{
    const auto e = [&m](int row, int col) { return m[row * 3 + col]; };
    const float trace = e(0, 0) + e(1, 1) + e(2, 2);
    if (trace > 0.0f)
    {
        float s = std::sqrt(trace + 1.0f);
        q[3] = s * 0.5f;
        s = 0.5f / s;
        q[0] = (e(2, 1) - e(1, 2)) * s;
        q[1] = (e(0, 2) - e(2, 0)) * s;
        q[2] = (e(1, 0) - e(0, 1)) * s;
        return;
    }
    static constexpr int next[3] = {1, 2, 0};
    int i = 0;
    if (e(1, 1) > e(0, 0))
        i = 1;
    if (e(2, 2) > e(i, i))
        i = 2;
    const int j = next[i];
    const int k = next[j];
    float s = std::sqrt(e(i, i) - (e(j, j) + e(k, k)) + 1.0f);
    q[i] = s * 0.5f;
    s = 0.5f / s;
    q[3] = (e(k, j) - e(j, k)) * s;
    q[j] = (e(j, i) + e(i, j)) * s;
    q[k] = (e(k, i) + e(i, k)) * s;
}

// CFrame:Lerp's rotation: slerp of the two frames' quaternions, nlerp below
// 0.05 rad, the result normalised and turned back into a matrix.
//
// *** NOT FULLY FITTED. *** This is the best of ~600 variants and reproduces 13
// of 26 measured rows exactly; the rest are one to three ULP out. Interpolating
// between frames with no rotation -- the case a Luraph v15.1 build measures --
// is exact.
inline M3 slerp(const M3& from, const M3& to, float alpha)
{
    float a[4], b[4];
    toQuaternion(from, a);
    toQuaternion(to, b);
    float cosine = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (cosine < 0.0f)
    {
        for (float& component : b)
            component = -component;
        cosine = -cosine;
    }
    const float phi = acosClamped(cosine);
    float r[4];
    if (phi < 0.05f)
    {
        const float keep = 1.0f - alpha;
        for (int i = 0; i < 4; ++i)
            r[i] = a[i] * keep + b[i] * alpha;
        const float length = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + r[3] * r[3]);
        for (float& component : r)
            component /= length;
    }
    else
    {
        const float sine = ::sinf(phi);
        const float s0 = ::sinf((1.0f - alpha) * phi) / sine;
        const float s1 = ::sinf(alpha * phi) / sine;
        for (int i = 0; i < 4; ++i)
            r[i] = a[i] * s0 + b[i] * s1;
    }
    const float norm = r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + r[3] * r[3];
    const float scale = 1.0f / std::sqrt(norm);
    return fromQuaternion(r[0] * scale, r[1] * scale, r[2] * scale, r[3] * scale);
}

// The fuzzy comparison every FuzzyEq shares, per component: equal, or within
// eps * (1 + |self|). Fitted 1200/1200 (FIT2) on Vector3, Vector2 and CFrame
// across five magnitudes and six tolerances; max(1, |a|, |b|) -- G3D's form --
// fits 1184.
inline bool fuzzy(float self, float other, float eps)
{
    if (self == other)
        return true;
    return std::fabs(self - other) <= eps * (1.0f + std::fabs(self));
}
} // namespace rbxf

std::array<double, 9> rotationFromAxisAngle(const Vector3& axis, double angle)
{
    // A zero axis keeps the identity it always answered; the rest is float32.
    if (axis.x == 0.0 && axis.y == 0.0 && axis.z == 0.0)
        return std::array<double, 9>{1, 0, 0, 0, 1, 0, 0, 0, 1};
    return rbxf::store(rbxf::fromAxisAngle(rbxf::load(axis), static_cast<float>(angle)));
}

std::array<double, 9> orthonormalize(const std::array<double, 9>& r)
{
    return rbxf::store(rbxf::orthonormalize(rbxf::load(r)));
}
} // namespace

namespace
{
// *** THE MEMBER NAME IS QUOTED FOR SOME DATATYPES AND BARE FOR OTHERS, AND THE
// SPLIT IS NOT STRUCTURAL. *** Swept across the whole datatype set against a
// real client 2026-08-30 (probe MISS1), reading a member that does not exist.
// Eighteen types quote and ten do not, and the two groups do not correspond to
// anything visible from here -- `Ray` and `Region3` are records in this host and
// answer BARE, while `TweenInfo` beside them answers QUOTED; `UDim` quotes but
// `UDim2` does not. Two reflection paths inside a client, so the only correct
// model is a list.
//
//   quoted   'X' is not a valid member of TweenInfo
//   bare      X is not a valid member of Vector3
//
// Listed as the EXCEPTIONS rather than the rule so that any datatype not
// measured keeps the historical bare form rather than silently changing.
// Whether a NUMBER key is coerced to a member name rather than refused. For the
// datatypes this is exactly the quoted/bare split (15/15, probe RAWIDX1), so it
// reuses that list instead of keeping a second one. Instance, Enum and EnumItem
// coerce as well but report the miss with their OWN message shapes -- they are
// outside the split, and are named here rather than being quietly assumed.
[[nodiscard]] bool usesQuotedMemberError(std::string_view typeName) noexcept;
[[nodiscard]] inline bool memberKeyCoercesNumber(std::string_view typeName) noexcept
{
    return usesQuotedMemberError(typeName) || typeName == "EnumItem"
        || typeName == "Enum" || typeName == "Instance";
}

[[nodiscard]] bool usesQuotedMemberError(std::string_view typeName) noexcept
{
    static constexpr std::array<std::string_view, 21> kQuoted = {
        // measured MISS1, 2026-08-30
        "Vector3int16", "Vector2int16", "Region3int16", "TweenInfo",
        "NumberSequence", "ColorSequence", "NumberSequenceKeypoint",
        "ColorSequenceKeypoint", "PhysicalProperties", "Axes", "Faces",
        "PathWaypoint", "BrickColor", "Font", "FloatCurveKey",
        "UDim", "NumberRange", "Rect",
        // measured earlier, during the name-only datatype sweep
        "RotationCurveKey", "CatalogSearchParams", "DockWidgetPluginGuiInfo",
    };
    for (const std::string_view quoted : kQuoted)
        if (typeName == quoted)
            return true;
    return false;
}
} // namespace

int Environment::Impl::lValueIndex(lua_State* state)
{
    ValueBox* box = requireValueBox(state, 1);
    Impl* owner = static_cast<Impl*>(box->owner);
    ActiveStateScope scope(owner, state);
    const std::string key = checkMemberKey(state, 2, memberKeyCoercesNumber(box->typeName));

    if (const auto* vector2Value = std::get_if<Vector2>(&box->value))
    {
        if (key == "X" || key == "x") { lua_pushnumber(state, vector2Value->x); return 1; }
        if (key == "Y" || key == "y") { lua_pushnumber(state, vector2Value->y); return 1; }
        // Magnitude is a FLOAT32 on a client, not a double. The components were
        // narrowed when this Vector2 was built and Magnitude was missed, so
        // Vector2.new(1,1).Magnitude answered 1.4142135623730951 where a client
        // says 1.4142135381698608 -- and a script that round-trips Magnitude
        // through a float32 and compares sees false here and true there.
        // Measured against Studio, RBX_54_magnitude.
        if (key == "Magnitude" || key == "magnitude") { lua_pushnumber(state, magnitudeFloat32(vector2Value->x, vector2Value->y)); return 1; }
        if (key == "Unit" || key == "unit")
        {
            // *** THE ZERO VECTOR DIVIDES, IT DOES NOT GET A GUARD. *** This
            // returned Vector2.zero for a zero-length vector; a client divides
            // anyway and answers NAN, NAN. Measured 2026-08-31 (probe CTORSEM):
            //
            //     Vector2.new(0, 0).Unit   ->  NAN, NAN
            //     Vector3.new(0, 0, 0).Unit -> nan, nan, nan
            //
            // Vector3 was already right, which is what made the Vector2 guard
            // easy to miss -- the two disagreed with each other, and only one
            // of them disagreed with a client. A guard here turns a NaN a
            // script can test for into a zero it cannot.
            //
            // Float32 with a RECIPROCAL MULTIPLY, the rule unitFloat32 records for
            // Vector3; dividing by a double hypot was one ULP out on 8 of 11 random
            // vectors (FIT1). The zero vector still answers NaN, NaN.
            const float x = static_cast<float>(vector2Value->x);
            const float y = static_cast<float>(vector2Value->y);
            const float inverse = 1.0f / std::sqrt(x * x + y * y);
            owner->pushValue(state, Value{Vector2{x * inverse, y * inverse}});
            return 1;
        }
    }
    else if (const auto* vector3Value = std::get_if<Vector3>(&box->value))
    {
        if (key == "X" || key == "x") { lua_pushnumber(state, vector3Value->x); return 1; }
        if (key == "Y" || key == "y") { lua_pushnumber(state, vector3Value->y); return 1; }
        if (key == "Z" || key == "z") { lua_pushnumber(state, vector3Value->z); return 1; }
        if (key == "Magnitude" || key == "magnitude") { lua_pushnumber(state, magnitudeFloat32(vector3Value->x, vector3Value->y, vector3Value->z)); return 1; }
        if (key == "Unit" || key == "unit") { owner->pushValue(state, unitFloat32(*vector3Value)); return 1; }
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
        // Width and Height are Roblox's own aliases for X and Y, and a script
        // that reads them on this host used to get "not a valid member".
        if (key == "X" || key == "Width") { owner->pushValue(state, udim2Value->x); return 1; }
        if (key == "Y" || key == "Height") { owner->pushValue(state, udim2Value->y); return 1; }
    }
    else if (const auto* cframeValue = std::get_if<CFrame>(&box->value))
    {
        if (key == "Position" || key == "p") { owner->pushValue(state, cframeValue->position); return 1; }
        // A CFrame's position components are FLOAT32 on a client. Reading them
        // as doubles made Inverse().X answer -1.3719090819358826 where a client
        // says -1.3719091415405273, and Lerp(0.3).Y answer 1.3999999999999999
        // against 1.3999999761581421. Measured, RBX_59. The Position vector goes
        // through pushValue and was already narrowed; these three reads bypass it.
        if (key == "X") { lua_pushnumber(state, asFloat32(cframeValue->position.x)); return 1; }
        if (key == "Y") { lua_pushnumber(state, asFloat32(cframeValue->position.y)); return 1; }
        if (key == "Z") { lua_pushnumber(state, asFloat32(cframeValue->position.z)); return 1; }
        if (key == "RightVector") { owner->pushValue(state, Vector3{cframeValue->rotation[0], cframeValue->rotation[3], cframeValue->rotation[6]}); return 1; }
        if (key == "UpVector") { owner->pushValue(state, Vector3{cframeValue->rotation[1], cframeValue->rotation[4], cframeValue->rotation[7]}); return 1; }
        if (key == "LookVector") { owner->pushValue(state, Vector3{-cframeValue->rotation[2], -cframeValue->rotation[5], -cframeValue->rotation[8]}); return 1; }
        // Column vectors of the rotation block, plus the rotation-only CFrame.
        if (key == "XVector") { owner->pushValue(state, Vector3{cframeValue->rotation[0], cframeValue->rotation[3], cframeValue->rotation[6]}); return 1; }
        if (key == "YVector") { owner->pushValue(state, Vector3{cframeValue->rotation[1], cframeValue->rotation[4], cframeValue->rotation[7]}); return 1; }
        if (key == "ZVector") { owner->pushValue(state, Vector3{cframeValue->rotation[2], cframeValue->rotation[5], cframeValue->rotation[8]}); return 1; }
        if (key == "Rotation")
        {
            CFrame rotationOnly;
            rotationOnly.rotation = cframeValue->rotation;
            owner->pushValue(state, rotationOnly);
            return 1;
        }
    }
    else if (const auto* rangeValue = std::get_if<NumberRange>(&box->value))
    {
        if (key == "Min") { lua_pushnumber(state, asFloat32(rangeValue->minimum)); return 1; }
        if (key == "Max") { lua_pushnumber(state, asFloat32(rangeValue->maximum)); return 1; }
    }
    else if (const auto* rectValue = std::get_if<Rect>(&box->value))
    {
        if (key == "Min") { owner->pushValue(state, rectValue->minimum); return 1; }
        if (key == "Max") { owner->pushValue(state, rectValue->maximum); return 1; }
        // The COMPONENTS are float32 first, then subtracted: a client answers
        // f32(f32(2.3) - f32(0.1)) = 2.1999998092651367, where narrowing only
        // the difference gives 2.2000000476837158. Measured, RBX_59.
        if (key == "Width") { lua_pushnumber(state, asFloat32(asFloat32(rectValue->maximum.x) - asFloat32(rectValue->minimum.x))); return 1; }
        if (key == "Height") { lua_pushnumber(state, asFloat32(asFloat32(rectValue->maximum.y) - asFloat32(rectValue->minimum.y))); return 1; }
    }
    else if (const auto* enumValue = std::get_if<EnumValue>(&box->value))
    {
        if (key == "Name") { lua_pushlstring(state, enumValue->itemName.data(), enumValue->itemName.size()); return 1; }
        // A plain number, not this VM's int64 type. EnumItem.Value is a number
        // in Roblox, and an int64 does not compare equal to -- or do arithmetic
        // with -- a numeric literal, so `Enum.KeyCode.Space.Value == 32` was
        // false for every script that asked.
        if (key == "Value") { lua_pushnumber(state, static_cast<double>(enumValue->value)); return 1; }
        // Directly, not through the `Enum` global's __index: see pushEnumType.
        if (key == "EnumType")
        {
            pushEnumType(state, owner, enumValue->enumName);
            return 1;
        }
        // EnumItem:IsA(name) -- true when the name is this item's own enum type.
        //
        // The CORE semantic is documented and near-certain; the EDGE cases are
        // NOT measured yet -- what a client answers for the string "EnumItem",
        // for a differently-cased name, for a bogus one, for the empty string,
        // for no argument at all or a non-string, and whether calling it with a
        // dot rather than a colon reports the usual "Expected ':' not '.'".
        // Implemented now because a sample is blocked on the member existing,
        // and to be corrected against the measurement rather than left absent.
        if (key == "IsA")
        {
            lua_pushlstring(state, enumValue->enumName.data(), enumValue->enumName.size());
            lua_pushcclosure(state, &lEnumItemIsA, "IsA", 1);
            return 1;
        }
    }

    static const std::unordered_set<std::string> methods = {
        "Dot", "Cross", "Lerp", "FuzzyEq", "Inverse", "ToObjectSpace", "ToWorldSpace",
        "PointToObjectSpace", "PointToWorldSpace", "VectorToObjectSpace", "VectorToWorldSpace",
        "ToOrientation", "ToEulerAnglesXYZ", "ToEulerAnglesYXZ", "components", "GetComponents", "ToEulerAngles", "ToAxisAngle", "AngleBetween", "Orthonormalize",
        "ToHSV",
        "Abs", "Ceil", "Floor", "Sign", "Max", "Min", "Angle"
    };
    if (methods.contains(key))
    {
        lua_pushlightuserdata(state, owner);
        lua_pushlstring(state, key.data(), key.size());
        lua_pushcclosure(state, &lValueMethod, owner->internName(key), 2);
        return 1;
    }

    // Datatypes are not tables: an unknown member throws on Roblox instead of
    // answering nil, and that difference is directly probeable.
    //
    // An EnumItem names its FULL PATH, quoted, and carries no position prefix --
    // the same shape the two Enum levels above it use. It used to say
    // "... is not a valid member of EnumItem", which is the TYPE rather than the
    // path and has no quotes.
    if (const auto* item = std::get_if<EnumValue>(&box->value))
        return raiseBareLuaError(state, key + " is not a valid member of \"Enum."
                                 + item->enumName + "." + item->itemName + "\"");
    if (usesQuotedMemberError(box->typeName))
        return raiseLuaError(state, "'%s' is not a valid member of %s",
            key.c_str(), box->typeName.c_str());
    return raiseLuaError(state, "%s is not a valid member of %s",
        key.c_str(), box->typeName.c_str());
}

namespace
{
// Does this datatype expose `key`? Asked by doing the READ through the type's
// own __index inside a pcall, because the value datatypes hold a variant rather
// than a field list and there is no member table to consult. lValueIndex is a
// pure read, so re-entering it has no side effect.
[[nodiscard]] bool valueHasMember(lua_State* state, int selfIndex, int keyIndex)
{
    const int self = lua_absindex(state, selfIndex);
    const int key = lua_absindex(state, keyIndex);
    lua_pushcfunction(state, [](lua_State* L) -> int {
        lua_gettable(L, 1);
        return 1;
    }, "memberprobe");
    lua_pushvalue(state, self);
    lua_pushvalue(state, key);
    const bool exists = lua_pcall(state, 2, 1, 0) == LUA_OK;
    lua_pop(state, 1);          // the result, or the error
    return exists;
}
} // namespace

int Environment::Impl::lValueNewIndex(lua_State* state)
{
    // Datatypes are immutable values. Without this the write fell through to
    // the raw userdata and reported "attempt to index Vector3 with 'X'".
    ValueBox* box = requireValueBox(state, 1);
    // *** NOT "?" *** -- a non-string key is refused with the same bare argument
    // error a read gives, which is what a client answers. Measured RAWIDX1:
    // `Vector3.new(1,2,3)[{}] = 1` is "invalid argument #2 (string expected, got
    // table)", where this host printed "? cannot be assigned to".
    const std::string name = checkMemberKey(state, 2, memberKeyCoercesNumber(box->typeName));

    // *** THREE DIFFERENT SENTENCES, AND Vector3 IS THE ODD ONE OUT. *** Swept
    // across fifteen datatypes against a real client 2026-08-30 (probe ASSIGN1):
    //
    //   Vector3.X = 1        X cannot be assigned to
    //   Vector2.X = 1        X member of Vector2 is read-only and cannot be
    //                        assigned to          ... and the same for Color3,
    //                        CFrame, UDim, UDim2, NumberRange, Rect, Ray,
    //                        Region3, Axes, BrickColor, the int16 vectors and
    //                        the keypoints -- thirteen of them
    //   EnumItem.Name = 1    Name is not a valid member of EnumItem
    //   UDim.Unknown = 1     Unknown is not a valid member of UDim
    //
    // This host used the Vector3 wording for everything. Vector3 keeps it here
    // because a Vector3 is a native vector rather than a boxed value and never
    // reaches this path -- lVectorNewIndex answers it, and is left alone.
    //
    // The unknown-member write is BARE even for datatypes whose READ quotes the
    // name (see usesQuotedMemberError). The two paths genuinely disagree on a
    // client, so they must disagree here.
    if (std::get_if<EnumValue>(&box->value))
        return raiseLuaError(state, "%s is not a valid member of EnumItem", name.c_str());
    if (!valueHasMember(state, 1, 2))
        return raiseLuaError(state, "%s is not a valid member of %s",
            name.c_str(), box->typeName.c_str());
    return raiseLuaError(state, "%s member of %s is read-only and cannot be assigned to",
        name.c_str(), box->typeName.c_str());
}

namespace { UDim2 checkUDim2(lua_State* state, int index);
            Vector3 checkVector3(lua_State* state, int index);
            bool tryVector3(lua_State* state, int index, Vector3& out); }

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
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<Vector3>(&other);
            if (!right) return raiseArgumentError(state, 2, "Vector3");
            if (method == "Dot") lua_pushnumber(state, asFloat32(dot(*left, *right)));
            else owner->pushValue(state, cross(*left, *right));
            return 1;
        }
        if (method == "Lerp")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<Vector3>(&other);
            if (!right) return raiseArgumentError(state, 2, "Vector3");
            const double alpha = luaL_checknumber(state, 3);
            owner->pushValue(state, add(*left, scale(subtract(*right, *left), alpha)));
            return 1;
        }
        // Componentwise helpers documented on both vector types.
        if (method == "Abs" || method == "Ceil" || method == "Floor" || method == "Sign")
        {
            const auto apply = [&](double value) {
                if (method == "Abs") return std::fabs(value);
                if (method == "Ceil") return std::ceil(value);
                if (method == "Floor") return std::floor(value);
                return value > 0.0 ? 1.0 : (value < 0.0 ? -1.0 : 0.0);
            };
            owner->pushValue(state, Vector3{apply(left->x), apply(left->y), apply(left->z)});
            return 1;
        }
        // Max/Min take a tuple of vectors, not a single one.
        if (method == "Max" || method == "Min")
        {
            Vector3 result = *left;
            const int top = lua_gettop(state);
            for (int index = 2; index <= top; ++index)
            {
                const Value other = owner->requireOperand(state, index);
                const auto* right = std::get_if<Vector3>(&other);
                if (!right) return raiseLuaTypeError(state, index, "Vector3");
                if (method == "Max")
                {
                    result = Vector3{std::max(result.x, right->x), std::max(result.y, right->y),
                                     std::max(result.z, right->z)};
                }
                else
                {
                    result = Vector3{std::min(result.x, right->x), std::min(result.y, right->y),
                                     std::min(result.z, right->z)};
                }
            }
            owner->pushValue(state, result);
            return 1;
        }
        if (method == "Angle")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<Vector3>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "Vector3");
            // *** ONE SQUARE ROOT OVER THE PRODUCT OF THE SQUARED LENGTHS, ***
            // float32 at every step -- not two magnitudes multiplied, and not
            // acos of a dot divided by them separately.
            //
            // The three are equal in exact arithmetic and not in float32, and the
            // difference is the whole defect: for (1,2,3) against (0.1,0.2,0.3) --
            // which are NOT proportional once stored as float32 -- this form gives
            // a cosine of exactly 1.0 and therefore an angle of exactly 0, which is
            // what a client answers. Dividing by two separately-rooted magnitudes
            // gives 0.9999999403953552 and an angle of 3.45e-04; the double-width
            // acos gives 1.49e-08; atan2 of the cross gives 1.19e-08.
            //
            // Measured, RBX_59 and RBX_62: all four captured Angle rows -- the
            // near-parallel pair, an exactly proportional pair, a vector against
            // itself, and a perpendicular pair -- reproduce only with this form.
            const auto r32 = [](double v) { return static_cast<double>(static_cast<float>(v)); };
            const auto lengthSquared = [&r32](const Vector3& v) {
                return r32(r32(r32(v.x * v.x) + r32(v.y * v.y)) + r32(v.z * v.z));
            };
            const double leftSquared = lengthSquared(*left);
            const double rightSquared = lengthSquared(*right);
            double angle = 0.0;
            if (leftSquared > 0.0 && rightSquared > 0.0)
            {
                const double product = r32(r32(r32(left->x * right->x) + r32(left->y * right->y))
                                           + r32(left->z * right->z));
                double cosine = r32(product / r32(std::sqrt(r32(leftSquared * rightSquared))));
                cosine = std::max(-1.0, std::min(1.0, cosine));
                angle = r32(std::acos(cosine));
            }
            // cross product falls on.
            if (!lua_isnoneornil(state, 3))
            {
                ValueBox* axisBox = requireValueBox(state, 3);
                if (const auto* axis = std::get_if<Vector3>(&axisBox->value))
                {
                    if (dot(cross(*left, *right), *axis) < 0.0)
                        angle = -angle;
                }
            }
            lua_pushnumber(state, angle);
            return 1;
        }
        if (method == "FuzzyEq")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<Vector3>(&other);
            const double epsilon = luaL_optnumber(state, 3, 1e-5);
            lua_pushboolean(state, right && magnitude(subtract(*left, *right)) <= epsilon);
            return 1;
        }
    }
    if (const auto* left = std::get_if<Vector2>(&box->value))
    {
        if (method == "Abs" || method == "Ceil" || method == "Floor" || method == "Sign")
        {
            const auto apply = [&](double value) {
                if (method == "Abs") return std::fabs(value);
                if (method == "Ceil") return std::ceil(value);
                if (method == "Floor") return std::floor(value);
                return value > 0.0 ? 1.0 : (value < 0.0 ? -1.0 : 0.0);
            };
            owner->pushValue(state, Vector2{apply(left->x), apply(left->y)});
            return 1;
        }
        if (method == "Max" || method == "Min")
        {
            Vector2 result = *left;
            const int top = lua_gettop(state);
            for (int index = 2; index <= top; ++index)
            {
                const Value other = owner->requireOperand(state, index);
                const auto* right = std::get_if<Vector2>(&other);
                if (!right) return raiseLuaTypeError(state, index, "Vector2");
                if (method == "Max")
                    result = Vector2{std::max(result.x, right->x), std::max(result.y, right->y)};
                else
                    result = Vector2{std::min(result.x, right->x), std::min(result.y, right->y)};
            }
            owner->pushValue(state, result);
            return 1;
        }
        if (method == "Cross")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<Vector2>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "Vector2");
            // The 2D cross product is the scalar z of the 3D one -- in float32,
            // each product rounded first. It was returned in double. 11/11, FIT1.
            const float x1 = static_cast<float>(left->x), y1 = static_cast<float>(left->y);
            const float x2 = static_cast<float>(right->x), y2 = static_cast<float>(right->y);
            lua_pushnumber(state, x1 * y2 - y1 * x2);
            return 1;
        }
        if (method == "Angle")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<Vector2>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "Vector2");
            // atan2f of the float32 cross against the float32 dot (it was double
            // throughout). Unsigned unless the caller asks for a signed angle.
            // 11/11 both ways, FIT1.
            const float x1 = static_cast<float>(left->x), y1 = static_cast<float>(left->y);
            const float x2 = static_cast<float>(right->x), y2 = static_cast<float>(right->y);
            float angle = ::atan2f(x1 * y2 - y1 * x2, x1 * x2 + y1 * y2);
            if (!lua_toboolean(state, 3))
                angle = std::fabs(angle);
            lua_pushnumber(state, angle);
            return 1;
        }
        if (method == "FuzzyEq")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<Vector2>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "Vector2");
            // The shared relative rule (rbxf::fuzzy). The tolerance defaults to
            // 1e-5, must be a NUMBER when given -- an explicit nil is refused --
            // and above 0.1 or below 0 is refused, all measured (FIT1-FIT3).
            float epsilon = 1e-5f;
            if (lua_gettop(state) >= 3)
            {
                if (!lua_isnumber(state, 3))
                    return raiseLuaError(state,
                        "invalid argument #3 to 'FuzzyEq' (number expected, got %s)",
                        luaL_typename(state, 3));
                epsilon = static_cast<float>(lua_tonumber(state, 3));
                if (!(epsilon >= 0.0f && epsilon <= 0.1f))
                    return raiseLuaError(state,
                        "The eps value provided to FuzzyEq should be a small positive value <= 0.1");
            }
            lua_pushboolean(state,
                rbxf::fuzzy(static_cast<float>(left->x), static_cast<float>(right->x), epsilon)
                && rbxf::fuzzy(static_cast<float>(left->y), static_cast<float>(right->y), epsilon));
            return 1;
        }

        if (method == "Dot")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<Vector2>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "Vector2");
            // Float32, left to right; it was double. 11/11, FIT1.
            const float x1 = static_cast<float>(left->x), y1 = static_cast<float>(left->y);
            const float x2 = static_cast<float>(right->x), y2 = static_cast<float>(right->y);
            lua_pushnumber(state, x1 * x2 + y1 * y2);
            return 1;
        }
        if (method == "Lerp")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<Vector2>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "Vector2");
            const double alpha = luaL_checknumber(state, 3);
            owner->pushValue(state, Vector2{lerpFloat32(left->x, right->x, alpha),
                                            lerpFloat32(left->y, right->y, alpha)});
            return 1;
        }
    }
    if (const auto* left = std::get_if<Color3>(&box->value))
    {
        if (method == "Lerp")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<Color3>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "Color3");
            // Every step in float32, the parameter included. Measured:
            // Color3.new(1,1,1):Lerp(Color3.new(0,0,0), 1/3) is
            // 0.66666662693023682 on a client, which is one ulp BELOW
            // float32(2/3) = 0.66666668653488159 -- so it is not computed in
            // double and rounded once at the end.
            const double alpha = asFloat32(luaL_checknumber(state, 3));
            const auto mix = [&](double from, double to) {
                return asFloat32(from + asFloat32(asFloat32(to - from) * alpha));
            };
            owner->pushValue(state, Color3{
                mix(left->r, right->r),
                mix(left->g, right->g),
                mix(left->b, right->b),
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
            lua_pushnumber(state, asFloat32(hue));
            lua_pushnumber(state, asFloat32(maximum <= 1e-12 ? 0.0 : delta / maximum));
            lua_pushnumber(state, asFloat32(maximum));
            return 3;
        }
    }
    if (const auto* left = std::get_if<CFrame>(&box->value))
    {
        // The inverse: the transpose, and 0 - (R^T p) summed left to right in
        // float32. Negating the sum instead -- which this did, in double --
        // answers -0 for the identity's translation where a client answers 0,
        // and the double accumulation was one ULP out on most frames. 16/16,
        // FIT1 (2026-10-16).
        const auto inverseOf = [](const CFrame& frame) {
            const rbxf::M3 transposed = rbxf::transpose(rbxf::load(frame.rotation));
            const rbxf::V3 rotated = rbxf::apply(transposed, rbxf::load(frame.position));
            CFrame result;
            result.rotation = rbxf::store(transposed);
            result.position = rbxf::store(
                rbxf::V3{0.0f - rotated.x, 0.0f - rotated.y, 0.0f - rotated.z});
            return result;
        };
        if (method == "Inverse")
        {
            owner->pushValue(state, inverseOf(*left));
            return 1;
        }
        if (method == "Lerp")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<CFrame>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "CFrame");
            const double alpha = luaL_checknumber(state, 3);
            // The position is a + (b - a) * t in float32 (16/16, FIT1). The
            // rotation is a quaternion slerp: this interpolated the nine matrix
            // components linearly, which is not a rotation at all away from the
            // endpoints. See rbxf::slerp for how close the rotation is.
            CFrame result;
            result.position = Vector3{lerpFloat32(left->position.x, right->position.x, alpha),
                                      lerpFloat32(left->position.y, right->position.y, alpha),
                                      lerpFloat32(left->position.z, right->position.z, alpha)};
            result.rotation = rbxf::store(rbxf::slerp(rbxf::load(left->rotation),
                                                      rbxf::load(right->rotation),
                                                      static_cast<float>(alpha)));
            owner->pushValue(state, result);
            return 1;
        }
        if (method == "ToWorldSpace")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<CFrame>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "CFrame");
            owner->pushValue(state, multiply(*left, *right));
            return 1;
        }
        if (method == "PointToWorldSpace" || method == "VectorToWorldSpace")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<Vector3>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "Vector3");
            if (method == "VectorToWorldSpace")
            {
                // R v alone. Transforming the point and subtracting the position
                // back out -- what this did -- is a different number in float32,
                // and not even exact for a frame with no rotation:
                // CFrame.new(v1):VectorToWorldSpace(v2) must be v2 itself.
                // 16/16, FIT1.
                owner->pushValue(state, rbxf::store(rbxf::apply(rbxf::load(left->rotation),
                                                                rbxf::load(*right))));
                return 1;
            }
            owner->pushValue(state, transformPoint(*left, *right));
            return 1;
        }
        // FuzzyEq compares the POSITIONS and the RELATIVE ROTATION A^T B against
        // the identity, each component with the shared rbxf::fuzzy rule. Not the
        // nine raw components: a client answers FALSE for a non-orthonormal
        // frame compared with ITSELF (FIT1, FIT3), which only a relative
        // rotation explains. The tolerance defaults to 1e-5, must be a NUMBER
        // when given (an explicit nil is refused), and above 0.1 is refused --
        // all measured. 240/240 positional and 18/18 rotational rows reproduce
        // except two borderline rows of a deliberately non-orthonormal frame.
        if (method == "FuzzyEq")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<CFrame>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "CFrame");
            float epsilon = 1e-5f;
            if (lua_gettop(state) >= 3)
            {
                if (!lua_isnumber(state, 3))
                    return raiseLuaError(state,
                        "invalid argument #3 to 'FuzzyEq' (number expected, got %s)",
                        luaL_typename(state, 3));
                epsilon = static_cast<float>(lua_tonumber(state, 3));
                if (!(epsilon >= 0.0f && epsilon <= 0.1f))
                    return raiseLuaError(state,
                        "The eps value provided to FuzzyEq should be a small positive value <= 0.1");
            }
            bool same = rbxf::fuzzy(static_cast<float>(left->position.x),
                                    static_cast<float>(right->position.x), epsilon)
                     && rbxf::fuzzy(static_cast<float>(left->position.y),
                                    static_cast<float>(right->position.y), epsilon)
                     && rbxf::fuzzy(static_cast<float>(left->position.z),
                                    static_cast<float>(right->position.z), epsilon);
            const rbxf::M3 relative = rbxf::multiply(rbxf::transpose(rbxf::load(left->rotation)),
                                                     rbxf::load(right->rotation));
            static constexpr float kIdentity[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            for (std::size_t index = 0; same && index < 9; ++index)
                same = rbxf::fuzzy(kIdentity[index], relative[index], epsilon);
            lua_pushboolean(state, same ? 1 : 0);
            return 1;
        }
        if (method == "ToObjectSpace" || method == "PointToObjectSpace"
            || method == "VectorToObjectSpace")
        {
            const Value other = owner->requireOperand(state, 2);
            if (method == "ToObjectSpace")
            {
                const auto* right = std::get_if<CFrame>(&other);
                if (!right) return raiseLuaTypeError(state, 2, "CFrame");
                // Inverse() * other, with the inverse's own rounding. Rotating the
                // difference of the positions directly fits 5/16; this, 16/16.
                owner->pushValue(state, multiply(inverseOf(*left), *right));
                return 1;
            }
            const auto* right = std::get_if<Vector3>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "Vector3");
            // SUBTRACT FIRST, then rotate. Rotating the point and adding the
            // inverse's translation is the same value in exact arithmetic and a
            // different one in floating point: cf:PointToObjectSpace(cf.Position)
            // is the zero vector by construction, and a client returns exactly 0
            // where that returned 5.9e-09 (RBX_60). And nothing is added after the
            // rotation -- adding a zero translation turned a -0 into +0. 16/16,
            // FIT1.
            const rbxf::M3 transposed = rbxf::transpose(rbxf::load(left->rotation));
            rbxf::V3 relative = rbxf::load(*right);
            if (method == "PointToObjectSpace")
            {
                const rbxf::V3 p = rbxf::load(left->position);
                relative = {relative.x - p.x, relative.y - p.y, relative.z - p.z};
            }
            owner->pushValue(state, rbxf::store(rbxf::apply(transposed, relative)));
            return 1;
        }
        // The four Euler extractions share G3D's toEulerAngles* (rbxf::toEuler),
        // in float32 with the UCRT's asinf. ToEulerAngles(order) honours all six
        // orders: it used to honour two and answer XYZ for the other four.
        if (method == "ToEulerAngles" || method == "ToEulerAnglesXYZ"
            || method == "ToEulerAnglesYXZ" || method == "ToOrientation")
        {
            std::string order = "XYZ";
            if (method == "ToEulerAnglesYXZ" || method == "ToOrientation")
            {
                order = "YXZ";
            }
            else if (method == "ToEulerAngles")
            {
                if (ValueBox* orderBox = testBox<ValueBox>(state, 2, valueMetatableName("EnumItem")))
                {
                    if (const auto* item = std::get_if<EnumValue>(&orderBox->value))
                        order = item->itemName;
                }
                else if (lua_isstring(state, 2))
                {
                    order = lua_tostring(state, 2);
                }
            }
            float x = 0.0f, y = 0.0f, z = 0.0f;
            rbxf::toEuler(rbxf::load(left->rotation), order, x, y, z);
            lua_pushnumber(state, x);
            lua_pushnumber(state, y);
            lua_pushnumber(state, z);
            return 3;
        }
        if (method == "ToAxisAngle")
        {
            rbxf::V3 axis{1.0f, 0.0f, 0.0f};
            float angle = 0.0f;
            rbxf::toAxisAngle(rbxf::load(left->rotation), axis, angle);
            owner->pushValue(state, rbxf::store(axis));
            lua_pushnumber(state, angle);
            return 2;
        }
        if (method == "AngleBetween")
        {
            const Value other = owner->requireOperand(state, 2);
            const auto* right = std::get_if<CFrame>(&other);
            if (!right) return raiseLuaTypeError(state, 2, "CFrame");
            // *** IN DOUBLE, unlike everything around it. *** The answer is not a
            // float32 (3.1177239127387848 on a client), so this one is computed
            // from the float32 components in double: the trace of A^T B, each
            // diagonal term summed over k left to right, then acos((t - 1) * 0.5).
            // 29/30 (FIT2); the thirtieth is one double ULP, an acos difference.
            double trace = 0.0;
            for (int d = 0; d < 3; ++d)
                trace += left->rotation[0 * 3 + d] * right->rotation[0 * 3 + d]
                       + left->rotation[1 * 3 + d] * right->rotation[1 * 3 + d]
                       + left->rotation[2 * 3 + d] * right->rotation[2 * 3 + d];
            const double cosine = std::clamp((trace - 1.0) * 0.5, -1.0, 1.0);
            lua_pushnumber(state, std::acos(cosine));
            return 1;
        }
        if (method == "Orthonormalize")
        {
            CFrame result = *left;
            result.rotation = orthonormalize(left->rotation);
            owner->pushValue(state, result);
            return 1;
        }
        if (method == "components" || method == "GetComponents")
        {
            lua_pushnumber(state, left->position.x); lua_pushnumber(state, left->position.y); lua_pushnumber(state, left->position.z);
            for (double component : left->rotation) lua_pushnumber(state, component);
            return 12;
        }
    }
    // UDim2:Lerp(goal, alpha). A documented Roblox method this host lacked, so
    // a script that tweened a UDim2 got "does not support method Lerp".
    if (const auto* udim2Left = std::get_if<UDim2>(&box->value); udim2Left && method == "Lerp")
    {
        const UDim2 goal = checkUDim2(state, 2);
        const double alpha = luaL_checknumber(state, 3);
        const auto mix = [alpha](double from, double to) { return lerpFloat32(from, to, alpha); };
        // The offsets ROUND, half away from zero -- they used to truncate.
        // Measured 336/336 (FIT1, 2026-10-16), ties included: 22 -> 169 at
        // 0.4554 is 88.94 and a client answers 89 where truncation gave 88. A
        // Luraph v15.1 build lerps a UDim2 into a Path2DControlPoint it measures.
        const auto offset = [&mix](double from, double to) {
            return static_cast<std::int32_t>(std::round(mix(from, to)));
        };
        owner->pushValue(state, UDim2{
            {mix(udim2Left->x.scale, goal.x.scale), offset(udim2Left->x.offset, goal.x.offset)},
            {mix(udim2Left->y.scale, goal.y.scale), offset(udim2Left->y.offset, goal.y.offset)}});
        return 1;
    }

    return raiseLuaError(state, "%s does not support method %s", box->typeName.c_str(), method.c_str());
}

int Environment::Impl::lValueToString(lua_State* state)
{
    ValueBox* box = requireValueBox(state, 1);
    const std::string text = robloxValueToString(box->value);
    lua_pushlstring(state, text.data(), text.size());
    return 1;
}

// *** COMPONENTWISE, NOT BY FORMATTED STRING. *** This compared
// robloxValueToString of each side, which makes any two values that PRINT the
// same compare equal. A client does not do that, and the difference is
// measurable rather than theoretical (studio-harness/EQ1.txt):
//
//     a = Color3.new(0.050980392843484879, ...)
//     b = Color3.new(0.050980396568775177, ...)
//     tostring(a) == tostring(b)   -- BOTH "0.0509804, 0.411765, 0.67451"
//     a == b                       -- FALSE on a client, was TRUE here
//
// Those are adjacent float32s, and SelectionBox.Color3 vs .SurfaceColor3 are
// exactly that pair. The string form is six digits for Color3, so it could never
// separate them. It also could not separate anything past nine digits for the
// %.9g types.
//
// Values are stored already narrowed to float32, so an exact componentwise
// compare is the right test: a client answers TRUE for
// Vector3.new(1/3) == Vector3.new(1/3 + 1e-9) because both narrow to the same
// float32, and FALSE for Vector2.new(1/3) == Vector2.new(0.3333333) because
// they do not. Both reproduced.
static bool robloxValuesEqual(const Value& left, const Value& right)
{
    if (left.index() != right.index())
        return false;
    return std::visit([&right](const auto& item) -> bool {
        using T = std::decay_t<decltype(item)>;
        const auto& other = std::get<T>(right);
        if constexpr (std::is_same_v<T, std::monostate>) return true;
        else if constexpr (std::is_same_v<T, Vector2>)
            return item.x == other.x && item.y == other.y;
        else if constexpr (std::is_same_v<T, Vector3>)
            return item.x == other.x && item.y == other.y && item.z == other.z;
        else if constexpr (std::is_same_v<T, Color3>)
            return item.r == other.r && item.g == other.g && item.b == other.b;
        else if constexpr (std::is_same_v<T, UDim>)
            return item.scale == other.scale && item.offset == other.offset;
        else if constexpr (std::is_same_v<T, UDim2>)
            return item.x.scale == other.x.scale && item.x.offset == other.x.offset
                && item.y.scale == other.y.scale && item.y.offset == other.y.offset;
        else if constexpr (std::is_same_v<T, CFrame>)
            return item.position.x == other.position.x && item.position.y == other.position.y
                && item.position.z == other.position.z && item.rotation == other.rotation;
        else if constexpr (std::is_same_v<T, NumberRange>)
            return item.minimum == other.minimum && item.maximum == other.maximum;
        else if constexpr (std::is_same_v<T, Rect>)
            return item.minimum.x == other.minimum.x && item.minimum.y == other.minimum.y
                && item.maximum.x == other.maximum.x && item.maximum.y == other.maximum.y;
        else if constexpr (std::is_same_v<T, EnumValue>)
            return item.enumName == other.enumName && item.itemName == other.itemName
                && item.value == other.value;
        else if constexpr (std::is_same_v<T, InstanceRef>)
            return item.value.lock() == other.value.lock();
        else if constexpr (std::is_same_v<T, std::shared_ptr<const RecordValue>>)
            // Records are sequences of named fields; their equality is not
            // measured, so the old string comparison stands for them alone.
            return robloxValueToString(Value{item}) == robloxValueToString(Value{other});
        else return item == other;   // bool, int64, double, string
    }, left);
}

int Environment::Impl::lValueEqual(lua_State* state)
{
    ValueBox* left = testValueBox(state, 1);
    ValueBox* right = testValueBox(state, 2);
    lua_pushboolean(state, left && right && left->typeName == right->typeName &&
        robloxValuesEqual(left->value, right->value));
    return 1;
}

// Vector3 is the native vector type, so an argument that arrives as one is not
// a ValueBox and every site that demanded a box stopped accepting it. That took
// out CFrame * Vector3, CFrame +/- Vector3, and every CFrame and Vector method
// with a Vector3 parameter -- the most ordinary operations there are.
Value Environment::Impl::requireOperand(lua_State* state, int index)
{
    Value value;
    std::string error;
    if (!readValue(state, index, value, error))
        raiseLuaTypeError(state, index, "Roblox datatype");
    return value;
}

// The owner comes from whichever side is boxed; a metamethod on this metatable
// cannot fire unless at least one of them is.
Environment::Impl* Environment::Impl::operandOwner(lua_State* state)
{
    if (ValueBox* box = testValueBox(state, 1))
        return static_cast<Impl*>(box->owner);
    if (ValueBox* box = testValueBox(state, 2))
        return static_cast<Impl*>(box->owner);
    return nullptr;
}

int Environment::Impl::lValueAdd(lua_State* state)
{
    Impl* owner = operandOwner(state);
    if (!owner) return raiseLuaError(state, "attempt to add incompatible Roblox datatypes");
    const Value leftValue = owner->requireOperand(state, 1);
    const Value rightValue = owner->requireOperand(state, 2);
    const Value* left = &leftValue;
    const Value* right = &rightValue;
    if (const auto* a = std::get_if<CFrame>(left))
        if (const auto* b = std::get_if<Vector3>(right))
        {
            CFrame moved = *a;
            moved.position = add(moved.position, *b);
            owner->pushValue(state, moved);
            return 1;
        }
    if (const auto* a = std::get_if<Vector3>(left))
        if (const auto* b = std::get_if<Vector3>(right)) { owner->pushValue(state, add(*a, *b)); return 1; }
    if (const auto* a = std::get_if<Vector2>(left))
        if (const auto* b = std::get_if<Vector2>(right)) { owner->pushValue(state, Vector2{a->x + b->x, a->y + b->y}); return 1; }
    if (const auto* a = std::get_if<UDim2>(left))
        if (const auto* b = std::get_if<UDim2>(right))
        {
            owner->pushValue(state, UDim2{{a->x.scale + b->x.scale, a->x.offset + b->x.offset}, {a->y.scale + b->y.scale, a->y.offset + b->y.offset}});
            return 1;
        }
    if (const auto* a = std::get_if<UDim>(left))
        if (const auto* b = std::get_if<UDim>(right))
        { owner->pushValue(state, UDim{a->scale + b->scale, a->offset + b->offset}); return 1; }
    return raiseLuaError(state, "attempt to add incompatible Roblox datatypes");
}

int Environment::Impl::lValueSubtract(lua_State* state)
{
    Impl* owner = operandOwner(state);
    if (!owner) return raiseLuaError(state, "attempt to subtract incompatible Roblox datatypes");
    const Value leftValue = owner->requireOperand(state, 1);
    const Value rightValue = owner->requireOperand(state, 2);
    const Value* left = &leftValue;
    const Value* right = &rightValue;
    if (const auto* a = std::get_if<CFrame>(left))
        if (const auto* b = std::get_if<Vector3>(right))
        {
            CFrame moved = *a;
            moved.position = subtract(moved.position, *b);
            owner->pushValue(state, moved);
            return 1;
        }
    if (const auto* a = std::get_if<Vector3>(left))
        if (const auto* b = std::get_if<Vector3>(right)) { owner->pushValue(state, subtract(*a, *b)); return 1; }
    if (const auto* a = std::get_if<Vector2>(left))
        if (const auto* b = std::get_if<Vector2>(right)) { owner->pushValue(state, Vector2{a->x - b->x, a->y - b->y}); return 1; }
    if (const auto* a = std::get_if<UDim2>(left))
        if (const auto* b = std::get_if<UDim2>(right))
        {
            owner->pushValue(state, UDim2{{a->x.scale - b->x.scale, a->x.offset - b->x.offset},
                                          {a->y.scale - b->y.scale, a->y.offset - b->y.offset}});
            return 1;
        }
    if (const auto* a = std::get_if<UDim>(left))
        if (const auto* b = std::get_if<UDim>(right))
        { owner->pushValue(state, UDim{a->scale - b->scale, a->offset - b->offset}); return 1; }
    return raiseLuaError(state, "attempt to subtract incompatible Roblox datatypes");
}

int Environment::Impl::lValueMultiply(lua_State* state)
{
    ValueBox* left = testValueBox(state, 1);
    ValueBox* right = testValueBox(state, 2);
    Impl* owner = left ? static_cast<Impl*>(left->owner) : (right ? static_cast<Impl*>(right->owner) : nullptr);
    if (!owner) return raiseLuaError(state, "attempt to multiply unsupported values");

    // The right operand may be the native vector type rather than a box, which
    // is what took CFrame * Vector3 out.
    if (left && std::holds_alternative<CFrame>(left->value))
    {
        const CFrame& frame = std::get<CFrame>(left->value);
        const Value other = owner->requireOperand(state, 2);
        if (const auto* otherFrame = std::get_if<CFrame>(&other)) { owner->pushValue(state, multiply(frame, *otherFrame)); return 1; }
        if (const auto* point = std::get_if<Vector3>(&other)) { owner->pushValue(state, transformPoint(frame, *point)); return 1; }
        if (const auto* factor = std::get_if<double>(&other))
        {
            CFrame scaled = frame;
            scaled.position = scale(scaled.position, *factor);
            owner->pushValue(state, scaled);
            return 1;
        }
    }

    // Vector against vector is component-wise, which Vector3 gets for free by
    // being the native vector type and Vector2 was missing entirely.
    if (left && right)
    {
        if (const auto* a = std::get_if<Vector2>(&left->value))
            if (const auto* b = std::get_if<Vector2>(&right->value))
            { owner->pushValue(state, Vector2{a->x * b->x, a->y * b->y}); return 1; }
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
        if (const auto* value = std::get_if<UDim>(&vector->value))
        { owner->pushValue(state, UDim{value->scale * factor, static_cast<std::int32_t>(value->offset * factor)}); return 1; }
        if (const auto* value = std::get_if<UDim2>(&vector->value))
        {
            owner->pushValue(state, UDim2{
                {value->x.scale * factor, static_cast<std::int32_t>(value->x.offset * factor)},
                {value->y.scale * factor, static_cast<std::int32_t>(value->y.offset * factor)}});
            return 1;
        }
    }
    return raiseLuaError(state, "attempt to multiply incompatible Roblox datatypes");
}

int Environment::Impl::lValueDivide(lua_State* state)
{
    return lValueDivideBy(state, false);
}

// Floor division, the same shapes as ordinary division.
int Environment::Impl::lValueFloorDivide(lua_State* state)
{
    return lValueDivideBy(state, true);
}

int Environment::Impl::lValueDivideBy(lua_State* state, bool floored)
{
    ValueBox* left = requireValueBox(state, 1);
    Impl* owner = static_cast<Impl*>(left->owner);
    const auto apply = [&](double a, double b) {
        const double quotient = a / b;
        return floored ? std::floor(quotient) : quotient;
    };

    // Component-wise against another vector, which Vector3 gets for free by
    // being the native vector type and Vector2 was missing entirely.
    if (ValueBox* right = testValueBox(state, 2))
    {
        if (const auto* a = std::get_if<Vector2>(&left->value))
            if (const auto* b = std::get_if<Vector2>(&right->value))
            { owner->pushValue(state, Vector2{apply(a->x, b->x), apply(a->y, b->y)}); return 1; }
        return raiseLuaError(state, "attempt to divide incompatible Roblox datatypes");
    }

    const double divisor = luaL_checknumber(state, 2);
    if (std::abs(divisor) <= std::numeric_limits<double>::epsilon())
        return raiseLuaError(state, "division by zero");
    if (const auto* value = std::get_if<Vector3>(&left->value))
    {
        owner->pushValue(state, Vector3{apply(value->x, divisor), apply(value->y, divisor),
                                        apply(value->z, divisor)});
        return 1;
    }
    if (const auto* value = std::get_if<Vector2>(&left->value))
    {
        if (!floored)
        {
            // Vector2 / number is a float32 RECIPROCAL MULTIPLY on a client --
            // 11/11 that way, 3/11 dividing (FIT1). Vector3 / number divides
            // (16/16): the two types are implemented differently.
            const float inverse = 1.0f / static_cast<float>(divisor);
            owner->pushValue(state, Vector2{static_cast<float>(value->x) * inverse,
                                            static_cast<float>(value->y) * inverse});
            return 1;
        }
        owner->pushValue(state, Vector2{apply(value->x, divisor), apply(value->y, divisor)});
        return 1;
    }
    return raiseLuaError(state, "attempt to divide incompatible Roblox datatype");
}

int Environment::Impl::lValueUnaryMinus(lua_State* state)
{
    ValueBox* value = requireValueBox(state, 1);
    Impl* owner = static_cast<Impl*>(value->owner);
    if (const auto* vector = std::get_if<Vector3>(&value->value)) { owner->pushValue(state, scale(*vector, -1.0)); return 1; }
    if (const auto* vector = std::get_if<Vector2>(&value->value)) { owner->pushValue(state, Vector2{-vector->x, -vector->y}); return 1; }
    if (const auto* dimension = std::get_if<UDim>(&value->value))
    { owner->pushValue(state, UDim{-dimension->scale, -dimension->offset}); return 1; }
    if (const auto* dimension = std::get_if<UDim2>(&value->value))
    {
        owner->pushValue(state, UDim2{{-dimension->x.scale, -dimension->x.offset},
                                      {-dimension->y.scale, -dimension->y.offset}});
        return 1;
    }
    return raiseLuaError(state, "attempt to negate incompatible Roblox datatype");
}

int Environment::Impl::lSignalIndex(lua_State* state)
{
    SignalBox* signal = testBox<SignalBox>(state, 1, kSignalMeta);
    if (!signal) return raiseLuaTypeError(state, 1, "RBXScriptSignal");
    Impl* owner = static_cast<Impl*>(signal->owner);
    const std::string key = checkMemberKey(state, 2, true);
    if (key == "Connect" || key == "connect") owner->pushOwnerClosure(state, &lSignalConnect, owner->internName(key));
    else if (key == "Once") owner->pushOwnerClosure(state, &lSignalOnce, "Once");
    // ConnectParallel differs from Connect only in running the handler in a
    // parallel phase. Nothing here runs in parallel, so it connects the same
    // way; a script that calls it needs the member to exist and the connection
    // to fire, both of which it now gets.
    else if (key == "ConnectParallel")
        owner->pushOwnerClosure(state, &lSignalConnectParallel, "ConnectParallel");
    else if (key == "Wait" || key == "wait") owner->pushYieldingOwnerClosure(state, &lSignalWait, owner->internName(key));
    else if (key == "Fire") owner->pushOwnerClosure(state, &lSignalFire, "Fire");
    // Same rule as every other Roblox userdata: an unknown member throws.
    else return raiseLuaError(state, "%s is not a valid member of RBXScriptSignal", key.c_str());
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

// *** ConnectParallel GATES ON AN ACTOR and this host has none, so it always
// refuses -- which is what a client does for a script that is not rooted under
// one. It used to share lSignalConnect and raise a plain missing-argument error
// instead. Measured, RBX_121; the trailing full stop is a client's.
int Environment::Impl::lSignalConnectParallel(lua_State* state)
{
    return raiseLuaError(state,
        "Scripts that connect in parallel must be rooted under an Actor.");
}

int Environment::Impl::lSignalConnect(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ActiveStateScope scope(owner, state);
    SignalBox* signal = testBox<SignalBox>(state, 1, kSignalMeta);
    if (!signal) return raiseLuaTypeError(state, 1, "RBXScriptSignal");

    // MEASURED: a non-function second argument does NOT raise. A client prints
    //     Attempt to connect failed: Passed value is not a function
    // to the console and RETURNS A CONNECTION. This host raised, which inverts
    // a pcall around it -- false there, true here -- and that is the same shape
    // as the FromName defect, in a region this sample harvests errors from.
    //
    // The connection is left with callbackRef == LUA_NOREF, which the dispatch
    // loop already skips, so it exists and never fires.
    //
    // NOT MEASURED: whether the returned connection reports Connected == true.
    // It is left true here because nothing disconnected it.
    const bool callable = lua_type(state, 2) == LUA_TFUNCTION;
    if (!callable)
        std::fputs("Attempt to connect failed: Passed value is not a function\n", stderr);

    const std::shared_ptr<Instance> instance = signal->instance.lock();
    if (!instance) return raiseLuaError(state, "cannot connect to a destroyed signal source");
    auto connection = std::make_shared<ConnectionRecord>();
    if (callable)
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
    const std::string key = checkMemberKey(state, 2, true);
    if (key == "Connected")
    {
        lua_pushboolean(state, box->connection && box->connection->connected);
        return 1;
    }
    if (key == "Disconnect" || key == "disconnect")
    {
        owner->pushOwnerClosure(state, &lConnectionDisconnect, owner->internName(key));
        return 1;
    }
    return raiseLuaError(state, "%s is not a valid member of RBXScriptConnection", key.c_str());
}

// *** A WRITE ANSWERS "is not a valid member", EVEN FOR A MEMBER THAT READS. ***
// c.Connected reads fine, but assigning to it is refused the same way an unknown
// member is -- Roblox does not distinguish read-only from unknown here, unlike
// the value datatypes, which say "... is read-only and cannot be assigned to".
// Measured 2026-08-30 (probe SIGNAL1):
//
//     c.Connected = false   Connected is not a valid member of RBXScriptConnection
//
// There was no __newindex at all, so the write fell through to the raw userdata
// and reported Luau's "attempt to index RBXScriptConnection with 'Connected'",
// which names no datatype a script would recognise.
int Environment::Impl::lConnectionNewIndex(lua_State* state)
{
    if (!testBox<ConnectionBox>(state, 1, kConnectionMeta))
        return raiseLuaTypeError(state, 1, "RBXScriptConnection");
    const std::string keyStorage = checkMemberKey(state, 2, true);
    return raiseLuaError(state, "%s is not a valid member of RBXScriptConnection",
        keyStorage.c_str());
}

int Environment::Impl::lConnectionDisconnect(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ConnectionBox* box = testBox<ConnectionBox>(state, 1, kConnectionMeta);
    // Not the "Expected ':' not '.'" wording: measured against a client,
    // RBXScriptConnection methods raise the ordinary Luau argument error. That
    // rule is for Instance member functions only -- applying it here would
    // break a case that already matches.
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
    // Instance.new only accepts classes the API dump does not tag NotCreatable.
    // Accepting anything made Instance.new("NoSuchClass") succeed, which is a
    // one-call tamper check.
    // No position prefix -- measured for an unknown class, the empty string and
    // a number coerced to one.
    // ...or a class the host made (xdebug.add_class)
    if (!customluau::robloxclasses::isCreatable(className) && !owner->customClasses.count(className))
        return raiseBareLuaError(state,
            "Unable to create an Instance of type \"" + className + "\"");
    std::shared_ptr<Instance> instance = owner->model.createInstance(className);
    if (!lua_isnoneornil(state, 2))
    {
        const std::shared_ptr<Instance> parent = owner->readInstance(state, 2);
        std::string error;
        if (!instance->setParent(parent, error))
            return raiseBareLuaError(state, error);
    }
    owner->pushInstance(state, instance);
    return 1;
}

int Environment::Impl::lVector2New(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, Vector2{coerceNumber(state, 1), coerceNumber(state, 2)});
    return 1;
}

int Environment::Impl::lVector3New(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, Vector3{
        coerceNumber(state, 1),
        coerceNumber(state, 2),
        coerceNumber(state, 3),
    });
    return 1;
}

int Environment::Impl::lColor3New(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, Color3{
        coerceNumber(state, 1),
        coerceNumber(state, 2),
        coerceNumber(state, 3),
    });
    return 1;
}

int Environment::Impl::lColor3FromRGB(lua_State* state)
{
    // *** A CLIENT DEFAULTS THE MISSING ARGUMENTS TO ZERO; this raised. ***
    // Color3.fromRGB() answers "0, 0, 0" and both UDim2 forms answer
    // "{0, 0}, {0, 0}". Measured, RBX_121 -- and it is the dangerous direction,
    // because a probe that only asks "did the call work" sees the opposite.
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, Color3{
        // Color3.fromRGB DIVIDES by 255. BrickColor's stored colour multiplies
        // by a float32 reciprocal instead -- two different code paths on a
        // client, measured to disagree at 58, 125, 3 and 248, and one formula
        // cannot serve both. See channelFrom255 for the other one.
        // *** NOT CLAMPED. *** A client divides and stops -- fromRGB(300, -5, 0)
        // answers 1.17647, -0.0196078, 0, not 1, 0, 0. Measured 2026-08-30
        // (probe CLAMP1). Color3.new is unclamped here too, so clamping only
        // this one made the two constructors disagree about the same channel.
        luaL_optnumber(state, 1, 0) / 255.0,
        luaL_optnumber(state, 2, 0) / 255.0,
        luaL_optnumber(state, 3, 0) / 255.0,
    });
    return 1;
}

// Color3.fromHex was missing entirely -- the call raised "attempt to call a
// nil value" where a client returns a colour. These samples enumerate the
// datatype surface BY NAME, so an absent function is a fingerprint difference as
// well as a functional gap. Measured: fromHex("112233").G is 0.13333334028720856
// on a client, i.e. 0x22/255 rounded to float32.
int Environment::Impl::lColor3FromHex(lua_State* state)
{
    // A bespoke sentence, not the luaL_ wording. Measured, RBX_121.
    if (lua_gettop(state) < 1)
        raiseBareLuaError(state, "Color3.fromHex requires one argument");
    Impl* owner = upvalueOwner(state);
    std::string text = luaL_checkstring(state, 1);
    if (!text.empty() && text.front() == '#')
        text.erase(text.begin());
    const auto digit = [state](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        raiseBareLuaError(state, "invalid hexadecimal string for Color3.fromHex");
    };
    double channels[3] = {0.0, 0.0, 0.0};
    if (text.size() == 6)
        for (int index = 0; index < 3; ++index)
            channels[index] = (digit(text[index * 2]) * 16 + digit(text[index * 2 + 1])) / 255.0;
    else if (text.size() == 3)
        // The short form repeats each digit, so "f0a" is "ff00aa".
        for (int index = 0; index < 3; ++index)
            channels[index] = (digit(text[index]) * 17) / 255.0;
    else
        raiseBareLuaError(state, "invalid hexadecimal string for Color3.fromHex");
    owner->pushValue(state, Color3{channels[0], channels[1], channels[2]});
    return 1;
}

// *** A CHROMATIC COLOUR WHOSE HUE IS EXACTLY 0 REPORTS 1, NOT 0. *** Measured
// 2026-08-30 (probes APIGAP1 and HSV2, 25 colours around the wheel) against a
// real client:
//
//     Color3.new(1, 0, 0)       -> 1        1  1      (textbook says hue 0)
//     Color3.new(1, 0.25, 0.25) -> 1        0.75  1
//     Color3.new(1, 0.999, 0.999) -> 1      0.001 1
//     Color3.new(1, 0.0001, 0)  -> 1.667e-05    1  1
//     Color3.new(1, 0, 0.0001)  -> 0.99998331   1  1
//
// The last two are the point: hue is CONTINUOUS either side of red, running up
// to just under 1 and starting again just above 0, and only the exact-zero case
// answers 1. So it is not "red is at 1"; it is the half-open interval (0, 1]
// with a single discontinuity. Writing the textbook formula would have returned
// 0 for pure red, which is the most likely colour anything actually tests.
//
// An ACHROMATIC colour still answers 0: white, black and grey all give hue 0,
// so the rule is conditioned on there being a hue at all.
//
// *** 23 OF THE 25 CAPTURED COLOURS MATCH EXACTLY. TWO DO NOT, AND THE REASON
// IS NOT KNOWN. *** They are recorded here rather than fitted to, because a
// constant chosen to make two points agree is how a wrong rule gets frozen in:
//
//     Color3.new(0.6, 0.4, 0.2)     client 0.083333335816860199
//                                     here 0.083333328366279602   (one ULP)
//     Color3.new(1, 0.0001, 0)      client 1.6669431715854444e-05
//                                     here 1.6666666851961054e-05 (1.7e-4 rel)
//
// The first is a single ULP and could be an ordering difference. The second is
// far too large for float32 rounding, so something structural differs on a
// near-zero hue -- and its mirror image, Color3.new(1, 0, 0.0001), matches
// exactly at 0.99998331069946289, which is what makes it odd. Computing the
// whole thing in double instead of float was tried and changes NEITHER point,
// so it is not a precision question. Left as measured, and flagged.
int Environment::Impl::lColor3ToHSV(lua_State* state)
{
    // The channels are float32 on a client and every captured answer is a
    // float32, so the whole computation is done in float rather than double.
    // "invalid argument #1 to 'toHSV' (Color3 expected, got string)" -- measured
    // (VELOIX2). This host had no toHSV at all, so the call was a nil index and
    // said "attempt to call a nil value" instead.
    ValueBox* box = testValueBox(state, 1);
    const Color3* colour = box ? std::get_if<Color3>(&box->value) : nullptr;
    if (!colour)
        raiseEnumLookupArgError(state, lua_isnoneornil(state, 1), 1, "toHSV", "Color3");
    const float red = static_cast<float>(colour->r);
    const float green = static_cast<float>(colour->g);
    const float blue = static_cast<float>(colour->b);

    const float high = std::max({red, green, blue});
    const float low = std::min({red, green, blue});
    const float delta = high - low;

    float hue = 0.0f;
    if (delta > 0.0f)
    {
        if (high == red)
            hue = (green - blue) / delta;
        else if (high == green)
            hue = 2.0f + (blue - red) / delta;
        else
            hue = 4.0f + (red - green) / delta;
        hue /= 6.0f;
        if (hue < 0.0f)
            hue += 1.0f;
        // ...and this is the measured quirk: exact zero reports as one.
        if (hue == 0.0f)
            hue = 1.0f;
    }

    const float saturation = high > 0.0f ? delta / high : 0.0f;
    lua_pushnumber(state, hue);
    lua_pushnumber(state, saturation);
    lua_pushnumber(state, high);
    return 3;
}

int Environment::Impl::lFontFromEnum(lua_State* state)
{
    // *** Enum.Font.Unknown IS REFUSED WITH ITS OWN SENTENCE. *** Measured
    // (FONT1) -- and it is the one an anti-tamper sample compares:
    //     Enum.Font.Unknown can't be passed to Font.fromEnum
    // Anything that is not a Font item at all, including nothing, gets the
    // generic "Invalid value for enum 'Font'" instead. Two different refusals
    // for two different mistakes.
    const EnumValue* item = nullptr;
    if (ValueBox* box = testValueBox(state, 1))
        if (const EnumValue* candidate = std::get_if<EnumValue>(&box->value))
            if (candidate->enumName == "Font")
                item = candidate;
    if (!item)
        raiseBareLuaError(state, "Invalid value for enum 'Font'");
    for (const FontFamilyRow& row : kFontFamilies)
    {
        if (row.item != item->itemName)
            continue;
        Impl* owner = upvalueOwner(state);
        owner->pushRecord(state, "Font", {
            {"Family", std::string(row.family)},
            {"Weight", EnumValue{"FontWeight", std::string(row.weight),
                                 fontWeightValue(row.weight)}},
            {"Style", EnumValue{"FontStyle", std::string(row.style),
                                row.style == "Italic" ? 1 : 0}},
        });
        return 1;
    }
    // Unknown is the only Font item with no family, which is why it is absent
    // from the captured table rather than special-cased with a sentinel.
    return raiseBareLuaError(state,
        "Enum.Font." + item->itemName + " can't be passed to Font.fromEnum");
}

int Environment::Impl::lFontFromName(lua_State* state)
{
    // A bare family NAME becomes the standard asset path. Measured (FONT1):
    // Font.fromName("Arial") is rbxasset://fonts/families/Arial.json.
    const std::string name = luaL_checkstring(state, 1);
    const EnumValue weight = fontEnumArgument(state, 2, "FontWeight", "Regular", 400);
    const EnumValue style = fontEnumArgument(state, 3, "FontStyle", "Normal", 0);
    Impl* owner = upvalueOwner(state);
    owner->pushRecord(state, "Font", {
        {"Family", "rbxasset://fonts/families/" + name + ".json"},
        {"Weight", weight}, {"Style", style},
    });
    return 1;
}

int Environment::Impl::lFontFromId(lua_State* state)
{
    // An asset id becomes rbxassetid://<id> -- note the DIFFERENT scheme from
    // fromName, and no .json suffix. Measured (FONT1).
    const double id = luaL_checknumber(state, 1);
    const EnumValue weight = fontEnumArgument(state, 2, "FontWeight", "Regular", 400);
    const EnumValue style = fontEnumArgument(state, 3, "FontStyle", "Normal", 0);
    Impl* owner = upvalueOwner(state);
    owner->pushRecord(state, "Font", {
        {"Family", "rbxassetid://" + formatLuauNumber(id)},
        {"Weight", weight}, {"Style", style},
    });
    return 1;
}

int Environment::Impl::lInstanceHandleNew(lua_State* state)
{
    // *** TWO DIFFERENT VERBS. *** Measured (IHANDLE1):
    //     InstanceHandle.new()   -> InstanceHandle.new requires an Instance argument
    //     InstanceHandle.new(5)  -> InstanceHandle.new expects an Instance argument
    // "requires" for absent, "expects" for present-but-wrong. Using one sentence
    // for both would be wrong half the time, and a sample compares the text.
    if (lua_gettop(state) < 1)
        raiseBareLuaError(state, "InstanceHandle.new requires an Instance argument");
    InstanceBox* box = testBox<InstanceBox>(state, 1, kInstanceMeta);
    if (!box || !box->value)
        raiseBareLuaError(state, "InstanceHandle.new expects an Instance argument");
    // A further argument is ignored rather than refused; measured with
    // InstanceHandle.new(part, 2), which answers a handle.
    Impl* owner = upvalueOwner(state);
    pushBox<InstanceHandleBox>(state, kInstanceHandleMeta,
                               InstanceHandleBox{owner, box->value});
    return 1;
}

int Environment::Impl::lInstanceHandleGet(lua_State* state)
{
    InstanceHandleBox* box = testBox<InstanceHandleBox>(state, 1, kInstanceHandleMeta);
    if (!box)
        raiseEnumLookupArgError(state, lua_gettop(state) == 0, 1, "Get", "InstanceHandle");
    // The handle holds a shared_ptr, so this still answers after the instance is
    // destroyed -- measured: h:Get() after part:Destroy() is still the part.
    upvalueOwner(state)->pushInstance(state, box->value);
    return 1;
}

int Environment::Impl::lInstanceHandleIndex(lua_State* state)
{
    InstanceHandleBox* box = testBox<InstanceHandleBox>(state, 1, kInstanceHandleMeta);
    if (!box)
        luaL_typeerror(state, 1, "InstanceHandle");
    const std::string key = checkMemberKey(state, 2, true);
    if (key == "Get")
    {
        Impl* owner = upvalueOwner(state);
        lua_pushlightuserdata(state, owner);
        lua_pushcclosure(state, &lInstanceHandleGet, "Get", 1);
        return 1;
    }
    // Unquoted, and with no "Instance" suffix -- measured.
    return raiseLuaError(state, "%s is not a valid member of InstanceHandle", key.c_str());
}

int Environment::Impl::lInstanceHandleToString(lua_State* state)
{
    InstanceHandleBox* box = testBox<InstanceHandleBox>(state, 1, kInstanceHandleMeta);
    // A handle prints as its instance's NAME, exactly as the instance does.
    const std::string name = (box && box->value) ? box->value->name() : std::string();
    lua_pushlstring(state, name.data(), name.size());
    return 1;
}

int Environment::Impl::lInstanceHandleEqual(lua_State* state)
{
    InstanceHandleBox* left = testBox<InstanceHandleBox>(state, 1, kInstanceHandleMeta);
    InstanceHandleBox* right = testBox<InstanceHandleBox>(state, 2, kInstanceHandleMeta);
    // BY THE WRAPPED INSTANCE, not by identity: two handles built separately
    // from one part compare equal. Comparing the boxes would answer false.
    lua_pushboolean(state, left && right && left->value == right->value);
    return 1;
}

int Environment::Impl::lColor3FromHSV(lua_State* state)
{
    // A bespoke sentence, not the luaL_ wording. Measured, RBX_121.
    if (lua_gettop(state) < 3)
        raiseBareLuaError(state, "Color3.fromHSV requires three arguments");
    Impl* owner = upvalueOwner(state);
    // *** NOTHING IS WRAPPED AND NOTHING IS CLAMPED. *** This used to fmod the
    // hue into [0,1) and clamp saturation and value into [0,1], which is the
    // textbook conversion and is not what a client does. Measured 2026-08-31
    // (probes CTORSEM / RECTHSV / HSVPRED):
    //
    //     fromHSV(0.1, 3, 0.2)    ->  0.2, -0.04, -0.4     (host gave 0.2, 0.12, 0)
    //     fromHSV(1.5, 2, -1)     ->  -1, 1, 7             (host gave 0, 0, 0)
    //     fromHSV(2.5, -1, 2)     ->  2, 4, 22             (host gave 1, 1, 1)
    //     fromHSV(-0.25, 0.5, 0.5) ->  0, 0, 0             (host gave 0.375, 0.25, 0.5)
    //
    // A Color3 can hold components outside [0,1] -- Color3.new(2,-1,0.5) keeps
    // them -- so clamping here was inventing a limit the datatype does not have.
    //
    // The sector rule has TWO asymmetric edges, and both matter:
    //   * above:  the index is CLAMPED to 5, not taken modulo 6. That is why
    //             fromHSV(2.5,...) lands in sector 5 with a fraction of 10
    //             rather than wrapping back to sector 3.
    //   * below:  a NEGATIVE index matches no case at all and the result stays
    //             default-constructed BLACK -- it is not clamped to sector 0.
    //
    // Fitted to nine measured points, then CHECKED AGAINST FIVE IT WAS NOT
    // FITTED TO (probe HSVPRED); all five predicted exactly, including
    // fromHSV(3,1,1) -> 1, 0, -12.
    const double hue = luaL_checknumber(state, 1);
    const double saturation = luaL_checknumber(state, 2);
    const double value = luaL_checknumber(state, 3);
    const double scaled = hue * 6.0;
    const double floored = std::floor(scaled);
    const int sector = floored > 5.0 ? 5 : static_cast<int>(floored);
    const double fraction = scaled - static_cast<double>(sector);
    const double p = value * (1.0 - saturation);
    const double q = value * (1.0 - fraction * saturation);
    const double t = value * (1.0 - (1.0 - fraction) * saturation);
    Color3 result;   // black, and that IS the answer for a negative sector
    switch (sector)
    {
    case 0: result = {value, t, p}; break;
    case 1: result = {q, value, p}; break;
    case 2: result = {p, value, t}; break;
    case 3: result = {p, q, value}; break;
    case 4: result = {t, p, value}; break;
    case 5: result = {value, p, q}; break;
    default: break;   // sector < 0 -- no case matches, black survives
    }
    owner->pushValue(state, result);
    return 1;
}

int Environment::Impl::lUDimNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, UDim{
        asFloat32(coerceNumber(state, 1)),
        static_cast<std::int32_t>(coerceNumber(state, 2)),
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
        UDim{asFloat32(coerceNumber(state, 1)), static_cast<std::int32_t>(coerceNumber(state, 2))},
        UDim{asFloat32(coerceNumber(state, 3)), static_cast<std::int32_t>(coerceNumber(state, 4))},
    });
    return 1;
}

int Environment::Impl::lUDim2FromScale(lua_State* state)
{
    // *** A CLIENT DEFAULTS THE MISSING ARGUMENTS TO ZERO; this raised. ***
    // Color3.fromRGB() answers "0, 0, 0" and both UDim2 forms answer
    // "{0, 0}, {0, 0}". Measured, RBX_121 -- and it is the dangerous direction,
    // because a probe that only asks "did the call work" sees the opposite.
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, UDim2{{luaL_optnumber(state, 1, 0), 0}, {luaL_optnumber(state, 2, 0), 0}});
    return 1;
}

int Environment::Impl::lUDim2FromOffset(lua_State* state)
{
    // *** A CLIENT DEFAULTS THE MISSING ARGUMENTS TO ZERO; this raised. ***
    // Color3.fromRGB() answers "0, 0, 0" and both UDim2 forms answer
    // "{0, 0}, {0, 0}". Measured, RBX_121 -- and it is the dangerous direction,
    // because a probe that only asks "did the call work" sees the opposite.
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, UDim2{{0.0, static_cast<std::int32_t>(luaL_optinteger(state, 1, 0))}, {0.0, static_cast<std::int32_t>(luaL_optinteger(state, 2, 0))}});
    return 1;
}

// *** CFrame.new(pos, at), CFrame.lookAt AND CFrame.lookAlong, BIT FOR BIT. ***
// (2026-10-16, measured in Studio: CFLOOK1, CFTHRESH1, CFTHRESH2.) All three
// are computed in float32, in this order of operations -- a fit that matched
// every one of 12 captured frames to the last bit, signed zeros and the
// degenerate fallbacks included, and the two threshold sweeps after it.
//
// CFrame.new(pos, at) is G3D's CoordinateFrame::lookAt: look = (at - pos).unit
// and up = +Y; when |look . up| > .99 up is +X instead (+Y if that is parallel
// too); up is made orthogonal to look and normalised; z = -look,
// x = -(z x up).unit, y = z x x. This host used up x look, a REFLECTION
// (det -1): CFrame.new(0, (0,0,-1)) had RightVector (-1,0,0) where a client
// answers the identity.
//
// CFrame.lookAt / lookAlong are another routine: x = (look x up.unit).unit,
// y = x x look, z = -look, with no orthogonalisation (so x.y is exactly 0 for
// up = +Y, where CFrame.new leaves ~1e-10), and they fall back only when the
// cross product all but vanishes: at sin = 1e-6 a client keeps +Y, at 3e-7 it
// takes +X -- in float32 the dot product is already exactly 1 at both, so the
// test is on the cross product. A zero `up` makes NaNs rather than a fallback.
// lookAlong normalises its direction itself: lookAlong(A, B) is not
// lookAt(A, A + B) to the bit.
//
// Both rejected every Vector3 here ("Vector3 expected, got Vector3": the
// arguments are native vectors, not boxed values), and Luraph v15.1's runtime
// calls lookAt as an environment probe -- on the failure it runs its endless
// tamper loop.
namespace
{
struct LookF3
{
    float x, y, z;
};

LookF3 lookF3(const Vector3& v)
{
    return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
}

LookF3 lookSub(LookF3 a, LookF3 b)
{
    const float x = a.x - b.x;
    const float y = a.y - b.y;
    const float z = a.z - b.z;
    return {x, y, z};
}

LookF3 lookNeg(LookF3 a)
{
    return {-a.x, -a.y, -a.z};
}

LookF3 lookScale(LookF3 a, float k)
{
    const float x = a.x * k;
    const float y = a.y * k;
    const float z = a.z * k;
    return {x, y, z};
}

float lookDot(LookF3 a, LookF3 b)
{
    const float xx = a.x * b.x;
    const float yy = a.y * b.y;
    const float zz = a.z * b.z;
    const float xy = xx + yy;
    return xy + zz;
}

LookF3 lookCross(LookF3 a, LookF3 b)
{
    const float x1 = a.y * b.z, x2 = a.z * b.y;
    const float y1 = a.z * b.x, y2 = a.x * b.z;
    const float z1 = a.x * b.y, z2 = a.y * b.x;
    const float x = x1 - x2;
    const float y = y1 - y2;
    const float z = z1 - z2;
    return {x, y, z};
}

// v * (1 / sqrt(v . v)): zero gives NaNs, as a client's does
LookF3 lookUnit(LookF3 a)
{
    const float lengthSquared = lookDot(a, a);
    const float root = std::sqrt(lengthSquared);
    const float inverse = 1.0f / root;
    return lookScale(a, inverse);
}

CFrame lookFrame(const Vector3& position, LookF3 x, LookF3 y, LookF3 z)
{
    CFrame frame;
    frame.position = position;
    frame.rotation = {x.x, y.x, z.x, x.y, y.y, z.y, x.z, y.z, z.z};
    return frame;
}

// CFrame.new(position, target)
CFrame g3dLookAt(const Vector3& position, const Vector3& target)
{
    LookF3 up = lookUnit({0.0f, 1.0f, 0.0f});
    const LookF3 look = lookUnit(lookSub(lookF3(target), lookF3(position)));
    if (std::fabs(lookDot(look, up)) > 0.99f)
    {
        up = {1.0f, 0.0f, 0.0f};
        if (std::fabs(lookDot(look, up)) > 0.99f)
            up = {0.0f, 1.0f, 0.0f};
    }
    up = lookSub(up, lookScale(look, lookDot(look, up)));
    up = lookUnit(up);
    const LookF3 z = lookNeg(look);
    const LookF3 x = lookUnit(lookNeg(lookCross(z, up)));
    const LookF3 y = lookCross(z, x);
    return lookFrame(position, x, y, z);
}

// CFrame.lookAt(position, position + direction) and CFrame.lookAlong
CFrame lookAlongUnit(const Vector3& position, LookF3 look, const Vector3& upVector)
{
    // between sin 3e-7 (falls back) and 1e-6 (does not), measured
    constexpr float kParallel = 1e-13f;
    LookF3 up = lookUnit(lookF3(upVector));
    LookF3 side = lookCross(look, up);
    if (lookDot(side, side) < kParallel)
    {
        up = {1.0f, 0.0f, 0.0f};
        side = lookCross(look, up);
        if (lookDot(side, side) < kParallel)
        {
            up = {0.0f, 1.0f, 0.0f};
            side = lookCross(look, up);
        }
    }
    const LookF3 x = lookUnit(side);
    const LookF3 y = lookCross(x, look);
    return lookFrame(position, x, y, lookNeg(look));
}

// lookAt/lookAlong's arguments: two Vector3s, then an optional Vector3 up --
// absent is +Y, an explicit nil is a type error (measured)
void readLookArguments(lua_State* state, Vector3& first, Vector3& second, Vector3& up)
{
    if (!tryVector3(state, 1, first))
        raiseLuaTypeError(state, 1, "Vector3");
    if (!tryVector3(state, 2, second))
        raiseLuaTypeError(state, 2, "Vector3");
    up = Vector3{0.0, 1.0, 0.0};
    if (!lua_isnone(state, 3) && !tryVector3(state, 3, up))
        raiseLuaTypeError(state, 3, "Vector3");
}
} // namespace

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
    // A Vector3 argument arrives as the native vector type, so this cannot test
    // for a boxed value first -- doing so reported "Vector3 expected, got
    // Vector3", which is as confusing as it sounds.
    if (Vector3 positionValue; tryVector3(state, 1, positionValue))
    {
        const Vector3* position = &positionValue;
        if (count >= 2)
        {
            Vector3 targetValue;
            if (!tryVector3(state, 2, targetValue))
                return raiseLuaTypeError(state, 2, "Vector3");
            frame = g3dLookAt(*position, targetValue);
        }
        else
        {
            frame.position = *position;
        }
        owner->pushValue(state, frame);
        return 1;
    }

    // CFrame.new(x, ...) only accepts numbers here; anything else was meant
    // for the Vector3 overload, and that is the type Roblox names.
    if (!lua_isnumber(state, 1))
        return raiseLuaTypeError(state, 1, "Vector3");
    frame.position = {
        coerceNumber(state, 1),
        coerceNumber(state, 2),
        coerceNumber(state, 3),
    };
    if (count >= 12)
        for (int index = 0; index < 9; ++index)
            frame.rotation[static_cast<std::size_t>(index)] = luaL_checknumber(state, 4 + index);
    owner->pushValue(state, frame);
    return 1;
}

int Environment::Impl::lCFrameAngles(lua_State* state)
{
    requireArguments(state, 3);
    Impl* owner = upvalueOwner(state);
    owner->pushValue(state, cframeFromEuler(
        luaL_checknumber(state, 1),
        luaL_checknumber(state, 2),
        luaL_checknumber(state, 3)
    ));
    return 1;
}

// *** fromEulerAngles IS THE ODD ONE OUT AND IT IS MEASURED. *** Its four
// siblings -- Angles, fromEulerAnglesXYZ, fromEulerAnglesYXZ, fromOrientation --
// all answer "Argument 3 missing or nil". This one alone keeps the luaL wording,
// "missing argument #3 to 'fromEulerAngles' (number expected)". Same maths, same
// arity, different sentence, so it cannot share their handler. Measured, RBX_121.
int Environment::Impl::lCFrameFromEulerAngles(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const double x = luaL_checknumber(state, 1);
    const double y = luaL_checknumber(state, 2);
    const double z = luaL_checknumber(state, 3);
    // The fourth argument is the RotationOrder. It used to be IGNORED, so all
    // six orders built the XYZ frame; each order is its own product (FIT1).
    std::string order = "XYZ";
    if (ValueBox* orderBox = testBox<ValueBox>(state, 4, valueMetatableName("EnumItem")))
    {
        if (const auto* item = std::get_if<EnumValue>(&orderBox->value))
            order = item->itemName;
    }
    CFrame frame;
    frame.rotation = rotationFromEuler(order, x, y, z);
    owner->pushValue(state, frame);
    return 1;
}

int Environment::Impl::lCFrameLookAt(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    Vector3 position, target, up;
    readLookArguments(state, position, target, up);
    const LookF3 look = lookUnit(lookSub(lookF3(target), lookF3(position)));
    owner->pushValue(state, lookAlongUnit(position, look, up));
    return 1;
}

int Environment::Impl::lRectNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    // *** ONLY 0, 2 OR 4 ARGUMENTS. *** Measured 2026-08-31 (probe RECTHSV):
    //
    //     Rect.new()              0, 0, 0, 0
    //     Rect.new(1)             Invalid number of arguments: 1
    //     Rect.new(1,2)           invalid argument #1 to 'new' (Vector2 expected, got number)
    //     Rect.new(1,2,3)         Invalid number of arguments: 3
    //     Rect.new(1,2,3,4)       1, 2, 3, 4
    //     Rect.new(1,2,3,4,5)     Invalid number of arguments: 5
    //
    // Two arguments are the VECTOR overload, so two numbers is a type error and
    // not an arity one -- the existing check below already answers that. This
    // host used luaL_optnumber throughout and so accepted every count, quietly
    // filling the gaps with zeros: Rect.new(1) returned 0, 0, 1, 0.
    //
    // Note the punctuation differs from Content.fromUri's "Invalid number of
    // arguments." -- this one carries a colon and the count, and no full stop.
    const int given = lua_gettop(state);
    if (given != 0 && given != 2 && given != 4)
        return raiseBareLuaError(state,
            "Invalid number of arguments: " + std::to_string(given));
    if (ValueBox* minimumBox = testValueBox(state, 1))
    {
        ValueBox* maximumBox = requireValueBox(state, 2);
        const auto* minimum = std::get_if<Vector2>(&minimumBox->value);
        const auto* maximum = std::get_if<Vector2>(&maximumBox->value);
        if (!minimum || !maximum) return raiseLuaError(state, "Rect.new expects two Vector2 values");
        owner->pushValue(state, normaliseRect(*minimum, *maximum));
    }
    else
    {
        // *** NAME THE VECTOR OVERLOAD, NOT THE NUMERIC ONE. *** A Vector3 is a
        // native vector here rather than a ValueBox, so it misses the branch
        // above and used to fall through to luaL_optnumber, which reported
        //     invalid argument #1 to 'new' (number expected, got Vector3)
        // naming a type the caller never mentioned. A client answers
        //     invalid argument #1 to 'new' (Vector2 expected, got Vector3)
        // Measured 2026-08-30 (probe CTOR1). Only argument 1 is checked, which
        // is the case that was captured; the numeric overload is otherwise
        // untouched, and Rect.new() with no arguments still defaults to zeros.
        if (!lua_isnoneornil(state, 1) && !lua_isnumber(state, 1))
            return raiseLuaTypeError(state, 1, "Vector2");
        // TWO arguments is the VECTOR overload, so reaching here with two of
        // them means argument 1 was not a Vector2 -- a TYPE error, not an arity
        // one. Rect.new(1, 2) answers
        //     invalid argument #1 to 'new' (Vector2 expected, got number)
        // where this host used to fill the missing pair with zeros and hand
        // back 0, 0, 1, 2. Measured 2026-08-31 (probe RECTHSV).
        if (given == 2)
            return raiseLuaTypeError(state, 1, "Vector2");
        // NARROWED AT CONSTRUCTION, as a client does. Measured
        // (studio-harness/STORAGE1.txt): Rect.new(1/3,...).Min.X reads back
        // 0.3333333432674408 on a client, i.e. float32. This host kept the
        // double in the stored value and narrowed only on the property READ, so
        // the two disagreed -- tostring printed 0.333333333 where a client
        // prints 0.333333343. A sample that digests the string sees that.
        owner->pushValue(state, normaliseRect(
            Vector2{asFloat32(luaL_optnumber(state, 1, 0.0)),
                    asFloat32(luaL_optnumber(state, 2, 0.0))},
            Vector2{asFloat32(luaL_optnumber(state, 3, 0.0)),
                    asFloat32(luaL_optnumber(state, 4, 0.0))}));
    }
    return 1;
}

int Environment::Impl::lNumberRangeNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    // Strict on purpose: unlike Vector3.new, NumberRange.new() errors on Roblox.
    const double minimum = luaL_checknumber(state, 1);
    const double maximum = lua_isnoneornil(state, 2) ? minimum : luaL_checknumber(state, 2);
    // *** AN INVERTED RANGE IS REFUSED. *** NumberRange.new(5, 1) raises
    // "NumberRange: invalid range" on a client; this host built it happily and
    // handed back a range whose Min exceeded its Max. Measured 2026-08-30
    // (probe CLAMP1). Bare, like the other datatype sentences.
    if (minimum > maximum)
        return raiseBareLuaError(state, "NumberRange: invalid range");
    owner->pushValue(state, NumberRange{minimum, maximum});
    return 1;
}

// Pushes the palette entry nearest a colour. Shared so the deprecated
// BackgroundColor / BorderColor views build the SAME record as BrickColor.new.
void Environment::Impl::pushBrickColorNearest(lua_State* state, double r, double g, double b)
{
    const BrickColorEntry& entry = brickColorNearest(r, g, b);
    const Color3 colour{channelFrom255(entry.r), channelFrom255(entry.g),
                        channelFrom255(entry.b)};
    pushRecord(state, "BrickColor", {
        {"Name", std::string(entry.name)},
        {"Number", static_cast<std::int64_t>(entry.number)},
        {"Color", colour},
        {"r", colour.r}, {"g", colour.g}, {"b", colour.b},
    });
}

// BrickColor.palette / .random / and the named shorthands. `new` goes through
// the record constructor like every other datatype.
// Content: the FOUR statics a client has, and the `new` it does NOT.
//
// Measured 2026-08-30 (studio-harness DTYPE1..DTYPE3). A client's Content table
// carries exactly `none`, `fromUri`, `fromAssetId` and `fromObject` -- and no
// `new`. This host had the reverse: a generic `new` and none of the four. That
// is a tamper tell in BOTH directions at once, so the table is rebuilt rather
// than extended.
//
//   Content.none                      Content{SourceType=None}   (a VALUE, not a call)
//   Content.fromUri("rbxassetid://1")  Content{SourceType=Uri, Uri=rbxassetid://1}
//   Content.fromUri("")                *** collapses to SourceType=None ***
//   Content.fromUri(123)               accepted; Uri is the string "123"
//   Content.fromAssetId(123)           Uri = "rbxassetid://123"
//   Content.fromAssetId("12")          accepted -- a numeric STRING coerces
//   Content.fromAssetId(-5)            "rbxassetid://-5"; negatives are not refused
//
// Error wording is not uniform, and each form below is measured rather than
// chosen: the arity failures are BARE sentences, while a bad argument TYPE
// keeps the positioned luaL wording.
//
//   fromUri() / fromUri(a,b) / fromAssetId()   "Invalid number of arguments."
//   fromAssetId("abc")   invalid argument #1 to 'fromAssetId' (number expected, got string)
//   fromObject(nil)      "Expected Object, got nil."
//   fromObject(part)     invalid argument #1 to 'fromObject' (Object expected, got Instance)
//
// The three members are SourceType, Uri and Object. All three are readable on
// every Content; Uri and Object simply hold nil when they do not apply, which
// is NOT the same as being absent -- an absent member raises, and reading
// `Content.none.Uri` does not.
int Environment::Impl::lContentStatic(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const std::string which = lua_tostring(state, lua_upvalueindex(2));
    ActiveStateScope scope(owner, state);
    const int count = lua_gettop(state);

    const auto pushContent = [&](bool uriSource, std::string uri) {
        owner->pushRecord(state, "Content", {
            {"SourceType", EnumValue{"ContentSourceType",
                                     uriSource ? "Uri" : "None",
                                     uriSource ? 1 : 0}},
            {"Uri", uriSource ? Value{std::move(uri)} : Value{std::monostate{}}},
            // Object is always nil offline: fromObject is the only route to a
            // non-nil one and this host has no class a client would accept.
            {"Object", Value{std::monostate{}}},
        });
    };

    if (which == "fromUri")
    {
        if (count != 1)
            raiseBareLuaError(state, "Invalid number of arguments.");
        // A number is accepted and rendered as a string; only nil and the other
        // non-stringables are refused, which luaL_checklstring already does.
        std::size_t length = 0;
        const char* text = luaL_checklstring(state, 1, &length);
        std::string uri(text, length);
        // An EMPTY uri is not an empty Uri source -- a client answers None.
        // The test is taken into a named value FIRST: passing `!uri.empty()`
        // and `std::move(uri)` as sibling arguments leaves their evaluation
        // order unspecified, and the move can empty the string before the test
        // reads it -- which made every fromUri answer None.
        const bool hasUri = !uri.empty();
        pushContent(hasUri, std::move(uri));
        return 1;
    }

    if (which == "fromAssetId")
    {
        if (count != 1)
            raiseBareLuaError(state, "Invalid number of arguments.");
        // luaL_checknumber gives exactly the measured sentence for a
        // non-numeric string, and coerces a numeric one, which is what a client
        // does. The id is rendered as an integer: every measured value came
        // back without a decimal point. A fractional id is unmeasured.
        const double id = luaL_checknumber(state, 1);
        pushContent(true, "rbxassetid://" + std::to_string(static_cast<std::int64_t>(id)));
        return 1;
    }

    if (which == "fromObject")
    {
        // Offline there is no object a client would accept -- fromObject takes
        // an EditableImage or EditableMesh, and a Part is refused on a real
        // client too. Both refusals are reproduced rather than collapsed into
        // one, because they are different sentences.
        if (count < 1 || lua_isnil(state, 1))
            raiseBareLuaError(state, "Expected Object, got nil.");
        const char* given = lua_isuserdata(state, 1) ? "Instance" : luaL_typename(state, 1);
        luaL_error(state, "invalid argument #1 to 'fromObject' (Object expected, got %s)",
                   given);
        return 0; // unreachable
    }

    // Unreachable: only the three names above are registered.
    return raiseLuaError(state, "unknown Content constructor '%s'", which.c_str());
}

// SecurityCapabilities.fromCurrent(): the capability set of the calling
// context. Measured at real LocalScript security level and at plugin level on
// the same client -- BOTH returned the identical 592-byte, 42-name string, so
// this is not a privileged answer being handed to an unprivileged caller.
//
// The set is reproduced verbatim rather than derived. Deriving it would mean
// deciding which capabilities an offline host "has", which is a policy this
// host has no standing to invent -- and a sandboxed script claiming a set no
// client ever prints is exactly the kind of tell the rest of this file exists
// to avoid.
int Environment::Impl::lSecurityCapabilitiesFromCurrent(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    ActiveStateScope scope(owner, state);
    std::vector<Value> capabilities;
    capabilities.reserve(kSecurityCapabilityOrder.size());
    for (const std::string_view name : kSecurityCapabilityOrder)
        capabilities.emplace_back(std::string(name));
    owner->pushRecord(state, "SecurityCapabilities", {}, std::move(capabilities));
    return 1;
}

int Environment::Impl::lBrickColorNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const std::string which = lua_tostring(state, lua_upvalueindex(2));
    ActiveStateScope scope(owner, state);

    const BrickColorEntry* entry = nullptr;
    if (which == "palette")
    {
        requireArguments(state, 1);
        // Roblox indexes the palette from 0, and names the offending index in
        // the message -- without a position prefix, which a sample relies on by
        // comparing the string it catches verbatim.
        // The palette runs 0..127 on a client, which is the domain that decides
        // whether this raises -- not how many entries are known here. An index
        // inside it that the table does not reach yet answers the same default
        // an unrecognised colour does.
        const lua_Integer index = luaL_checkinteger(state, 1);
        if (index < 0 || static_cast<std::size_t>(index) >= kBrickColors.size())
            return raiseBareLuaError(state,
                "palette index out of bounds (" + std::to_string(index) + ")");
        entry = &kBrickColors[static_cast<std::size_t>(index)];
    }
    else if (which == "random")
    {
        entry = &kBrickColors[static_cast<std::size_t>(
            std::chrono::steady_clock::now().time_since_epoch().count()) % kBrickColors.size()];
    }
    else
    {
        static const std::unordered_map<std::string, const char*> shorthand = {
            {"Red", "Bright red"},      {"Green", "Dark green"},
            {"Blue", "Bright blue"},    {"Yellow", "Bright yellow"},
            {"White", "White"},         {"Black", "Black"},
            {"Gray", "Medium stone grey"}, {"DarkGray", "Dark stone grey"},
        };
        const auto found = shorthand.find(which);
        entry = &brickColorByName(found != shorthand.end() ? found->second : "Medium stone grey");
    }

    const Color3 colour{channelFrom255(entry->r), channelFrom255(entry->g), channelFrom255(entry->b)};
    owner->pushRecord(state, "BrickColor", {
        {"Name", std::string(entry->name)},
        {"Number", static_cast<std::int64_t>(entry->number)},
        {"Color", colour},
        {"r", colour.r}, {"g", colour.g}, {"b", colour.b},
    });
    return 1;
}

// Random is a stateful datatype, so it gets a box of its own rather than the
// variant Value used by the immutable types. Sequences are deterministic per
// seed but are not Roblox's exact stream, which is unspecified.
int Environment::Impl::lRandomIndex(lua_State* state)
{
    RandomBox* box = testBox<RandomBox>(state, 1, kRandomMeta);
    if (!box)
        return 0;
    const std::string keyStorage = checkMemberKey(state, 2, true);
    const char* key = keyStorage.c_str();
    static const struct { const char* name; lua_CFunction fn; } methods[] = {
        {"NextInteger", &lRandomNextInteger},
        {"NextNumber", &lRandomNextNumber},
        {"NextUnitVector", &lRandomNextUnitVector},
        {"Clone", &lRandomClone},
        {"Shuffle", &lRandomShuffle},
    };
    for (const auto& entry : methods)
    {
        if (std::strcmp(key, entry.name) == 0)
        {
            upvalueOwner(state);
            lua_pushlightuserdata(state, box->owner);
            lua_pushcclosure(state, entry.fn, entry.name, 1);
            return 1;
        }
    }
    return raiseLuaError(state, "%s is not a valid member of Random", key);
}

int Environment::Impl::lRandomToString(lua_State* state)
{
    lua_pushliteral(state, "Random");
    return 1;
}

// Vector3.FromNormalId / Vector3.FromAxis: the unit vector for an
// Enum.NormalId face or an Enum.Axis.
// Secret: an opaque credential handle. The point of the type is that the value
// never surfaces -- tostring and concatenation report the placeholder Roblox
// uses, and only AddPrefix/AddSuffix build on it.
int Environment::Impl::lSecretIndex(lua_State* state)
{
    SecretBox* box = testBox<SecretBox>(state, 1, kSecretMeta);
    if (!box)
        return 0;
    const std::string keyStorage = checkMemberKey(state, 2, true);
    const char* key = keyStorage.c_str();
    if (std::strcmp(key, "AddPrefix") == 0 || std::strcmp(key, "AddSuffix") == 0)
    {
        lua_pushlightuserdata(state, box->owner);
        lua_pushvalue(state, 2);
        // A literal: lua_pushcclosure keeps the name's pointer, and `key` is
        // this call's own string -- the name dangled once it returned (read
        // back by debug.info(f, "n") and by every debugger stop's frame list).
        lua_pushcclosure(state, &lSecretAffix, std::strcmp(key, "AddPrefix") == 0 ? "AddPrefix" : "AddSuffix", 2);
        return 1;
    }
    return raiseLuaError(state, "%s is not a valid member of Secret", key);
}

int Environment::Impl::lSecretToString(lua_State* state)
{
    // Never the contents.
    lua_pushliteral(state, "Secret(<hidden>)");
    return 1;
}

int Environment::Impl::lSecretAffix(lua_State* state)
{
    SecretBox* box = testBox<SecretBox>(state, 1, kSecretMeta);
    if (!box)
        return raiseBareLuaError(state, "Expected ':' not '.' calling member function on Secret");
    const char* which = lua_tostring(state, lua_upvalueindex(2));
    std::size_t length = 0;
    const char* text = luaL_checklstring(state, 2, &length);
    SecretBox next = *box;
    if (which && std::strcmp(which, "AddPrefix") == 0)
        next.prefix.insert(0, text, length);
    else
        next.suffix.append(text, length);
    pushBox<SecretBox>(state, kSecretMeta, std::move(next));
    return 1;
}


int Environment::Impl::lCFrameFromAxisAngle(lua_State* state)
{
    requireArguments(state, 2);
    Impl* owner = upvalueOwner(state);
    const Vector3 axis = checkVector3(state, 1);
    CFrame result;
    result.rotation = rotationFromAxisAngle(axis, luaL_checknumber(state, 2));
    owner->pushValue(state, result);
    return 1;
}

int Environment::Impl::lCFrameFromMatrix(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const auto readVector = [&](int index) -> Vector3 {
        // Native or boxed: a Vector3 is the native vector type now.
        return checkVector3(state, index);
    };
    const Vector3 position = readVector(1);
    const Vector3 x = readVector(2);
    const Vector3 y = readVector(3);
    Vector3 z{x.y * y.z - x.z * y.y, x.z * y.x - x.x * y.z, x.x * y.y - x.y * y.x};
    if (!lua_isnoneornil(state, 4))
        z = readVector(4);
    CFrame result;
    result.position = position;
    result.rotation = std::array<double, 9>{x.x, y.x, z.x, x.y, y.y, z.y, x.z, y.z, z.z};
    owner->pushValue(state, result);
    return 1;
}

int Environment::Impl::lCFrameFromRotationBetweenVectors(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const auto readVector = [&](int index) -> Vector3 {
        // Native or boxed: a Vector3 is the native vector type now.
        return checkVector3(state, index);
    };
    const Vector3 from = readVector(1);
    const Vector3 to = readVector(2);
    // A quaternion construction, not an axis-angle one: (1,0,0)->(0,1,0) is
    // (-1.19e-07, -1.0000001, ...) on a client, which no axis-angle form gives.
    // A zero vector answers NaN throughout, as a client does. See
    // rbxf::fromRotationBetween for what is and is not fitted.
    CFrame result;
    result.rotation = rbxf::store(rbxf::fromRotationBetween(rbxf::load(from), rbxf::load(to)));
    owner->pushValue(state, result);
    return 1;
}

int Environment::Impl::lCFrameLookAlong(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    Vector3 position, direction, up;
    readLookArguments(state, position, direction, up);
    owner->pushValue(state, lookAlongUnit(position, lookUnit(lookF3(direction)), up));
    return 1;
}

int Environment::Impl::lCFrameFromEulerAnglesYXZ(lua_State* state)
{
    requireArguments(state, 3);
    Impl* owner = upvalueOwner(state);
    const double rx = luaL_checknumber(state, 1);
    const double ry = luaL_checknumber(state, 2);
    const double rz = luaL_checknumber(state, 3);
    // Ry * Rx * Rz in float32 (fromOrientation is this too). Built from three
    // double axis-angle matrices it was one ULP out in most components -- and a
    // Luraph v15.1 build packs these components into its key. 13/13, FIT1.
    CFrame result;
    result.rotation = rotationFromEuler("YXZ", rx, ry, rz);
    owner->pushValue(state, result);
    return 1;
}

int Environment::Impl::lVector3FromNormalId(lua_State* state)
{
    requireArguments(state, 1);
    Impl* owner = upvalueOwner(state);
    std::string name;
    if (ValueBox* box = testBox<ValueBox>(state, 1, valueMetatableName("EnumItem")))
    {
        if (const auto* item = std::get_if<EnumValue>(&box->value))
            name = item->itemName;
    }
    else if (lua_isstring(state, 1))
    {
        name = lua_tostring(state, 1);
    }
    else if (lua_isnumber(state, 1))
    {
        static const char* order[] = {"Right", "Top", "Back", "Left", "Bottom", "Front"};
        const int index = static_cast<int>(lua_tointeger(state, 1));
        if (index >= 0 && index < 6)
            name = order[index];
    }

    if (name == "Right")  { owner->pushValue(state, Vector3{1.0, 0.0, 0.0});  return 1; }
    if (name == "Left")   { owner->pushValue(state, Vector3{-1.0, 0.0, 0.0}); return 1; }
    if (name == "Top")    { owner->pushValue(state, Vector3{0.0, 1.0, 0.0});  return 1; }
    if (name == "Bottom") { owner->pushValue(state, Vector3{0.0, -1.0, 0.0}); return 1; }
    if (name == "Back")   { owner->pushValue(state, Vector3{0.0, 0.0, 1.0});  return 1; }
    if (name == "Front")  { owner->pushValue(state, Vector3{0.0, 0.0, -1.0}); return 1; }
    return raiseLuaTypeError(state, 1, "Enum.NormalId");
}

// Component-wise max/min over every argument, which is what Roblox's
// Vector2.max/min and Vector3.max/min do. At least one vector is required.
namespace {
Vector2 checkVector2(lua_State* state, int index);
Vector3 checkVector3(lua_State* state, int index);
} // namespace

// Members of a native Vector3. The VM answers X/Y/Z before reaching here, so
// this covers the computed properties and the methods, which are handed back as
// closures that read their receiver with checkVector3.
namespace {
// A Vector3 argument to a Vector3 method. Roblox reports these without the
// "to '<function>'" clause, which is what raiseArgumentError produces.
Vector3 checkVectorArg(lua_State* state, int index)
{
    Vector3 result;
    if (!tryVector3(state, index, result))
        raiseArgumentError(state, index, "Vector3");
    return result;
}
} // namespace

int Environment::Impl::lVectorIndex(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const Vector3 self = checkVector3(state, 1);
    const std::string keyStorage = checkMemberKey(state, 2, false);
    const char* key = keyStorage.c_str();
    const std::string name = key ? key : "";

    // *** THE COMPONENTS. *** The note beside this metatable said "X/Y/Z are
    // answered by the VM itself" -- they are not, once an __index is installed:
    // it takes the lookup and this handler raised "X is not a valid member of
    // Vector3" for the one member every Vector3 certainly has. Only vectors
    // from the `vector` library reach here (Vector3.new builds a boxed record
    // on another path), so `vector.create(1,2,3).X` raised while
    // `Vector3.new(1,2,3).X` answered 1, for two values that compare EQUAL and
    // both report typeof "Vector3". Measured 2026-09-03 (probe VECLIB1): a
    // client answers 1/2/3 for both spellings. A corpus sample died here.
    if (name == "X" || name == "x") { lua_pushnumber(state, self.x); return 1; }
    if (name == "Y" || name == "y") { lua_pushnumber(state, self.y); return 1; }
    if (name == "Z" || name == "z") { lua_pushnumber(state, self.z); return 1; }

    if (name == "Magnitude")
    {
        // Float32, to agree with vector.magnitude on the SAME vector. Before
        // this the property answered a double and the native library a float,
        // so one query on one object gave two answers -- 1.7320508075688772
        // against 1.7320507764816284. Roblox's Vector3 IS the native Luau
        // vector, so the float32 answer is the one that can be right.
        lua_pushnumber(state, magnitudeFloat32(self.x, self.y, self.z));
        return 1;
    }
    if (name == "Unit")
    {
        // Same float32 normalize the boxed property uses, which is what makes
        // this agree with vector.normalize on the SAME vector -- a client has
        // all three identical (VECUNIT1). The zero vector still answers
        // -nan(ind), because unitFloat32 divides rather than guarding.
        owner->pushValue(state, unitFloat32(self));
        return 1;
    }

    static const std::unordered_set<std::string> methods = {
        "Dot", "Cross", "Lerp", "Abs", "Ceil", "Floor", "Sign", "FuzzyEq", "Angle",
        "Max", "Min"};
    if (methods.count(name) != 0)
    {
        lua_pushlightuserdata(state, owner);
        lua_pushlstring(state, name.data(), name.size());
        lua_pushcclosure(state, &lVectorMethod, owner->internName(name), 2);
        return 1;
    }
    return raiseLuaError(state, "%s is not a valid member of Vector3", name.c_str());
}

int Environment::Impl::lVectorNewIndex(lua_State* state)
{
    // Vector3 is in the BARE family, which refuses a number key outright.
    const std::string keyStorage = checkMemberKey(state, 2, false);
    return raiseLuaError(state, "%s cannot be assigned to", keyStorage.c_str());
}

int Environment::Impl::lVectorMethod(lua_State* state)
{
    Impl* owner = upvalueOwner(state, 1);
    if (!owner)
        return raiseLuaError(state, "Roblox environment is unavailable");
    const char* nameText = lua_tostring(state, lua_upvalueindex(2));
    const std::string name = nameText ? nameText : "";
    const Vector3 self = checkVector3(state, 1);

    if (name == "Dot")
    {
        const Vector3 other = checkVectorArg(state, 2);
        // Float32 AT EVERY STEP, summed left to right. Summing in double and
        // narrowing once is one ULP out on some pairs (0.90578764677 against a
        // client's 0.90578770637); 17/17 this way (FIT1).
        lua_pushnumber(state, rbxf::dot(rbxf::load(self), rbxf::load(other)));
        return 1;
    }
    if (name == "Cross")
    {
        const Vector3 o = checkVectorArg(state, 2);
        // FLOAT32 AT EVERY STEP, each product rounded before the subtraction.
        // Computing in double and keeping the residual is visible: for (1,2,3)
        // against (0.1,0.2,0.3) this host answered (1.49e-08, -7.45e-09, 0) where
        // a client answers exactly (0, 0, 0). The reason is that 2*f32(0.3) and
        // 3*f32(0.2) round to the SAME float32, so the subtraction is exactly zero
        // in float32 and one f32 ULP apart in double. Measured, RBX_59.
        //
        // This is not an Angle problem -- everything downstream of Cross inherits
        // it, and Angle was only where it happened to be captured.
        owner->pushValue(state, Vector3{
            asFloat32(asFloat32(self.y * o.z) - asFloat32(self.z * o.y)),
            asFloat32(asFloat32(self.z * o.x) - asFloat32(self.x * o.z)),
            asFloat32(asFloat32(self.x * o.y) - asFloat32(self.y * o.x))});
        return 1;
    }
    if (name == "Lerp")
    {
        const Vector3 goal = checkVectorArg(state, 2);
        const double alpha = luaL_checknumber(state, 3);
        owner->pushValue(state, Vector3{lerpFloat32(self.x, goal.x, alpha),
                                        lerpFloat32(self.y, goal.y, alpha),
                                        lerpFloat32(self.z, goal.z, alpha)});
        return 1;
    }
    if (name == "Abs")
    {
        owner->pushValue(state, Vector3{std::fabs(self.x), std::fabs(self.y), std::fabs(self.z)});
        return 1;
    }
    if (name == "Ceil")
    {
        owner->pushValue(state, Vector3{std::ceil(self.x), std::ceil(self.y), std::ceil(self.z)});
        return 1;
    }
    if (name == "Floor")
    {
        owner->pushValue(state, Vector3{std::floor(self.x), std::floor(self.y), std::floor(self.z)});
        return 1;
    }
    if (name == "Sign")
    {
        const auto sign = [](double v) { return v > 0.0 ? 1.0 : (v < 0.0 ? -1.0 : 0.0); };
        owner->pushValue(state, Vector3{sign(self.x), sign(self.y), sign(self.z)});
        return 1;
    }
    if (name == "FuzzyEq")
    {
        const Vector3 other = checkVectorArg(state, 2);
        // Per component: equal, or within eps * (1 + |self|) -- RELATIVE, not
        // the absolute eps this compared against (1200/1200, FIT2). Absent, the
        // tolerance is 1e-5; an explicit nil is ZERO, not the default (only
        // exact equality passes); and unlike Vector2 and CFrame there is no
        // range check -- 2 and -1 are accepted (FIT2, FIT3).
        float epsilon = 1e-5f;
        if (lua_gettop(state) >= 3)
            epsilon = lua_isnil(state, 3) ? 0.0f : static_cast<float>(luaL_checknumber(state, 3));
        const rbxf::V3 a = rbxf::load(self);
        const rbxf::V3 b = rbxf::load(other);
        lua_pushboolean(state, rbxf::fuzzy(a.x, b.x, epsilon) && rbxf::fuzzy(a.y, b.y, epsilon)
                                   && rbxf::fuzzy(a.z, b.z, epsilon));
        return 1;
    }
    if (name == "Angle")
    {
        const Vector3 o = checkVectorArg(state, 2);
        // atan2 OF THE FLOAT32 CROSS AGAINST THE FLOAT32 DOT.
        //
        // *** IDENTIFIED BY MEASUREMENT, on inputs chosen to discriminate. ***
        //
        // The four originally captured rows -- near-parallel, exactly proportional,
        // self, perpendicular -- do NOT distinguish this form from acos of a cosine
        // divided by a single sqrt(l2a * l2b); both reproduce all four, and both
        // were shipped at different points while that was believed to settle it.
        //
        // The two disagree on 28% of random vector pairs, by up to 109,744 ULP --
        // about 1% relative, not a last-bit question. Ten such pairs were captured
        // and this form matches 14 of 14 rows where the cosine form matches 4, and
        // those 4 are exactly the controls where the two agree by construction.
        //
        // Cheapest regression case: (-2, -2, -0.25) against (1, 1, 0.1) answers
        // 3.1240265369415283; the cosine form gives 3.1240313053131104.
        // Measured, RBX_59, RBX_62, RBX_111 and RBX_112.
        //
        // Two more measured details (FIT1, FIT3, 2026-10-16):
        //  - A ZERO CROSS PRODUCT ANSWERS 0 OR THE DOUBLE pi. Antiparallel pairs
        //    give 3.141592653589793 -- math.pi, not float32 pi -- so a client
        //    special-cases them; atan2f would give 3.1415927410125732.
        //  - The optional AXIS signs the result: negative when cross . axis < 0.
        //    It was ignored, so the "signed" form answered unsigned.
        const rbxf::V3 a = rbxf::load(self);
        const rbxf::V3 b = rbxf::load(o);
        const rbxf::V3 cross = rbxf::cross(a, b);
        const float dot = rbxf::dot(a, b);
        const float sine = std::sqrt(rbxf::dot(cross, cross));
        double angle = 0.0;
        if (sine == 0.0f)
            angle = dot < 0.0f ? 3.14159265358979323846 : 0.0;
        else
            angle = ::atan2f(sine, dot);
        if (!lua_isnoneornil(state, 3))
        {
            const rbxf::V3 axis = rbxf::load(checkVectorArg(state, 3));
            if (rbxf::dot(cross, axis) < 0.0f)
                angle = -angle;
        }
        lua_pushnumber(state, angle);
        return 1;
    }
    if (name == "Max" || name == "Min")
    {
        Vector3 result = self;
        for (int index = 2; index <= lua_gettop(state); ++index)
        {
            const Vector3 other = checkVectorArg(state, index);
            if (name == "Max")
            {
                result.x = std::max(result.x, other.x);
                result.y = std::max(result.y, other.y);
                result.z = std::max(result.z, other.z);
            }
            else
            {
                result.x = std::min(result.x, other.x);
                result.y = std::min(result.y, other.y);
                result.z = std::min(result.z, other.z);
            }
        }
        owner->pushValue(state, result);
        return 1;
    }
    return raiseLuaError(state, "Vector3 does not support method %s", name.c_str());
}

int Environment::Impl::lVector2Max(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    Vector2 result = checkVector2(state, 1);
    for (int index = 2; index <= lua_gettop(state); ++index)
    {
        const Vector2 other = checkVector2(state, index);
        result.x = std::max(result.x, other.x);
        result.y = std::max(result.y, other.y);
    }
    owner->pushValue(state, result);
    return 1;
}

int Environment::Impl::lVector2Min(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    Vector2 result = checkVector2(state, 1);
    for (int index = 2; index <= lua_gettop(state); ++index)
    {
        const Vector2 other = checkVector2(state, index);
        result.x = std::min(result.x, other.x);
        result.y = std::min(result.y, other.y);
    }
    owner->pushValue(state, result);
    return 1;
}

int Environment::Impl::lVector3Max(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    Vector3 result = checkVector3(state, 1);
    for (int index = 2; index <= lua_gettop(state); ++index)
    {
        const Vector3 other = checkVector3(state, index);
        result.x = std::max(result.x, other.x);
        result.y = std::max(result.y, other.y);
        result.z = std::max(result.z, other.z);
    }
    owner->pushValue(state, result);
    return 1;
}

int Environment::Impl::lVector3Min(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    Vector3 result = checkVector3(state, 1);
    for (int index = 2; index <= lua_gettop(state); ++index)
    {
        const Vector3 other = checkVector3(state, index);
        result.x = std::min(result.x, other.x);
        result.y = std::min(result.y, other.y);
        result.z = std::min(result.z, other.z);
    }
    owner->pushValue(state, result);
    return 1;
}

int Environment::Impl::lVector3FromAxis(lua_State* state)
{
    requireArguments(state, 1);
    Impl* owner = upvalueOwner(state);
    std::string name;
    if (ValueBox* box = testBox<ValueBox>(state, 1, valueMetatableName("EnumItem")))
    {
        if (const auto* item = std::get_if<EnumValue>(&box->value))
            name = item->itemName;
    }
    else if (lua_isstring(state, 1))
    {
        name = lua_tostring(state, 1);
    }
    else if (lua_isnumber(state, 1))
    {
        static const char* order[] = {"X", "Y", "Z"};
        const int index = static_cast<int>(lua_tointeger(state, 1));
        if (index >= 0 && index < 3)
            name = order[index];
    }

    if (name == "X") { owner->pushValue(state, Vector3{1.0, 0.0, 0.0}); return 1; }
    if (name == "Y") { owner->pushValue(state, Vector3{0.0, 1.0, 0.0}); return 1; }
    if (name == "Z") { owner->pushValue(state, Vector3{0.0, 0.0, 1.0}); return 1; }
    return raiseLuaTypeError(state, 1, "Enum.Axis");
}

int Environment::Impl::lRandomNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    // Roblox seeds from an unspecified source when no seed is given.
    std::uint64_t seed = 0;
    if (lua_isnoneornil(state, 1))
        seed = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
    else
        seed = static_cast<std::uint64_t>(static_cast<std::int64_t>(luaL_checknumber(state, 1)));
    RandomBox* box = pushBox<RandomBox>(state, kRandomMeta, RandomBox{owner, Pcg32{}});
    box->engine.seed(seed);
    return 1;
}

int Environment::Impl::lRandomNextInteger(lua_State* state)
{
    RandomBox* box = testBox<RandomBox>(state, 1, kRandomMeta);
    if (!box)
        // *** MEASURED: a Random method called without its self raises the
        // ORDINARY missing-argument message, not the "Expected ':' not '.'" one.
        // Entirely different sentences, and these four were the odd ones out --
        // Connect, Disconnect, FromName and FromValue all take this path and
        // match a client exactly. The sample fingerprints all four by calling
        // them bare inside xpcall and packing the message, so the text is a key
        // input. Measured, RBX_120: 57 of 61 functions matched and these were
        // the whole difference.
        raiseEnumLookupArgError(state, lua_gettop(state) == 0, 1, "NextInteger", "Random");
    // Bare wording, no "to 'NextInteger'" -- see checkIntegerArgumentBare.
    const lua_Integer low = checkIntegerArgumentBare(state, 2);
    const lua_Integer high = checkIntegerArgumentBare(state, 3);
    // MEASURED, on ONE point: Random.new(1):NextInteger(10, 1) answers 10 on a
    // client -- the low bound -- rather than raising. Raising here inverted a
    // pcall around it. Fitted on that single measurement: a second inverted
    // range would confirm that the answer is always the low bound and not, say,
    // a clamp of some draw.
    if (low > high)
    {
        lua_pushinteger(state, low);
        return 1;
    }
    // Guard the one span the scaling trick cannot express: span + 1 wraps to 0.
    if (static_cast<std::uint32_t>(high) - static_cast<std::uint32_t>(low) == 0xFFFFFFFFu)
        return raiseLuaError(state, "invalid range");
    lua_pushinteger(state, static_cast<lua_Integer>(box->engine.nextInteger(low, high)));
    return 1;
}

int Environment::Impl::lRandomNextNumber(lua_State* state)
{
    RandomBox* box = testBox<RandomBox>(state, 1, kRandomMeta);
    if (!box)
        // *** MEASURED: a Random method called without its self raises the
        // ORDINARY missing-argument message, not the "Expected ':' not '.'" one.
        // Entirely different sentences, and these four were the odd ones out --
        // Connect, Disconnect, FromName and FromValue all take this path and
        // match a client exactly. The sample fingerprints all four by calling
        // them bare inside xpcall and packing the message, so the text is a key
        // input. Measured, RBX_120: 57 of 61 functions matched and these were
        // the whole difference.
        raiseEnumLookupArgError(state, lua_gettop(state) == 0, 1, "NextNumber", "Random");
    // *** IT TAKES 0 OR 2 ARGUMENTS, AND SAYS SO ITSELF. *** Measured
    // 2026-08-30 (probe VELOIX2) against a real client:
    //
    //     Random.new():NextNumber(1)
    //     -> Random:NextNumber requires 0 or 2 arguments
    //
    // This host reached luaL_checknumber on argument 3 as soon as argument 2
    // was present and answered "missing argument #3 to 'NextNumber' (number
    // expected)" -- Luau's wording, naming an argument the caller never wrote,
    // where a client names the method and states the rule. A sample compares
    // this text verbatim.
    // *** ONLY *ONE* ARGUMENT IS REFUSED -- THREE IS FINE. *** The message says
    // "requires 0 or 2 arguments", and I first read that as refusing 3 as well.
    // It does not: measured 2026-08-30 (probe APIGAP1), NextNumber(1, 2, 3)
    // ANSWERS, with the same value as NextNumber(1, 2) -- the extra argument is
    // ignored. The sentence describes the two useful shapes, not a whitelist,
    // and refusing 3 would have been a divergence invented out of its wording.
    const int given = lua_gettop(state) - 1;
    if (given == 1)
        return raiseBareLuaError(state, "Random:NextNumber requires 0 or 2 arguments");
    double low = 0.0;
    double high = 1.0;
    if (given >= 2)
    {
        low = checkNumberArgumentBare(state, 2);
        high = checkNumberArgumentBare(state, 3);
    }
    // Reversed bounds are legal: Roblox returns a value in the same span
    // rather than erroring, so this interpolates instead of building a
    // distribution over an inverted range.
    lua_pushnumber(state, low + (high - low) * box->engine.nextDouble());
    return 1;
}

int Environment::Impl::lRandomNextUnitVector(lua_State* state)
{
    RandomBox* box = testBox<RandomBox>(state, 1, kRandomMeta);
    if (!box)
        // *** MEASURED: a Random method called without its self raises the
        // ORDINARY missing-argument message, not the "Expected ':' not '.'" one.
        // Entirely different sentences, and these four were the odd ones out --
        // Connect, Disconnect, FromName and FromValue all take this path and
        // match a client exactly. The sample fingerprints all four by calling
        // them bare inside xpcall and packing the message, so the text is a key
        // input. Measured, RBX_120: 57 of 61 functions matched and these were
        // the whole difference.
        raiseEnumLookupArgError(state, lua_gettop(state) == 0, 1, "NextUnitVector", "Random");
    // ONE DRAW PAIR, AND A POLAR CONSTRUCTION -- not Marsaglia rejection.
    //
    // This used rejection sampling with two nextDouble() calls per attempt, so it
    // consumed at least two draw pairs and sometimes more. A client consumes
    // EXACTLY ONE, which is observable without seeing inside it: after
    // NextUnitVector a client's next NextNumber is the SECOND value of the stream
    // and this host's was the THIRD. Any script that draws after a unit vector was
    // therefore reading a different stream position from that point on -- which is
    // worse than the vector itself being wrong.
    //
    // The construction, reconstructed from six seeds and checked against a second
    // consecutive vector on each:
    //
    //   u1     = the ordinary NextNumber value of that one draw pair
    //   z      = f32(2 * f32(u1) - 1)      <- u1 NARROWED BEFORE the arithmetic
    //   turns  = low / 2^32                <- the LOW word of the same pair
    //   r      = sqrt(1 - z^2), and (x, y) = r * (cos, sin) of 2*pi*turns
    //
    // The azimuth reusing the low word is what lets one pair carry both angles.
    // Narrowing u1 before the multiply rather than after matters: f32(2*u1 - 1) is
    // right on four of the six seeds and wrong on two, which is exactly what a
    // single-seed check would have missed.
    //
    // Four of the six reproduce bit-for-bit and the other two land within about
    // three ULP, which is a cos/sin library difference rather than a structural
    // one. Measured, RBX_53 and RBX_111.
    const std::uint32_t low = box->engine.next();
    const std::uint32_t high = box->engine.next();
    const double u1 = std::ldexp(
        static_cast<double>(low | (static_cast<std::uint64_t>(high) << 32)), -64);
    const double z = asFloat32(2.0 * asFloat32(u1) - 1.0);
    const double radius = asFloat32(std::sqrt(asFloat32(1.0 - asFloat32(z * z))));
    const double turns = static_cast<double>(low) / 4294967296.0;
    // THE ANGLE IS FLOAT32 THROUGHOUT, 2*pi NARROWED BEFORE the multiply.
    // f32(2*pi*turns), with the product taken in double, is right on four of the
    // six seeds and wrong on two; narrowing both factors first is right on all
    // six. The two it got wrong are the ones where the angle lands near a zero of
    // cosine, where a tiny angle error is amplified into the seventh digit of x.
    const double twoPi = asFloat32(2.0 * 3.14159265358979323846);
    const double angle = asFloat32(twoPi * asFloat32(turns));
    Impl* owner = box->owner ? static_cast<Impl*>(box->owner) : upvalueOwner(state);
    owner->pushValue(state, Vector3{asFloat32(radius * asFloat32(std::cos(angle))),
                                    asFloat32(radius * asFloat32(std::sin(angle))),
                                    z});
    return 1;
}

int Environment::Impl::lRandomClone(lua_State* state)
{
    RandomBox* box = testBox<RandomBox>(state, 1, kRandomMeta);
    if (!box)
        // The fifth Random method with the wrong sentence -- same defect and same
        // fix as the other four. Measured, RBX_121.
        raiseEnumLookupArgError(state, lua_gettop(state) == 0, 1, "Clone", "Random");
    pushBox<RandomBox>(state, kRandomMeta, RandomBox{box->owner, box->engine});
    return 1;
}

int Environment::Impl::lRandomShuffle(lua_State* state)
{
    RandomBox* box = testBox<RandomBox>(state, 1, kRandomMeta);
    if (!box)
        // *** MEASURED: a Random method called without its self raises the
        // ORDINARY missing-argument message, not the "Expected ':' not '.'" one.
        // Entirely different sentences, and these four were the odd ones out --
        // Connect, Disconnect, FromName and FromValue all take this path and
        // match a client exactly. The sample fingerprints all four by calling
        // them bare inside xpcall and packing the message, so the text is a key
        // input. Measured, RBX_120: 57 of 61 functions matched and these were
        // the whole difference.
        raiseEnumLookupArgError(state, lua_gettop(state) == 0, 1, "Shuffle", "Random");
    luaL_checktype(state, 2, LUA_TTABLE);
    const int count = lua_objlen(state, 2);
    // Fisher-Yates, in place, exactly as Shuffle is documented to behave.
    for (int index = count; index > 1; --index)
    {
        const int swap = static_cast<int>(box->engine.nextInteger(1, index));
        if (swap == index)
            continue;
        lua_rawgeti(state, 2, index);
        lua_rawgeti(state, 2, swap);
        lua_rawseti(state, 2, index);
        lua_rawseti(state, 2, swap);
    }
    return 0;
}

namespace
{
const Value* recordField(const RecordBox& box, std::string_view name)
{
    for (const RecordField& field : box.fields)
        if (field.name == name)
            return &field.value;
    return nullptr;
}

Vector3 recordVector3(const RecordBox& box, std::string_view name)
{
    const Value* field = recordField(box, name);
    const Vector3* value = field ? std::get_if<Vector3>(field) : nullptr;
    return value ? *value : Vector3{};
}

UDim2 checkUDim2(lua_State* state, int index)
{
    ValueBox* box = testValueBox(state, index);
    const UDim2* value = box ? std::get_if<UDim2>(&box->value) : nullptr;
    if (!value)
    {
        luaL_typeerror(state, index, "UDim2");
        return UDim2{}; // unreachable: luaL_typeerror does not return
    }
    return *value;
}

Vector2 checkVector2(lua_State* state, int index)
{
    ValueBox* box = testValueBox(state, index);
    const Vector2* value = box ? std::get_if<Vector2>(&box->value) : nullptr;
    if (!value)
    {
        luaL_typeerror(state, index, "Vector2");
        return Vector2{}; // unreachable
    }
    return *value;
}

// A Vector3 argument, in either form: the native vector everything now
// produces, or a boxed one that predates the change.
bool tryVector3(lua_State* state, int index, Vector3& out)
{
    if (lua_isvector(state, index))
    {
        const float* v = lua_tovector(state, index);
        if (!v)
            return false;
        out = Vector3{v[0], v[1], v[2]};
        return true;
    }
    ValueBox* box = testValueBox(state, index);
    const Vector3* value = box ? std::get_if<Vector3>(&box->value) : nullptr;
    if (!value)
        return false;
    out = *value;
    return true;
}

Vector3 checkVector3(lua_State* state, int index)
{
    Vector3 result;
    if (!tryVector3(state, index, result))
    {
        luaL_typeerror(state, index, "Vector3");
        return Vector3{}; // unreachable
    }
    return result;
}

EnumValue enumItem(std::string_view enumName, std::string_view itemName)
{
    return EnumValue{std::string(enumName), std::string(itemName),
        customluau::robloxenums::value(enumName, itemName)};
}

EnumValue checkEnumItem(lua_State* state, int index, const char* enumName)
{
    ValueBox* box = testValueBox(state, index);
    const EnumValue* value = box ? std::get_if<EnumValue>(&box->value) : nullptr;
    if (!value || value->enumName != enumName)
    {
        luaL_typeerror(state, index, enumName);
        return EnumValue{}; // unreachable
    }
    return *value;
}

// *** THE SAME CHECK, WITH THE OTHER SENTENCE. *** A client has (at least)
// three wordings for a bad enum argument, and which one appears is a property
// of the DATATYPE, not of the enum. Measured 2026-08-30, one run:
//
//   FloatCurveKey.new(0,5,'Cubic')      Invalid value for enum 'KeyInterpolationMode'
//   FloatCurveKey.new(0,5,3)            Invalid value for enum 'KeyInterpolationMode'
//   RotationCurveKey.new(0,CF,'Cubic')  Invalid value for enum 'KeyInterpolationMode'
//   Font.new('rbxasset://x','Bold')     Invalid value for enum 'FontWeight'
//   SecurityCapabilities.new('Run...')  Invalid value for enum 'SecurityCapability'
//   TweenInfo.new(1,'Quad')             TweenInfo.new second argument expects Enum.EasingStyle input
//   PathWaypoint.new(Vector3.new(),'Walk')   ACCEPTED -- coerced, no error at all
//   Axes.new('X')                            ACCEPTED
//
// So the bare form cannot be pushed into checkEnumItem for everyone: TweenInfo
// has its own sentence and two datatypes do not refuse strings in the first
// place. Only the types measured to use this wording call it. Note a NUMBER is
// refused here too, which is why this does not fall back to enum coercion.
EnumValue checkEnumItemBare(lua_State* state, int index, const char* enumName)
{
    ValueBox* box = testValueBox(state, index);
    const EnumValue* value = box ? std::get_if<EnumValue>(&box->value) : nullptr;
    if (!value || value->enumName != enumName)
        raiseBareLuaError(state, std::string("Invalid value for enum '") + enumName + "'");
    return *value;
}

// *** TWEENINFO'S OWN SENTENCE -- THE THIRD WORDING. *** It names the DATATYPE
// and the ARGUMENT ORDINAL rather than the enum, and it is not the generic
// luaL_typeerror form this used to raise. Measured against a real client
// 2026-08-30 (probes ERRWORD1/2/3/4):
//
//   TweenInfo.new(1,'Quad')            second argument expects Enum.EasingStyle input
//   TweenInfo.new(1,Quad,'Bogus')      third argument expects Enum.EasingDirection input
//   TweenInfo.new(1, 0)                ACCEPTED -> Linear   (coerced BY VALUE)
//   TweenInfo.new(1, 3)                ACCEPTED -> Quad
//   TweenInfo.new(1, 2.9)              ACCEPTED -> Back     (truncates toward zero)
//   TweenInfo.new(1, 11) / (1, -1)     refused with the same sentence
//   TweenInfo.new(1)                   ACCEPTED -> Quad     (omitted = default)
//   TweenInfo.new(1, nil)              REFUSED              (explicit nil is NOT default)
//
// That last row is why the caller tests `count`, not `lua_isnoneornil`: a
// client distinguishes an omitted argument from an explicit nil, and this host
// treated them alike.
EnumValue checkTweenEnum(lua_State* state, int index, const char* enumName,
    const char* ordinal)
{
    if (ValueBox* box = testValueBox(state, index))
    {
        const EnumValue* item = std::get_if<EnumValue>(&box->value);
        if (item && item->enumName == enumName)
            return *item;
    }
    else if (lua_isnumber(state, index))
    {
        // Truncation toward zero, not rounding: 2.9 answers Back (2), not Quad (3).
        const std::int64_t wanted =
            static_cast<std::int64_t>(lua_tonumber(state, index));
        if (const auto* list = customluau::robloxenums::members(enumName))
            for (const auto& member : *list)
                if (member.value == wanted)
                    return enumItem(enumName, member.name);
    }
    raiseBareLuaError(state, std::string("TweenInfo.new ") + ordinal
        + " argument expects Enum." + enumName + " input");
    return EnumValue{}; // unreachable
}
} // namespace

void Environment::Impl::pushRecord(lua_State* state, std::string_view typeName,
    std::vector<RecordField> fields, std::vector<Value> positional)
{
    pushBox<RecordBox>(state, recordMetatableName(typeName).c_str(),
        RecordBox{this, std::string(typeName), std::move(fields), std::move(positional)});
}

namespace
{
// Civil calendar conversions, done arithmetically rather than through the CRT:
// gmtime is not reentrant, its Windows variants differ, and this keeps the
// result identical everywhere. Days are counted from 1970-01-01.
struct CivilTime { std::int64_t year; unsigned month; unsigned day; unsigned hour; unsigned minute; unsigned second; unsigned milli; };

CivilTime civilFromMillis(std::int64_t millis)
{
    std::int64_t seconds = millis / 1000;
    std::int64_t milli = millis % 1000;
    if (milli < 0) { milli += 1000; --seconds; }
    std::int64_t days = seconds / 86400;
    std::int64_t rem = seconds % 86400;
    if (rem < 0) { rem += 86400; --days; }

    // Howard Hinnant's civil_from_days.
    days += 719468;
    const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const std::int64_t dayOfEra = days - era * 146097;
    const std::int64_t yearOfEra =
        (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
    const std::int64_t year = yearOfEra + era * 400;
    const std::int64_t dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const std::int64_t mp = (5 * dayOfYear + 2) / 153;
    const std::int64_t day = dayOfYear - (153 * mp + 2) / 5 + 1;
    const std::int64_t month = mp < 10 ? mp + 3 : mp - 9;

    return CivilTime{
        month <= 2 ? year + 1 : year,
        static_cast<unsigned>(month), static_cast<unsigned>(day),
        static_cast<unsigned>(rem / 3600), static_cast<unsigned>((rem % 3600) / 60),
        static_cast<unsigned>(rem % 60), static_cast<unsigned>(milli)};
}

std::int64_t millisFromCivil(std::int64_t year, unsigned month, unsigned day,
                             unsigned hour, unsigned minute, unsigned second, unsigned milli)
{
    year -= month <= 2 ? 1 : 0;
    const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
    const std::int64_t yearOfEra = year - era * 400;
    const std::int64_t dayOfYear =
        (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    const std::int64_t dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    const std::int64_t days = era * 146097 + dayOfEra - 719468;
    return ((days * 86400) + hour * 3600 + minute * 60 + second) * 1000 + milli;
}

std::string isoFromMillis(std::int64_t millis)
{
    const CivilTime time = civilFromMillis(millis);
    char buffer[64];
    const int written = std::snprintf(buffer, sizeof(buffer),
        "%04lld-%02u-%02uT%02u:%02u:%02u.%03uZ",
        static_cast<long long>(time.year), time.month, time.day,
        time.hour, time.minute, time.second, time.milli);
    return written > 0 ? std::string(buffer, static_cast<std::size_t>(written)) : std::string();
}

std::int64_t dateTimeMillis(const RecordBox& box)
{
    for (const RecordField& field : box.fields)
        if (field.name == "UnixTimestampMillis")
        {
            if (const std::int64_t* value = std::get_if<std::int64_t>(&field.value))
                return *value;
        }
    return 0;
}
} // namespace

void Environment::Impl::pushSequenceRecord(lua_State* state, std::string_view typeName,
    std::string_view childTypeName, std::vector<std::vector<RecordField>> children)
{
    RecordBox* box = pushBox<RecordBox>(state, recordMetatableName(typeName).c_str(),
        RecordBox{this, std::string(typeName), {}, {}, std::string(childTypeName), {}});
    box->children = std::move(children);
}

void Environment::Impl::pushRecordMethod(lua_State* state, std::string_view method)
{
    lua_pushlightuserdata(state, this);
    lua_pushlstring(state, method.data(), method.size());
    lua_pushcclosure(state, &lRecordMethod, internName(method), 2);
}

int Environment::Impl::lRecordNew(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const std::string typeName = lua_tostring(state, lua_upvalueindex(2));
    const int count = lua_gettop(state);
    ActiveStateScope scope(owner, state);

    // *** THREE CONSTRUCTORS WITH BESPOKE SENTENCES, none of them the luaL
    // wording. *** Measured, RBX_121, called with no arguments.
    //
    // PhysicalProperties USED TO BE HANDLED HERE and was wrong. The comment
    // claimed a client "really does end the message there, with the list of
    // four ways omitted" -- reading the trailing COLON as deliberate. It is not:
    // the colon is there because four indented lines follow it, and the probe
    // that captured it kept only the text up to the first newline. Re-measured
    // 2026-08-30 (PPARITY2) with a probe that flattens newlines first: the
    // no-argument message is the SAME full four-line message as 2, 4 and 7
    // arguments, and is raised by the arity check in the PhysicalProperties
    // branch below. A trailing colon on a captured message is a truncation
    // smell, not a finding.
    // NumberSequence and ColorSequence keep their bespoke sentence when the
    // first argument is an explicit nil too -- measured at one and two
    // arguments (FINGER2B, 2026-09-01). Gating on count alone sent new(nil)
    // down the generic path, which answered with the wrong wording AND, for
    // ColorSequence, the wrong expected type. Font is deliberately NOT included:
    // it agrees with a client at every arity already.
    const bool firstAbsentOrNil = count == 0 || lua_isnil(state, 1);
    if (firstAbsentOrNil)
    {
        if (typeName == "NumberSequence")
            raiseBareLuaError(state,
                "NumberSequence.new(): table of NumberSequenceKeypoints expected.");
        if (typeName == "ColorSequence")
            raiseBareLuaError(state, "ColorSequence.new(): table expected.");
        // Font took no arguments and returned a Font; a client refuses. Note
        // the CONSTRUCTOR names itself here ("to 'new'"), as Random.new does.
        if (typeName == "Font" && count == 0)
            raiseEnumLookupArgError(state, true, 1, "new", "string");
    }

    // *** Font WAS A STUB: it constructed and exposed NOTHING. *** Family,
    // Weight, Style and Bold all raised "'Family' is not a valid member of
    // Font", and fromEnum/fromName/fromId did not exist. Captured 2026-08-30
    // (probes FONT1 and FONT2) against a real client.
    //
    //     Font.new(family, weight?, style?)   weight defaults Regular (400),
    //                                         style defaults Normal (0)
    //     Font.new(5)                         ACCEPTED -- the family coerces to
    //                                         the string "5" rather than raising
    if (typeName == "Font")
    {
        const std::string family = luaL_checkstring(state, 1);
        const EnumValue weight =
            fontEnumArgument(state, 2, "FontWeight", "Regular", 400);
        const EnumValue style =
            fontEnumArgument(state, 3, "FontStyle", "Normal", 0);
        owner->pushRecord(state, "Font", {
            {"Family", family}, {"Weight", weight}, {"Style", style},
        });
        return 1;
    }

    if (typeName == "DockWidgetPluginGuiInfo")
    {
        // new(initialDockState, initialEnabled, overrideEnabledRestore,
        //     floatXSize, floatYSize, minWidth, minHeight) -- every argument
        // optional, and a client accepts a PARTIAL call (one argument works).
        //
        // Measured 2026-08-30 (DTYPE2/DTYPE3). The members are deliberately NOT
        // exposed: a client refuses `info.InitialDockState`, so tostring is the
        // ONLY observable this type has, which makes it load-bearing rather
        // than cosmetic.
        //
        //   defaults      InitialDockState:Right, everything else 0
        //   booleans      print as 0 / 1, not false / true
        //   sizes         TRUNCATE TOWARD ZERO -- (-1.5, -2.6, 2.4, 2.6)
        //                 becomes (-1, -2, 2, 2), and 1e10 saturates to
        //                 -2147483648, i.e. an int32 wrap rather than a clamp
        //   a string dock state
        //                 "DockWidgetPluginGuiInfo.new first argument expects
        //                  InitialDockState input"
        //   a numeric bool
        //                 "DockWidgetPluginGuiInfo.new second arg should be a
        //                  boolean for InitialEnabled."   (trailing full stop)
        EnumValue dockState{"InitialDockState", "Right", 3};
        // The `!lua_isnil` here silently ACCEPTED new(nil) and returned the
        // Right default; a client raises the InitialDockState sentence for an
        // explicit nil at one, two and three arguments. Absent still defaults.
        // Measured 2026-09-01 (FINGER2B, NILVAL1).
        if (count >= 1)
        {
            ValueBox* given = testValueBox(state, 1);
            const EnumValue* item = given ? std::get_if<EnumValue>(&given->value) : nullptr;
            if (!item || item->enumName != "InitialDockState")
                raiseBareLuaError(state,
                    "DockWidgetPluginGuiInfo.new first argument expects InitialDockState input");
            dockState = *item;
        }
        const auto flag = [&](int index, const char* member) {
            if (count < index || lua_isnil(state, index))
                return false;
            if (!lua_isboolean(state, index))
                raiseBareLuaError(state,
                    std::string("DockWidgetPluginGuiInfo.new second arg should be a boolean for ")
                    + member + ".");
            return lua_toboolean(state, index) != 0;
        };
        const bool enabled = flag(2, "InitialEnabled");
        const bool override = flag(3, "InitialEnabledShouldOverrideRestore");
        // Truncation toward zero, and OUT OF RANGE GOES TO INT32_MIN -- not a
        // modular wrap. Measured: 1e10 prints -2147483648. A wrap would give
        // 1410065408 (1e10 mod 2^32), so the two are easy to tell apart and the
        // client is doing the x86 float-to-int conversion, which yields the
        // "integer indefinite" 0x80000000 for anything it cannot represent.
        // NaN takes the same path on that instruction; that case is unmeasured.
        //
        // Stored as an integer rather than a double so tostring renders
        // -2147483648 in full: the shared %.9g formatter would print
        // -2.14748365e+09, which no client shows. The fields are unreadable
        // from Lua on this type, so the storage choice only affects tostring.
        const auto size = [&](int index) -> std::int64_t {
            if (count < index || lua_isnil(state, index))
                return 0;
            const double raw = luaL_checknumber(state, index);
            const double truncated = std::trunc(raw);
            if (!(truncated >= -2147483648.0 && truncated <= 2147483647.0))
                return -2147483648ll;
            return static_cast<std::int64_t>(truncated);
        };
        owner->pushRecord(state, "DockWidgetPluginGuiInfo", {
            {"InitialDockState", dockState},
            {"InitialEnabled", enabled},
            {"InitialEnabledShouldOverrideRestore", override},
            {"FloatingXSize", size(4)},
            {"FloatingYSize", size(5)},
            {"MinWidth", size(6)},
            {"MinHeight", size(7)},
        });
        return 1;
    }

    if (typeName == "CatalogSearchParams")
    {
        // The fourteen members and their defaults, measured 2026-08-30
        // (studio-harness DTYPE1..DTYPE3, CSP2). Every one is writable; this
        // host exposed NONE of them and refused every write as
        // "SearchKeyword cannot be assigned to".
        //
        // MaxPrice's default is INT32_MAX, not a sentinel this host invented,
        // and Limit defaults to 30 rather than 0. BundleTypes and AssetTypes are
        // arrays and live in the record's side table, exactly as the params
        // objects' instance lists do; they read back as real Lua tables.
        owner->pushRecord(state, "CatalogSearchParams", {
            {"SearchKeyword", std::string()},
            {"MinPrice", 0.0},
            {"MaxPrice", 2147483647.0},
            {"SortType", EnumValue{"CatalogSortType", "Relevance", 0}},
            {"SortAggregation", EnumValue{"CatalogSortAggregation", "AllTime", 0}},
            {"CategoryFilter", EnumValue{"CatalogCategoryFilter", "None", 0}},
            {"SalesTypeFilter", EnumValue{"SalesTypeFilter", "All", 1}},
            {"IncludeOffSale", false},
            {"CreatorName", std::string()},
            {"CreatorType", EnumValue{"CreatorTypeFilter", "All", 0}},
            {"CreatorId", 0.0},
            {"Limit", 30.0},
        });
        return 1;
    }

    if (typeName == "SecurityCapabilities")
    {
        // *** THE ORDER IS THE CLIENT'S OWN, NOT THE ARGUMENT ORDER AND NOT
        // THIS HOST'S ENUM NUMBERING. *** Measured 2026-08-30 at real
        // LocalScript level:
        //     new(Network, RunClientScript) -> "RunClientScript | Network"
        //     new(RunClientScript, Network) -> "RunClientScript | Network"
        //     the two compare EQUAL, so it is a set, not a sequence
        //     new(Network, Network)         -> "Network"   (duplicates collapse)
        //
        // kSecurityCapabilityOrder below is the exact sequence a client printed
        // for fromCurrent(). It is NOT the order in RobloxEnumTable.hpp -- that
        // table numbers AssetRequire 3 and Avatar 16, and this client's list
        // contains neither, carrying Unassigned, LoadUnownedAsset and
        // AvatarAppearance in their place. Sorting by enum VALUE would therefore
        // produce a different string from the one measured, so the measured
        // sequence is used directly. A name outside it keeps enum order after
        // the known ones -- unmeasured, and flagged as such rather than guessed
        // into the middle.
        // new() takes any number of Enum.SecurityCapability items, INCLUDING
        // none. Measured 2026-08-30:
        //     new()                              tostring is "" (length 0)
        //     new(RunClientScript)               "RunClientScript"
        //     new(Network, RunClientScript)      " | "-joined
        //     new("RunClientScript")             Invalid value for enum 'SecurityCapability'
        //     new(0)                             the same -- a NUMBER is refused too,
        //                                        so the usual enum coercion is not in play
        //
        // The names are kept as positional strings: a client exposes no members
        // at all on this type, so there is nothing for `fields` to answer and a
        // field would invent a member that a client refuses.
        std::vector<std::string> names;
        names.reserve(static_cast<std::size_t>(count));
        for (int index = 1; index <= count; ++index)
        {
            std::string name = checkEnumItemBare(state, index, "SecurityCapability").itemName;
            if (std::find(names.begin(), names.end(), name) == names.end())
                names.push_back(std::move(name));
        }
        std::sort(names.begin(), names.end(),
            [](const std::string& a, const std::string& b) {
                const std::size_t ra = securityCapabilityRank(a);
                const std::size_t rb = securityCapabilityRank(b);
                return ra != rb ? ra < rb : a < b;
            });
        std::vector<Value> capabilities;
        capabilities.reserve(names.size());
        for (std::string& name : names)
            capabilities.emplace_back(std::move(name));
        owner->pushRecord(state, "SecurityCapabilities", {}, std::move(capabilities));
        return 1;
    }

    if (typeName == "FloatCurveKey" || typeName == "RotationCurveKey")
    {
        // *** BOTH CURVE KEYS, MEASURED TOGETHER (DTYPE1/2/3, 2026-08-30). ***
        // The previous model of FloatCurveKey was wrong in three separate ways
        // and RotationCurveKey constructed a record with no members at all.
        //
        //   arity        two OR three; the interpolation DEFAULTS to Cubic.
        //                Any other count -- 0, 1, 4, 5 -- raises the same bare
        //                sentence, measured at each of those counts:
        //                  "<Type>.new expects 2 or 3 input arguments"
        //                The old "Trying to create a ... with wrong number of
        //                arguments" wording is not a client's, and the old
        //                `count < 3` rejected the legal two-argument form.
        //   tangents     FloatCurveKey leaves LeftTangent/RightTangent NIL
        //                until they are written; RotationCurveKey starts them
        //                at 0. The old code gave BOTH a 0, under a comment
        //                asserting "readable in every mode, as on a client" --
        //                for FloatCurveKey a client answers nil, and the
        //                difference shows in tostring as `nil` vs `0`.
        //                They are stored as monostate so the member EXISTS and
        //                reads nil, which is not the same as being absent: an
        //                absent member raises, and these do not.
        //   Value        RotationCurveKey keeps the ROTATION ONLY. Measured:
        //                RotationCurveKey.new(1, CFrame.new(4,5,6)).Value is
        //                "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1" -- the position
        //                is dropped, the 3x3 basis kept. A non-CFrame value is
        //                not refused; it silently yields the identity.
        const bool rotation = typeName == "RotationCurveKey";
        if (count < 2 || count > 3)
            raiseBareLuaError(state, typeName + ".new expects 2 or 3 input arguments");
        // *** AN EXPLICIT nil READS AS 0 HERE, IT DOES NOT RAISE. *** With two
        // nils a client builds {Cubic, 0, 0, nil, nil}; luaL_checknumber
        // refused it with the generic "(number expected, got nil)". Measured
        // 2026-09-01 (FINGER2B, NILVAL1, NILVAL2): new(nil,7) keeps Value 7 and
        // new(3,nil) keeps Time 3, so the two slots default independently.
        const double time = lua_isnil(state, 1) ? 0.0 : luaL_checknumber(state, 1);
        // Cubic is the default when the third argument is omitted; a string is
        // still refused, so the ordinary enum coercion does not apply here.
        const EnumValue interpolation = count >= 3
            ? checkEnumItemBare(state, 3, "KeyInterpolationMode")
            : EnumValue{"KeyInterpolationMode", "Cubic", 3};

        // *** FLOAT32 AT CONSTRUCTION, like every sibling datatype. *** This one
        // kept the double, so tostring printed 0.1 and 0.333333333 where a client
        // prints 0.100000001 and 0.333333343 -- the float32 values at %.9g.
        // Measured 2026-08-30 (FMT1). NumberSequenceKeypoint beside it already
        // narrowed; this was the last record scalar that did not.
        std::vector<RecordField> fields;
        fields.push_back({"Time", asFloat32(time)});
        if (rotation)
        {
            CFrame value;
            Value given;
            std::string ignored;
            if (owner->readValue(state, 2, given, ignored))
                if (const CFrame* frame = std::get_if<CFrame>(&given))
                    value.rotation = frame->rotation; // position deliberately dropped
            fields.push_back({"Value", value});
        }
        else
        {
            fields.push_back({"Value",
                asFloat32(lua_isnil(state, 2) ? 0.0 : luaL_checknumber(state, 2))});
        }
        fields.push_back({"Interpolation", interpolation});
        fields.push_back({"LeftTangent", rotation ? Value{0.0} : Value{std::monostate{}}});
        fields.push_back({"RightTangent", rotation ? Value{0.0} : Value{std::monostate{}}});
        owner->pushRecord(state, typeName, std::move(fields));
        return 1;
    }

    if (typeName == "Path2DControlPoint")
    {
        // Three documented overloads: new(), new(position), and
        // new(position, leftTangent, rightTangent). Two arguments is not one
        // of them, and Roblox rejects it rather than defaulting the third.
        if (count != 0 && count != 1 && count != 3)
            return raiseLuaError(
                state, "Trying to create a Path2DControlPoint with wrong number of arguments");

        UDim2 position;
        UDim2 leftTangent;
        UDim2 rightTangent;
        if (count >= 1)
            position = checkUDim2(state, 1);
        if (count == 3)
        {
            leftTangent = checkUDim2(state, 2);
            rightTangent = checkUDim2(state, 3);
        }
        owner->pushRecord(state, typeName, {
            {"Position", position},
            {"LeftTangent", leftTangent},
            {"RightTangent", rightTangent},
        });
        return 1;
    }

    if (typeName == "Ray")
    {
        Vector3 origin;
        Vector3 direction;
        if (count >= 1)
            origin = checkVector3(state, 1);
        if (count >= 2)
            direction = checkVector3(state, 2);
        owner->pushRecord(state, typeName, {{"Origin", origin}, {"Direction", direction}});
        return 1;
    }

    if (typeName == "Region3")
    {
        Vector3 minimum;
        Vector3 maximum;
        if (count >= 1)
            minimum = checkVector3(state, 1);
        if (count >= 2)
            maximum = checkVector3(state, 2);
        // Region3 reports a centre CFrame and a size, not the corners it was
        // built from.
        CFrame frame;
        frame.position = Vector3{
            (minimum.x + maximum.x) * 0.5,
            (minimum.y + maximum.y) * 0.5,
            (minimum.z + maximum.z) * 0.5};
        owner->pushRecord(state, typeName, {{"CFrame", frame}, {"Size", subtract(maximum, minimum)}});
        return 1;
    }

    if (typeName == "TweenInfo")
    {
        // Roblox has a bespoke message for this one rather than the generic
        // "invalid argument #1" form.
        // *** AN EXPLICIT nil IS NOT AN ABSENT ARGUMENT. *** lua_isnoneornil
        // let TweenInfo.new(nil) through and it CONSTRUCTED a TweenInfo; a
        // client raises this same sentence for a nil, and goes on blaming the
        // FIRST argument at two and three arguments rather than moving on to
        // complain about the second. Only a genuinely absent argument defaults.
        // Measured 2026-09-01 (FINGER2B, NILVAL1).
        if (count >= 1 && !lua_isnumber(state, 1))
            return raiseLuaError(state, "TweenInfo.new first argument expects a number for time.");
        // *** THE LAST DATATYPE SCALAR THAT WAS NOT NARROWED. *** Every other
        // record narrows at construction -- PhysicalProperties explicitly,
        // NumberSequenceKeypoint, Ray and Region3 through Vector3 -- and this
        // one alone kept the double, so TweenInfo.new(0.1).Time answered
        // 0.10000000000000001 where every sibling answers 0.10000000149011612.
        //
        // *** APPLYING THE GENERAL RULE, NOT A MEASUREMENT. *** RBX_63 confirms
        // float32 storage for UDim, UDim2, Rect, Color3 and CFrame, and the
        // rule is stated generally in the docs; TweenInfo is simply not in the
        // captured set. Every measured TweenInfo row uses Time = 1, which
        // cannot tell the two apart. A capture of TweenInfo.new(0.1).Time
        // settles it, and the cost of being wrong here is 1e-08 on a tween
        // duration against a self-inconsistent datatype.
        const double time = asFloat32(luaL_optnumber(state, 1, 1.0));
        EnumValue style = enumItem("EasingStyle", "Quad");
        EnumValue direction = enumItem("EasingDirection", "Out");
        // `count`, not lua_isnoneornil: a client takes the default only when the
        // argument is OMITTED. An explicit nil is refused. See checkTweenEnum.
        if (count >= 2)
            style = checkTweenEnum(state, 2, "EasingStyle", "second");
        if (count >= 3)
            direction = checkTweenEnum(state, 3, "EasingDirection", "third");
        const std::int64_t repeatCount = static_cast<std::int64_t>(luaL_optinteger(state, 4, 0));
        const bool reverses = lua_isnoneornil(state, 5) ? false : lua_toboolean(state, 5) != 0;
        const double delayTime = asFloat32(luaL_optnumber(state, 6, 0.0));
        owner->pushRecord(state, typeName, {
            {"Time", time},
            {"EasingStyle", style},
            {"EasingDirection", direction},
            {"RepeatCount", repeatCount},
            {"Reverses", reverses},
            {"DelayTime", delayTime},
        });
        return 1;
    }

    if (typeName == "ColorSequenceKeypoint" || typeName == "NumberSequenceKeypoint")
    {
        const bool colour = typeName[0] == 'C';
        const double time = luaL_checknumber(state, 1);
        // .Time is float32 too, like .Value and .Envelope beside it. It was
        // missed because every probe used Time = 0.5, which is exactly
        // representable in both widths and so cannot show the difference.
        // Measured at Time = 0.3, RBX_63: a client reads 0.30000001192092896.
        // Covers NumberSequenceKeypoint and ColorSequenceKeypoint, which
        // share this construction path.
        std::vector<RecordField> fields{{"Time", asFloat32(time)}};
        if (colour)
        {
            ValueBox* box = testValueBox(state, 2);
            const Color3* value = box ? std::get_if<Color3>(&box->value) : nullptr;
            if (!value)
                // *** A FOURTH ERROR WORDING. *** Not the generic luaL_typeerror
                // form the siblings use -- this datatype has its own sentence,
                // with "arg" rather than "argument", the type spelled out, and a
                // trailing full stop. Measured against a real client 2026-08-30
                // (probe CTOR1):
                //     ColorSequenceKeypoint.new(0, Vector3.new(1,2,3))
                //       -> could not parse arg #2 to ColorSequenceKeypoint.new(),
                //          Color3 expected.
                // NumberSequenceKeypoint, which shares this constructor, uses the
                // GENERIC form for its own argument 2 ("invalid argument #2 to
                // 'new' (number expected, got Color3)") and is verified unchanged
                // -- so the wording is per-datatype even inside one code path.
                return raiseLuaError(state,
                    "could not parse arg #2 to ColorSequenceKeypoint.new(), Color3 expected.");
            fields.push_back({"Value", *value});
        }
        else
        {
            // Float32: a client stores these as floats, so .Value of 0.7 reads
            // back 0.69999998807907104 and .Envelope of 0.1 reads
            // 0.10000000149011612. Same signature as Vector2.Magnitude --
            // f32 roundtrip false here, true on Roblox. Measured, RBX_60.
            fields.push_back({"Value", asFloat32(luaL_checknumber(state, 2))});
            fields.push_back({"Envelope", asFloat32(luaL_optnumber(state, 3, 0.0))});
        }
        owner->pushRecord(state, typeName, std::move(fields));
        return 1;
    }

    if (typeName == "ColorSequence" || typeName == "NumberSequence")
    {
        const bool colour = typeName[0] == 'C';
        const std::string childName = colour ? "ColorSequenceKeypoint" : "NumberSequenceKeypoint";
        std::vector<std::vector<RecordField>> keypoints;

        const auto endpoint = [&](double time, int index) {
            std::vector<RecordField> keypoint{{"Time", time}};
            if (colour)
            {
                ValueBox* box = testValueBox(state, index);
                const Color3* value = box ? std::get_if<Color3>(&box->value) : nullptr;
                if (!value)
                {
                    raiseLuaTypeError(state, index, "Color3");
                    return keypoint;
                }
                keypoint.push_back({"Value", *value});
            }
            else
            {
                keypoint.push_back({"Value", luaL_checknumber(state, index)});
                keypoint.push_back({"Envelope", 0.0});
            }
            return keypoint;
        };

        if (lua_istable(state, 1))
        {
            // An array of keypoints, copied through as given.
            const int total = lua_objlen(state, 1);
            for (int index = 1; index <= total; ++index)
            {
                lua_rawgeti(state, 1, index);
                RecordBox* keypoint = testRecordBox(state, lua_gettop(state));
                if (!keypoint || keypoint->typeName != childName)
                    return raiseLuaError(state, "Unable to cast %s to %s",
                        luaL_typename(state, -1), childName.c_str());
                keypoints.push_back(keypoint->fields);
                lua_pop(state, 1);
            }
        }
        else if (count >= 2)
        {
            keypoints.push_back(endpoint(0.0, 1));
            keypoints.push_back(endpoint(1.0, 2));
        }
        else
        {
            // A single value becomes a constant sequence from 0 to 1.
            keypoints.push_back(endpoint(0.0, 1));
            keypoints.push_back(keypoints.front());
            keypoints.back()[0].value = 1.0;
        }
        owner->pushSequenceRecord(state, typeName, childName, std::move(keypoints));
        return 1;
    }

    if (typeName == "PhysicalProperties")
    {
        // *** THE VALID ARITIES ARE 1, 3, 5 AND 6 -- AND THEY ARE NOT
        // CONTIGUOUS. *** Measured 2026-08-30 (probe PPARITY2) against a real
        // client: 0, 2, 4 and 7+ each raise the same multi-line usage message.
        // The message's exact SHAPE -- a trailing newline after the colon, then
        // four lines each indented by five tabs, then a final newline -- comes
        // from PHYSPROP1, which logged it raw; PPARITY2 flattens whitespace runs
        // to " | " and so pins the wording and the arity set but not the indent.
        //
        // A single MATERIAL gives that material's properties; a single NUMBER
        // does NOT make a part of that density -- it answers an all-zero
        // "default" object whose tostring is the word "default". Both are
        // one-argument calls, so the TYPE decides, not the count.
        const int given = lua_gettop(state);
        if (given != 1 && given != 3 && given != 5 && given != 6)
            return raiseBareLuaError(state,
                "Invalid number of arguments: " + std::to_string(given)
                + ". Four ways to call PhysicalProperties.new:\n"
                  "\t\t\t\t\t1. new(material: Material)  -- returns default properties for the given material\n"
                  "\t\t\t\t\t2. new(density: number, friction: number, elasticity: number)\n"
                  "\t\t\t\t\t3. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number)\n"
                  "\t\t\t\t\t4. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number, acousticAbsorption: number)\n");

        // A lone NUMBER: the all-zero default object. Reachable only this way --
        // the numeric constructor below floors density at 0.0001, so no valid
        // 3/5/6-argument call can produce six zeroes, which is what makes the
        // all-zero state a sound marker for tostring to print "default".
        // A lone explicit nil lands here too: a client answers the same
        // all-zero "default" object it gives a lone number, where this host
        // fell through to the numeric path and raised. Measured 2026-09-01
        // (FINGER2B, NILVAL1).
        if (given == 1 && (lua_isnumber(state, 1) || lua_isnil(state, 1)))
        {
            owner->pushRecord(state, typeName, {
                {"Density", 0.0}, {"Friction", 0.0}, {"Elasticity", 0.0},
                {"FrictionWeight", 0.0}, {"ElasticityWeight", 0.0},
                {"AcousticAbsorption", 0.0},
            });
            return 1;
        }

        // The Enum.Material overload answers that material's own properties --
        // see physicalPropertiesFor, measured across every material. An enum
        // this host does not know still falls back to plastic, which is what it
        // did for everything before.
        if (ValueBox* given = testValueBox(state, 1); given != nullptr)
        {
            const EnumValue* item = std::get_if<EnumValue>(&given->value);
            const MaterialProperties* properties =
                item ? physicalPropertiesFor(item->itemName) : nullptr;
            owner->pushRecord(state, typeName, {
                {"Density", asFloat32(properties ? properties->density : 0.7)},
                {"Friction", asFloat32(properties ? properties->friction : 0.3)},
                {"Elasticity", asFloat32(properties ? properties->elasticity : 0.5)},
                {"FrictionWeight", asFloat32(properties ? properties->frictionWeight : 1.0)},
                {"ElasticityWeight", asFloat32(properties ? properties->elasticityWeight : 1.0)},
                {"AcousticAbsorption",
                 asFloat32(properties ? properties->acousticAbsorption : 0.3)},
            });
            return 1;
        }
        // Float32 throughout: RBX_63 measured Density, and the other four are
        // the same struct on a client. Narrowing only the measured one would
        // leave the record internally mixed, which is the mistake that made
        // CFrame .X disagree with GetComponents().
        // *** THE VALUES ARE CLAMPED, AND THIS HOST DID NOT CLAMP AT ALL. ***
        // Measured 2026-08-30 (probe ACOUSTIC2) against a real client:
        //
        //   new(1, 2, 3, 4, 5, 6)      1, 2, 1, 4, 5, 1     elasticity and
        //                                                   acoustic cut to 1
        //   new(1, 2, -1, 4, 5, -1)    1, 2, 0, 4, 5, 0     ...and to 0
        //   new(-1, -2, -3)            9.99999975e-05, 0, 0, 1, 1, 1
        //
        // So density has a FLOOR of 0.0001 rather than 0, friction a floor of
        // 0, and elasticity and acoustic absorption are held to [0, 1]. The two
        // WEIGHTS are not clamped -- 4 and 5 pass through untouched -- which is
        // why they are not run through the same helper.
        const auto clamp = [](double value, double low, double high) {
            return value < low ? low : (value > high ? high : value);
        };
        // *** A PROVIDED nil IS 0; ONLY AN ABSENT SLOT TAKES THE DEFAULT. ***
        // luaL_optnumber cannot tell the two apart -- it returns the default
        // for both -- so new(nil,nil,nil) came out with friction 0.3 and
        // elasticity 0.5 where a client gives 0 and 0. Measured 2026-09-01
        // (NILVAL2): new(nil,nil,nil) is "9.99999975e-05, 0, 0, 1, 1, 1", so
        // the three PROVIDED slots read 0 (density then floored to 0.0001)
        // while the three ABSENT ones keep 1, 1 and 1.
        const auto argnum = [&](int index, double fallback) {
            if (index > given)
                return fallback;
            return lua_isnil(state, index) ? 0.0 : luaL_checknumber(state, index);
        };
        owner->pushRecord(state, typeName, {
            {"Density", asFloat32(clamp(argnum(1, 0.0), 0.0001, 1e30))},
            {"Friction", asFloat32(clamp(argnum(2, 0.3), 0.0, 1e30))},
            {"Elasticity", asFloat32(clamp(argnum(3, 0.5), 0.0, 1.0))},
            {"FrictionWeight", asFloat32(argnum(4, 1.0))},
            {"ElasticityWeight", asFloat32(argnum(5, 1.0))},
            {"AcousticAbsorption", asFloat32(clamp(argnum(6, 1.0), 0.0, 1.0))},
        });
        return 1;
    }

    if (typeName == "PathWaypoint")
    {
        Vector3 position;
        if (count >= 1)
            position = checkVector3(state, 1);
        EnumValue action = enumItem("PathWaypointAction", "Walk");
        // *** A CLIENT IGNORES A NON-ENUMITEM HERE; IT DOES NOT REFUSE IT. ***
        // Measured 2026-08-30 (ERRWORD2/4): a string -- whether or not it names
        // a real member -- a number and a boolean all leave the default Walk in
        // place and raise NOTHING.
        //
        //   PathWaypoint.new(v, "Jump")   -> Action = Walk   (NOT Jump: no coercion)
        //   PathWaypoint.new(v, "Bogus")  -> Action = Walk
        //   PathWaypoint.new(v, 1)        -> Action = Walk
        //   PathWaypoint.new(v, true)     -> no error
        //
        // The "Jump" row is the one that matters: this is silent DISCARD, not
        // coercion by name, and reading ERRWORD1 alone would have suggested
        // coercion because the string tested there happened to equal the
        // default. Axes/Faces already behave this way (`if (!item) continue`).
        if (ValueBox* given = testValueBox(state, 2))
            if (const EnumValue* item = std::get_if<EnumValue>(&given->value);
                item && item->enumName == "PathWaypointAction")
                action = *item;
        std::string label;
        if (!lua_isnoneornil(state, 3))
            label = luaL_checkstring(state, 3);
        owner->pushRecord(state, typeName, {
            {"Position", position}, {"Action", action}, {"Label", label},
        });
        return 1;
    }

    if (typeName == "Axes" || typeName == "Faces")
    {
        // Both take a tuple of Enum.Axis / Enum.NormalId and expose one boolean
        // per face, with the axis aliases on Axes.
        bool top = false, bottom = false, left = false, right = false, back = false, front = false;
        for (int index = 1; index <= count; ++index)
        {
            ValueBox* box = testValueBox(state, index);
            const EnumValue* item = box ? std::get_if<EnumValue>(&box->value) : nullptr;
            if (!item)
                continue;
            const std::string& name = item->itemName;
            if (name == "Top") top = true;
            else if (name == "Bottom") bottom = true;
            else if (name == "Left") left = true;
            else if (name == "Right") right = true;
            else if (name == "Back") back = true;
            else if (name == "Front") front = true;
            else if (name == "X") { left = right = true; }
            else if (name == "Y") { top = bottom = true; }
            else if (name == "Z") { front = back = true; }
        }
        std::vector<RecordField> fields{
            {"Top", top}, {"Bottom", bottom}, {"Left", left},
            {"Right", right}, {"Back", back}, {"Front", front},
        };
        if (typeName == "Axes")
        {
            fields.push_back({"X", left || right});
            fields.push_back({"Y", top || bottom});
            fields.push_back({"Z", front || back});
        }
        owner->pushRecord(state, typeName, std::move(fields));
        return 1;
    }

    if (typeName == "BrickColor")
    {
        const BrickColorEntry* entry = nullptr;
        // *** ONE nil AND TWO nils DO DIFFERENT THINGS. *** Measured 2026-09-01
        // (FINGER2B, NILVAL1, NILVAL2) against a real client:
        //   new(nil)           "invalid argument #1 to 'new' (Color3 expected,
        //                       got nil)" -- it lands on the Color3 overload,
        //                       NOT the numeric one this host was naming
        //   new(nil,nil)       Really black (1003), i.e. the no-argument default
        //   new(nil,nil,nil)   Really black as well
        // Only an ALL-nil call is handled here. A mixed call such as
        // new(nil, 5) answers "Lime green" on a client and still does not here;
        // one data point is not enough to model that overload and guessing it
        // would be worse than leaving it visible.
        bool allNil = count >= 1;
        for (int index = 1; index <= count; ++index)
            if (!lua_isnil(state, index))
                allNil = false;
        if (allNil)
        {
            if (count == 1)
                raiseEnumLookupArgError(state, false, 1, "new", "Color3");
            entry = &brickColorByNumber(1003);
        }
        else if (lua_type(state, 1) == LUA_TSTRING)
            entry = &brickColorByName(lua_tostring(state, 1));
        else if (count >= 3)
            entry = &brickColorNearest(luaL_checknumber(state, 1),
                                       luaL_checknumber(state, 2),
                                       luaL_checknumber(state, 3));
        else if (ValueBox* box = testValueBox(state, 1))
        {
            const Color3* colour = std::get_if<Color3>(&box->value);
            entry = colour ? &brickColorNearest(colour->r, colour->g, colour->b)
                           : &brickColorByNumber(kDefaultBrickColor);
        }
        else if (count >= 1)
            entry = &brickColorByNumber(static_cast<int>(luaL_checknumber(state, 1)));
        else
            // *** THE NO-ARGUMENT DEFAULT IS "Really black" (1003), not the
            // numeric fallback. *** kDefaultBrickColor stays Medium stone grey --
            // that is what an UNKNOWN number resolves to, a different case that
            // this shared with by accident. Measured, RBX_121.
            entry = &brickColorByNumber(1003);

        const Color3 colour{channelFrom255(entry->r), channelFrom255(entry->g), channelFrom255(entry->b)};
        owner->pushRecord(state, typeName, {
            {"Name", std::string(entry->name)},
            {"Number", static_cast<std::int64_t>(entry->number)},
            {"Color", colour},
            {"r", colour.r}, {"g", colour.g}, {"b", colour.b},
        });
        return 1;
    }

    if (typeName == "OverlapParams" || typeName == "RaycastParams")
    {
        // Both take no constructor arguments and start from documented
        // defaults; a script reads and writes the fields afterwards.
        std::vector<RecordField> fields = {
            {"FilterType", EnumValue{"RaycastFilterType", "Exclude", 0}},
            // Left out of the record itself: the list is a table of Instances,
            // which no datatype value can hold, so it lives beside the record and
            // reads back as an empty table until something assigns one.
            {"CollisionGroup", std::string("Default")},
            {"RespectCanCollide", false},
            {"BruteForceAllSlow", false},
        };
        if (typeName == "OverlapParams")
        {
            fields.push_back(RecordField{"MaxParts", 0.0});
            fields.push_back(RecordField{"Tolerance", 0.0});
        }
        else
        {
            fields.push_back(RecordField{"IgnoreWater", false});
        }
        owner->pushRecord(state, typeName, fields);
        return 1;
    }

    if (typeName == "Vector2int16" || typeName == "Vector3int16")
    {
        // Components wrap into signed 16 bits. Missing arguments are zero, as
        // they are for the other vector constructors.
        const bool three = typeName == "Vector3int16";
        const double x = wrapToInt16(count >= 1 ? coerceNumber(state, 1) : 0.0);
        const double y = wrapToInt16(count >= 2 ? coerceNumber(state, 2) : 0.0);
        if (three)
        {
            const double z = wrapToInt16(count >= 3 ? coerceNumber(state, 3) : 0.0);
            owner->pushRecord(state, "Vector3int16", {{"X", x}, {"Y", y}, {"Z", z}});
        }
        else
        {
            owner->pushRecord(state, "Vector2int16", {{"X", x}, {"Y", y}});
        }
        return 1;
    }

    if (typeName == "Region3int16")
    {
        // *** IT TAKES Vector3int16, NOT Vector3, AND THIS HOST HAD IT EXACTLY
        // BACKWARDS. *** The comment here used to read "Roblox takes Vector3int16
        // here; this host has no such datatype, so it accepts Vector3". That
        // stopped being true when Vector3int16 was added as a record type, and
        // this constructor was never revisited -- so every CORRECT use of the
        // datatype raised, and every incorrect one was accepted.
        //
        // Measured against a real client 2026-08-30 (probe R3I16):
        //
        //   Region3int16.new(Vector3int16, Vector3int16)
        //       -> Min / Max, and typeof(Min) is "Vector3int16"
        //   Region3int16.new(Vector3, Vector3)
        //       -> invalid argument #1 to 'new' (Vector3int16 expected, got Vector3)
        //   Region3int16.new(Vector3int16, Vector3)
        //       -> the same, reported against argument #2
        //   Region3int16.new()
        //       -> Min = Max = (0, 0, 0)
        //
        // The members are themselves Vector3int16, which is why they are stored
        // as nested records rather than as Vector3 -- `typeof(r.Min)` is part of
        // the observable surface and answered "Vector3" before.
        const auto corner = [&](int index) -> std::shared_ptr<const RecordValue> {
            auto built = std::make_shared<RecordValue>();
            built->typeName = "Vector3int16";
            if (count < index)
            {
                // An omitted corner is (0, 0, 0), as it is on a client.
                built->fields.emplace_back("X", 0.0);
                built->fields.emplace_back("Y", 0.0);
                built->fields.emplace_back("Z", 0.0);
                return built;
            }
            RecordBox* given = testRecordBox(state, index);
            if (!given || given->typeName != "Vector3int16")
                raiseLuaTypeError(state, index, "Vector3int16");
            for (const RecordField& field : given->fields)
                built->fields.emplace_back(field.name, field.value);
            return built;
        };
        owner->pushRecord(state, typeName, {
            {"Min", corner(1)}, {"Max", corner(2)},
        });
        return 1;
    }

    // The remaining record datatypes are still placeholders. They keep their
    // constructor arguments readable by index, which is what the previous
    // table-shaped implementation offered, but now answer `typeof` correctly.
    std::vector<Value> positional;
    positional.reserve(static_cast<std::size_t>(count));
    for (int index = 1; index <= count; ++index)
    {
        Value value;
        std::string error;
        if (!owner->readValue(state, index, value, error))
            value = std::monostate{};
        positional.push_back(std::move(value));
    }
    owner->pushRecord(state, typeName, {}, std::move(positional));
    return 1;
}

int Environment::Impl::lRecordIndex(lua_State* state)
{
    RecordBox* box = testRecordBox(state, 1);
    if (!box)
        luaL_typeerror(state, 1, "Roblox datatype");
    Impl* owner = static_cast<Impl*>(box->owner);
    ActiveStateScope scope(owner, state);

    // *** THE KEY IS CHECKED FIRST, BEFORE ANY PER-TYPE BRANCH BELOW. *** Every
    // branch here is guarded by `lua_type(state, 2) == LUA_TSTRING`, so a NUMBER
    // key used to fall past all of them and reach the nil at the end:
    // PhysicalProperties.new(1,1,1)[1] quietly answered nil where a client
    // raises "'1' is not a valid member of PhysicalProperties", and Region3[1]
    // answered nil where a client refuses the key outright. Measured RAWIDX1.
    // luaL_checkstring converts the slot in place, so the branches below still
    // see a string for the coercing family.
    const std::string key = checkMemberKey(state, 2, memberKeyCoercesNumber(box->typeName));

    // *** DockWidgetPluginGuiInfo STORES its seven values but EXPOSES none. ***
    // Measured: `info.InitialDockState` raises on a client even though the
    // constructor clearly kept the value, because tostring prints it back. So
    // the fields exist for the formatter and are unreachable from Lua -- which
    // is why they are refused here rather than simply not stored. The message
    // is the quoted form for this type.
    if (box->typeName == "DockWidgetPluginGuiInfo" && lua_type(state, 2) == LUA_TSTRING)
        return raiseLuaError(state, "'%s' is not a valid member of DockWidgetPluginGuiInfo",
                             lua_tostring(state, 2));

    // A table-valued field set on a params object lives beside the record.
    if (lua_type(state, 2) == LUA_TSTRING)
    {
        // The two filter views read back through the same stored list, and each
        // answers an empty table when the other mode is the one in force --
        // which is also what an untouched params object answers, rather than
        // nil or a missing member.
        std::string wanted = lua_tostring(state, 2);
        bool filterView = false;
        if (box->typeName == "OverlapParams" || box->typeName == "RaycastParams")
        {
            if (wanted == "IncludeInstances" || wanted == "ExcludeInstances")
            {
                const bool include = wanted == "IncludeInstances";
                std::string mode = "Exclude";
                for (const RecordField& field : box->fields)
                    if (field.name == "FilterType")
                        if (const auto* item = std::get_if<EnumValue>(&field.value))
                            mode = item->itemName;
                if ((mode == "Include") != include)
                {
                    lua_createtable(state, 0, 0);
                    return 1;
                }
                wanted = "FilterDescendantsInstances";
                filterView = true;
            }
            else if (wanted == "FilterDescendantsInstances")
            {
                filterView = true;
            }
        }
        if (filterView)
        {
            lua_pushlstring(state, wanted.data(), wanted.size());
            lua_replace(state, 2);
        }

        lua_getfield(state, LUA_REGISTRYINDEX, kRecordTableFieldsKey);
        if (lua_istable(state, -1))
        {
            lua_pushlightuserdata(state, box);
            lua_rawget(state, -2);
            if (lua_istable(state, -1))
            {
                lua_pushvalue(state, 2);
                lua_rawget(state, -2);
                if (!lua_isnil(state, -1))
                {
                    lua_replace(state, 1);
                    lua_settop(state, 1);
                    return 1;
                }
                lua_pop(state, 1);
            }
            lua_pop(state, 1);
        }
        lua_pop(state, 1);
        if (filterView)
        {
            lua_createtable(state, 0, 0);
            return 1;
        }
        // An untouched CatalogSearchParams answers an EMPTY TABLE for its two
        // array members, not nil and not a missing member. Measured; without
        // this they would fall through to the field lookup, find nothing, and
        // raise on an object a client hands you a table for.
        if (box->typeName == "CatalogSearchParams"
            && (wanted == "BundleTypes" || wanted == "AssetTypes"))
        {
            lua_createtable(state, 0, 0);
            return 1;
        }
    }

    if (lua_type(state, 2) == LUA_TNUMBER)
    {
        const lua_Integer index = lua_tointeger(state, 2);
        if (index >= 1 && static_cast<std::size_t>(index) <= box->positional.size())
            owner->pushValue(state, box->positional[static_cast<std::size_t>(index) - 1]);
        else
            lua_pushnil(state);
        return 1;
    }

    // Font.Bold is DERIVED from Weight rather than stored -- see
    // fontWeightIsBold. It is answered before the field lookup because there is
    // no Bold field to find.
    if (box->typeName == "Font" && key == "Bold")
    {
        const Value* weight = recordField(*box, "Weight");
        const auto* item = weight ? std::get_if<EnumValue>(weight) : nullptr;
        lua_pushboolean(state, item && fontWeightIsBold(item->value) ? 1 : 0);
        return 1;
    }

    if (const Value* field = recordField(*box, key))
    {
        owner->pushValue(state, *field);
        return 1;
    }

    if (box->typeName == "Ray")
    {
        if (key == "Unit")
        {
            owner->pushRecord(state, "Ray", {
                {"Origin", recordVector3(*box, "Origin")},
                {"Direction", unit(recordVector3(*box, "Direction"))},
            });
            return 1;
        }
        if (key == "ClosestPoint" || key == "Distance")
        {
            owner->pushRecordMethod(state, key);
            return 1;
        }
    }
    if (box->typeName == "Region3" && key == "ExpandToGrid")
    {
        owner->pushRecordMethod(state, key);
        return 1;
    }
    if (box->typeName == "DateTime" &&
        (key == "ToIsoDate" || key == "ToUniversalTime" || key == "ToLocalTime" ||
         key == "FormatUniversalTime" || key == "FormatLocalTime"))
    {
        owner->pushRecordMethod(state, key);
        return 1;
    }
    if (key == "Keypoints" && !box->childTypeName.empty())
    {
        lua_createtable(state, static_cast<int>(box->children.size()), 0);
        int position = 1;
        for (const std::vector<RecordField>& keypoint : box->children)
        {
            owner->pushRecord(state, box->childTypeName, keypoint);
            lua_rawseti(state, -2, position++);
        }
        return 1;
    }

    // *** THE MEMBER NAME IS QUOTED FOR SOME DATATYPES AND BARE FOR OTHERS. ***
    // Not a style choice on this side -- measured 2026-08-30, same client, same
    // run, reading a member that does not exist:
    //
    //     'RotationValue' is not a valid member of RotationCurveKey     quoted
    //     'NOT_A_REAL_MEMBER' is not a valid member of CatalogSearchParams
    //     'InitialDockState' is not a valid member of DockWidgetPluginGuiInfo
    //     Value is not a valid member of Content                        bare
    //     Capabilities is not a valid member of SecurityCapabilities    bare
    //
    // Two different reflection paths inside a client produce the two forms. The
    // quoted set is listed rather than the bare one because every datatype that
    // predates this measurement already matched the bare wording, so listing
    // the exceptions keeps the untouched types untouched. Anything not measured
    // keeps the historical form.
    // The list moved to usesQuotedMemberError beside lValueIndex: the same split
    // applies to the VALUE datatypes (UDim, NumberRange and Rect all quote), so
    // one table now serves both reflection paths rather than two that can drift.
    if (usesQuotedMemberError(box->typeName))
        return raiseLuaError(state, "'%s' is not a valid member of %s",
            key.c_str(), box->typeName.c_str());
    return raiseLuaError(state, "%s is not a valid member of %s", key.c_str(), box->typeName.c_str());
}

int Environment::Impl::lRecordNewIndex(lua_State* state)
{
    RecordBox* box = testRecordBox(state, 1);
    if (!box)
        luaL_typeerror(state, 1, "Roblox datatype");
    const std::string name = checkMemberKey(state, 2, memberKeyCoercesNumber(box->typeName));

    // Most datatypes are immutable values. OverlapParams and RaycastParams are
    // not: they are configuration objects a script fills in after constructing
    // them, so refusing the write stopped any real use of them at the first
    // assignment.
    // *** CatalogSearchParams: fourteen writable members, each with its own
    // coercion rule. *** Measured 2026-08-30 (CSP2). Not one rule but four,
    // and they disagree with each other, so a single generic path would be
    // wrong somewhere:
    //
    //   numbers   TRUNCATE -- MinPrice = 1.5 reads back 1. Negatives are fine.
    //   strings   coerce a number -- SearchKeyword = 5 becomes "5".
    //   booleans  coerce anything truthy -- IncludeOffSale = "yes" becomes true.
    //   enums     do NOT coerce. CategoryFilter = 3 raises
    //             "Invalid value for enum 'CatalogCategoryFilter'", bare.
    //
    // The two array members are validated then handed to the shared side-table
    // path below, which is what makes them read back as real Lua tables.
    // *** Font IS MUTABLE. *** Measured (FONT2): f.Family, f.Weight and f.Bold
    // all take a write, and tostring reflects it immediately. Writing BOLD moves
    // WEIGHT -- true sets Bold (700), false sets Regular (400) -- because Bold
    // is derived and has nowhere of its own to live.
    //
    // Note the asymmetry with the read path, which is measured and not a slip:
    // a missing member READS as "'NoSuch' is not a valid member of Font" with
    // quotes, and WRITES as "NoSuch is not a valid member of Font" without.
    if (box->typeName == "Font")
    {
        const auto assignFont = [&](const char* field, Value value) {
            for (RecordField& existing : box->fields)
                if (existing.name == field)
                {
                    existing.value = std::move(value);
                    return;
                }
            box->fields.push_back(RecordField{field, std::move(value)});
        };
        if (name == "Family")
        {
            // Coerced, not refused: f.Family = 5 reads back "5".
            assignFont("Family", std::string(luaL_checkstring(state, 3)));
            return 0;
        }
        if (name == "Weight")
        {
            assignFont("Weight", fontEnumArgument(state, 3, "FontWeight", "Regular", 400));
            return 0;
        }
        if (name == "Style")
        {
            assignFont("Style", fontEnumArgument(state, 3, "FontStyle", "Normal", 0));
            return 0;
        }
        if (name == "Bold")
        {
            const bool bold = lua_toboolean(state, 3) != 0;
            assignFont("Weight", bold ? EnumValue{"FontWeight", "Bold", 700}
                                      : EnumValue{"FontWeight", "Regular", 400});
            return 0;
        }
        return raiseLuaError(state, "%s is not a valid member of Font", name.c_str());
    }

    if (box->typeName == "CatalogSearchParams")
    {
        struct MemberRule { const char* name; char kind; const char* enumName; };
        static constexpr std::array<MemberRule, 14> kMembers = {{
            {"SearchKeyword", 's', nullptr},
            {"MinPrice", 'n', nullptr},
            {"MaxPrice", 'n', nullptr},
            {"SortType", 'e', "CatalogSortType"},
            {"SortAggregation", 'e', "CatalogSortAggregation"},
            {"CategoryFilter", 'e', "CatalogCategoryFilter"},
            {"SalesTypeFilter", 'e', "SalesTypeFilter"},
            {"BundleTypes", 'a', "BundleType"},
            {"AssetTypes", 'a', "AvatarAssetType"},
            {"IncludeOffSale", 'b', nullptr},
            {"CreatorName", 's', nullptr},
            {"CreatorType", 'e', "CreatorTypeFilter"},
            {"CreatorId", 'n', nullptr},
            {"Limit", 'n', nullptr},
        }};
        const MemberRule* rule = nullptr;
        for (const MemberRule& candidate : kMembers)
            if (name == candidate.name)
                rule = &candidate;
        if (!rule)
            return raiseLuaError(state, "'%s' is not a valid member of CatalogSearchParams",
                                 name.c_str());

        Impl* owner = static_cast<Impl*>(box->owner);
        const auto assign = [&](Value value) {
            for (RecordField& field : box->fields)
            {
                if (field.name == name)
                {
                    field.value = std::move(value);
                    return;
                }
            }
            box->fields.push_back(RecordField{name, std::move(value)});
        };

        switch (rule->kind)
        {
        case 'n':
            // "invalid argument #3 (number expected, got string)" -- positioned,
            // and with NO function name, which is how a client words it here.
            if (!lua_isnumber(state, 3))
                return raiseLuaError(state, "invalid argument #3 (number expected, got %s)",
                                     luaL_typename(state, 3));
            assign(std::trunc(lua_tonumber(state, 3)));
            return 0;
        case 's':
            if (!lua_isstring(state, 3))
                return raiseLuaError(state, "invalid argument #3 (string expected, got %s)",
                                     luaL_typename(state, 3));
            assign(std::string(lua_tostring(state, 3)));
            return 0;
        case 'b':
            // Anything truthy, including a string; a client does not refuse it.
            assign(lua_toboolean(state, 3) != 0);
            return 0;
        case 'e':
            assign(checkEnumItemBare(state, 3, rule->enumName));
            return 0;
        case 'a':
        default:
            if (!lua_istable(state, 3))
                return raiseLuaError(state, "invalid argument #3 (table expected, got %s)",
                                     luaL_typename(state, 3));
            // Every element must be an item of the right enum. A raw number is
            // refused with its own bare sentence, distinct from the enum one.
            for (int index = 1;; ++index)
            {
                lua_rawgeti(state, 3, index);
                if (lua_isnil(state, -1))
                {
                    lua_pop(state, 1);
                    break;
                }
                ValueBox* element = testValueBox(state, -1);
                const EnumValue* item = element ? std::get_if<EnumValue>(&element->value) : nullptr;
                const bool ok = item && item->enumName == rule->enumName;
                lua_pop(state, 1);
                if (!ok)
                    raiseBareLuaError(state,
                        std::string("Invalid value for property, should be an array of enum '")
                        + rule->enumName + "'");
            }
            break; // fall through to the shared side-table store below
        }
        (void)owner;
    }

    if (box->typeName == "OverlapParams" || box->typeName == "RaycastParams"
        || box->typeName == "CatalogSearchParams")
    {
        Impl* owner = static_cast<Impl*>(box->owner);
        // The filter lists are arrays of Instances, which no datatype value can
        // hold, so they live in a table beside the record. Without this,
        // params.IncludeInstances = {...} -- the ordinary way these objects are
        // used -- failed on the first assignment.
        if (lua_istable(state, 3))
        {
            // IncludeInstances and ExcludeInstances are not separate lists.
            // They are two views of the one (FilterType, FilterDescendantsInstances)
            // pair, so assigning either sets the mode as well and the list is
            // kept under the one canonical name.
            std::string stored = name;
            if (name == "IncludeInstances" || name == "ExcludeInstances")
            {
                const bool include = name == "IncludeInstances";
                for (RecordField& field : box->fields)
                    if (field.name == "FilterType")
                        field.value = EnumValue{"RaycastFilterType",
                                                include ? "Include" : "Exclude",
                                                include ? 1 : 0};
                stored = "FilterDescendantsInstances";
            }

            lua_getfield(state, LUA_REGISTRYINDEX, kRecordTableFieldsKey);
            if (!lua_istable(state, -1))
            {
                lua_pop(state, 1);
                lua_newtable(state);
                lua_newtable(state);
                lua_pushliteral(state, "k");
                lua_setfield(state, -2, "__mode");
                lua_setmetatable(state, -2);
                lua_pushvalue(state, -1);
                lua_setfield(state, LUA_REGISTRYINDEX, kRecordTableFieldsKey);
            }
            const int store = lua_gettop(state);
            lua_pushlightuserdata(state, box);
            lua_rawget(state, store);
            if (!lua_istable(state, -1))
            {
                lua_pop(state, 1);
                lua_newtable(state);
                lua_pushlightuserdata(state, box);
                lua_pushvalue(state, -2);
                lua_rawset(state, store);
            }
            lua_pushlstring(state, stored.data(), stored.size());
            lua_pushvalue(state, 3);
            lua_rawset(state, -3);
            lua_settop(state, store - 1);
            return 0;
        }
        Value value;
        std::string error;
        if (!owner || !owner->readValue(state, 3, value, error))
            return raiseLuaError(state, "%s", error.empty() ? "unsupported value" : error.c_str());
        for (RecordField& field : box->fields)
        {
            if (field.name == name)
            {
                field.value = std::move(value);
                return 0;
            }
        }
        box->fields.push_back(RecordField{name, std::move(value)});
        return 0;
    }

    // *** THE CURVE KEYS ARE MUTABLE. *** Measured 2026-08-30: every one of
    // Time, Value, Interpolation, LeftTangent and RightTangent accepts a write
    // on both types, and the tangents are NOT type-checked -- a client accepts
    // `key.LeftTangent = "x"` without complaint. That is why this path does not
    // validate: refusing the string would be a divergence in the strict
    // direction, which is just as visible as the loose one.
    //
    // Writing Value on a RotationCurveKey drops the position exactly as the
    // constructor does: `key.Value = CFrame.new(9,9,9)` reads back as the
    // identity, so the rule belongs on both paths, not just construction.
    if (box->typeName == "FloatCurveKey" || box->typeName == "RotationCurveKey")
    {
        Impl* owner = static_cast<Impl*>(box->owner);
        Value value;
        std::string error;
        if (!owner || !owner->readValue(state, 3, value, error))
            return raiseLuaError(state, "%s", error.empty() ? "unsupported value" : error.c_str());
        if (box->typeName == "RotationCurveKey" && name == "Value")
        {
            CFrame kept;
            if (const CFrame* frame = std::get_if<CFrame>(&value))
                kept.rotation = frame->rotation;
            value = kept;
        }
        for (RecordField& field : box->fields)
        {
            if (field.name == name)
            {
                field.value = std::move(value);
                return 0;
            }
        }
        // Only the five known members exist; anything else is refused the way
        // an unknown member is refused everywhere else on these types -- which,
        // measured 2026-08-30, is "is not a valid member of" and NOT the
        // "cannot be assigned to" wording only Vector3 uses.
        return raiseLuaError(state, "%s is not a valid member of %s",
            name.c_str(), box->typeName.c_str());
    }

    // Same split as the value datatypes, and here the member list is to hand so
    // the two cases are exact. Measured 2026-08-30 (probes FMT1 / ASSIGN1):
    //
    //   TweenInfo.Time = 1       Time member of TweenInfo is read-only and
    //                            cannot be assigned to
    //   TweenInfo.Unknown = 1    Unknown is not a valid member of TweenInfo
    //
    // Both were "<name> cannot be assigned to" here, which is the wording only
    // Vector3 uses on a client.
    for (const RecordField& field : box->fields)
        if (field.name == name)
            return raiseLuaError(state,
                "%s member of %s is read-only and cannot be assigned to",
                name.c_str(), box->typeName.c_str());
    return raiseLuaError(state, "%s is not a valid member of %s",
        name.c_str(), box->typeName.c_str());
}

int Environment::Impl::lRecordMethod(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const std::string method = lua_tostring(state, lua_upvalueindex(2));
    RecordBox* box = testRecordBox(state, 1);
    if (!box)
        return raiseLuaError(state, "Expected ':' not '.' calling member function %s", method.c_str());
    ActiveStateScope scope(owner, state);

    if (box->typeName == "Ray" && (method == "ClosestPoint" || method == "Distance"))
    {
        const Vector3 origin = recordVector3(*box, "Origin");
        const Vector3 direction = recordVector3(*box, "Direction");
        const Vector3 point = checkVector3(state, 2);
        const double lengthSquared = dot(direction, direction);
        // A Ray extends forward from its origin only, so the projection is
        // clamped below at zero but not above.
        double along = lengthSquared > 0.0 ? dot(subtract(point, origin), direction) / lengthSquared : 0.0;
        if (along < 0.0)
            along = 0.0;
        const Vector3 closest = add(origin, Vector3{direction.x * along, direction.y * along, direction.z * along});
        if (method == "ClosestPoint")
        {
            owner->pushValue(state, closest);
            return 1;
        }
        lua_pushnumber(state, magnitude(subtract(point, closest)));
        return 1;
    }

    if (box->typeName == "Region3" && method == "ExpandToGrid")
    {
        const double resolution = luaL_checknumber(state, 2);
        const Value* frameField = recordField(*box, "CFrame");
        const CFrame* frame = frameField ? std::get_if<CFrame>(frameField) : nullptr;
        const Vector3 size = recordVector3(*box, "Size");
        const Vector3 centre = frame ? frame->position : Vector3{};
        const Vector3 minimum{centre.x - size.x * 0.5, centre.y - size.y * 0.5, centre.z - size.z * 0.5};
        const Vector3 maximum{centre.x + size.x * 0.5, centre.y + size.y * 0.5, centre.z + size.z * 0.5};
        // Snap outward to the grid: floor the low corner, ceil the high one.
        const auto snapDown = [resolution](double value) { return std::floor(value / resolution) * resolution; };
        const auto snapUp = [resolution](double value) { return std::ceil(value / resolution) * resolution; };
        const Vector3 grownMin{snapDown(minimum.x), snapDown(minimum.y), snapDown(minimum.z)};
        const Vector3 grownMax{snapUp(maximum.x), snapUp(maximum.y), snapUp(maximum.z)};
        CFrame expanded;
        expanded.position = Vector3{
            (grownMin.x + grownMax.x) * 0.5,
            (grownMin.y + grownMax.y) * 0.5,
            (grownMin.z + grownMax.z) * 0.5};
        owner->pushRecord(state, "Region3", {
            {"CFrame", expanded},
            {"Size", subtract(grownMax, grownMin)},
        });
        return 1;
    }

    if (box->typeName == "DateTime")
    {
        const std::int64_t millis = dateTimeMillis(*box);
        if (method == "ToIsoDate")
        {
            const std::string text = isoFromMillis(millis);
            lua_pushlstring(state, text.data(), text.size());
            return 1;
        }
        if (method == "ToUniversalTime" || method == "ToLocalTime")
        {
            // Offline there is no timezone database, so local time is UTC.
            const CivilTime time = civilFromMillis(millis);
            lua_createtable(state, 0, 7);
            const auto set = [&](const char* name, std::int64_t value) {
                lua_pushinteger(state, static_cast<lua_Integer>(value));
                lua_setfield(state, -2, name);
            };
            set("Year", time.year);   set("Month", time.month);  set("Day", time.day);
            set("Hour", time.hour);   set("Minute", time.minute); set("Second", time.second);
            set("Millisecond", time.milli);
            return 1;
        }
        // FormatUniversalTime / FormatLocalTime. Roblox takes an ICU pattern;
        // this supports the common date and time fields and leaves anything
        // else in place.
        const std::string pattern = luaL_checkstring(state, 2);
        const CivilTime time = civilFromMillis(millis);
        std::string out;
        for (std::size_t index = 0; index < pattern.size();)
        {
            const char letter = pattern[index];
            std::size_t run = 1;
            while (index + run < pattern.size() && pattern[index + run] == letter)
                ++run;
            char buffer[32];
            const auto pad = [&](std::int64_t value) {
                std::snprintf(buffer, sizeof(buffer), "%0*lld",
                    static_cast<int>(run), static_cast<long long>(value));
                out += buffer;
            };
            switch (letter)
            {
            case 'y': pad(run <= 2 ? time.year % 100 : time.year); break;
            case 'M': pad(time.month); break;
            case 'd': pad(time.day); break;
            case 'H': pad(time.hour); break;
            case 'm': pad(time.minute); break;
            case 's': pad(time.second); break;
            case 'S': pad(time.milli); break;
            default: out.append(run, letter); break;
            }
            index += run;
        }
        lua_pushlstring(state, out.data(), out.size());
        return 1;
    }

    return raiseLuaError(state, "%s is not a valid member of %s", method.c_str(), box->typeName.c_str());
}

int Environment::Impl::lVectorToString(lua_State* state)
{
    const Vector3 self = checkVector3(state, 1);
    const std::string text = robloxValueToString(Value{self});
    lua_pushlstring(state, text.data(), text.size());
    return 1;
}

int Environment::Impl::lRecordToString(lua_State* state)
{
    RecordBox* box = testRecordBox(state, 1);
    if (!box)
        luaL_typeerror(state, 1, "Roblox datatype");

    // Font prints its three fields, with the enum items as BARE NAMES rather
    // than "Enum.FontWeight.Regular" -- measured (FONT1):
    //   Font { Family = rbxasset://fonts/families/GothamSSm.json,
    //          Weight = Regular, Style = Normal }
    if (box->typeName == "Font")
    {
        const auto text = [&](const char* field) -> std::string {
            const Value* value = recordField(*box, field);
            if (!value) return {};
            if (const auto* item = std::get_if<EnumValue>(value)) return item->itemName;
            if (const auto* str = std::get_if<std::string>(value)) return *str;
            return robloxValueToString(*value);
        };
        const std::string rendered = "Font { Family = " + text("Family")
            + ", Weight = " + text("Weight") + ", Style = " + text("Style") + " }";
        lua_pushlstring(state, rendered.data(), rendered.size());
        return 1;
    }

    if (box->typeName == "Vector2int16" || box->typeName == "Vector3int16")
    {
        // Rendered like the other vectors -- "3, 4" -- not as the type name.
        const auto component = [&](const char* name) {
            const Value* value = recordField(*box, name);
            const double* number = value ? std::get_if<double>(value) : nullptr;
            return number ? *number : 0.0;
        };
        std::string text = robloxValueToString(Value{component("X")}) + ", "
            + robloxValueToString(Value{component("Y")});
        if (box->typeName == "Vector3int16")
            text += ", " + robloxValueToString(Value{component("Z")});
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    // *** AN EMBEDDED Vector3 IS NOT FORMATTED LIKE A BARE ONE. *** A standalone
    // Vector3 prints with Luau's NUMBER formatting, but the same vector inside
    // another datatype's tostring prints at %.9g. Measured 2026-08-30 (FMT1):
    //
    //   tostring(Vector3.new(0.1,0,0))          0.10000000149011612, 0, 0
    //   tostring(Ray.new(Vector3.new(0.1,0,0)…)) {0.100000001, 0, 0}, …
    //
    // This host reused robloxValueToString for the embedded case, so Ray,
    // Region3 and PathWaypoint printed their vectors at full width.
    const auto embeddedVector = [&](const char* field) {
        const Vector3 v = recordVector3(*box, field);
        return formatComponent(v.x) + ", " + formatComponent(v.y) + ", "
             + formatComponent(v.z);
    };

    if (box->typeName == "Ray")
    {
        // Roblox renders a Ray as its two braced vectors.
        const std::string text = "{" + embeddedVector("Origin") + "}, {"
            + embeddedVector("Direction") + "}";
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "Region3int16")
    {
        // "0, 0, 0; 1, 2, 3" -- the two corners, semicolon separated, the same
        // shape Region3 uses. This had no branch at all, so it fell through to
        // the type name. Measured 2026-08-30 (FMT1).
        const auto corner = [&](const char* field) {
            const Value* value = recordField(*box, field);
            const auto* nested = value
                ? std::get_if<std::shared_ptr<const RecordValue>>(value) : nullptr;
            if (!nested || !*nested)
                return std::string("0, 0, 0");
            std::string text;
            for (const char* axis : {"X", "Y", "Z"})
            {
                for (const auto& field2 : (*nested)->fields)
                    if (field2.first == axis)
                    {
                        if (!text.empty())
                            text += ", ";
                        text += robloxValueToString(field2.second);
                    }
            }
            return text;
        };
        const std::string text = corner("Min") + "; " + corner("Max");
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "PathWaypoint")
    {
        // "{0.100000001, 0, 0}, Walk, " -- braced position, the action's bare
        // item name, then the label, with the trailing separator present even
        // when the label is empty. Measured 2026-08-30 (FMT1); this had no
        // branch and printed the type name.
        const Value* action = recordField(*box, "Action");
        const EnumValue* item = action ? std::get_if<EnumValue>(action) : nullptr;
        const Value* label = recordField(*box, "Label");
        const std::string* labelText = label ? std::get_if<std::string>(label) : nullptr;
        const std::string text = "{" + embeddedVector("Position") + "}, "
            + (item ? item->itemName : std::string()) + ", "
            + (labelText ? *labelText : std::string());
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "DateTime")
    {
        // A client prints the UNIX TIMESTAMP, nothing else. Measured 2026-08-30
        // (FMT1): DateTime.fromUnixTimestamp(0) is "0". No branch existed.
        if (const Value* stamp = recordField(*box, "UnixTimestamp"))
        {
            const std::string text = robloxValueToString(*stamp);
            lua_pushlstring(state, text.data(), text.size());
            return 1;
        }
    }

    if (box->typeName == "Region3")
    {
        // Roblox prints the centre CFrame and the size, semicolon-separated.
        const Value* frame = recordField(*box, "CFrame");
        // The Size is an EMBEDDED vector -- %.9g, not Luau number width.
        const std::string text = robloxValueToString(frame ? *frame : Value{CFrame{}}) + "; "
            + embeddedVector("Size");
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "BrickColor")
    {
        // Roblox prints a BrickColor as its name.
        if (const Value* name = recordField(*box, "Name"))
            if (const std::string* text = std::get_if<std::string>(name))
            {
                lua_pushlstring(state, text->data(), text->size());
                return 1;
            }
    }

    if (box->typeName == "DockWidgetPluginGuiInfo")
    {
        // Space separated `Member:value`, no braces and no type-name prefix --
        // a different shape again from Content's and the curve keys'. Booleans
        // render as 0/1. Measured default:
        //   "InitialDockState:Right InitialEnabled:0
        //    InitialEnabledShouldOverrideRestore:0 FloatingXSize:0
        //    FloatingYSize:0 MinWidth:0 MinHeight:0"
        // This is the ONLY observable the type has: a client refuses every
        // member read, so anything examining one of these is reading this
        // string.
        const auto item = [&](const char* field) {
            const Value* value = recordField(*box, field);
            const EnumValue* found = value ? std::get_if<EnumValue>(value) : nullptr;
            return found ? found->itemName : std::string();
        };
        const auto flag = [&](const char* field) {
            const Value* value = recordField(*box, field);
            const bool* found = value ? std::get_if<bool>(value) : nullptr;
            return std::string((found && *found) ? "1" : "0");
        };
        // The sizes are stored as integers, so they render in full rather than
        // through the %.9g float formatter -- which would turn -2147483648 into
        // -2.14748365e+09.
        const auto number = [&](const char* field) {
            const Value* value = recordField(*box, field);
            const std::int64_t* found = value ? std::get_if<std::int64_t>(value) : nullptr;
            return std::to_string(found ? *found : 0);
        };
        const std::string text = "InitialDockState:" + item("InitialDockState")
            + " InitialEnabled:" + flag("InitialEnabled")
            + " InitialEnabledShouldOverrideRestore:" + flag("InitialEnabledShouldOverrideRestore")
            + " FloatingXSize:" + number("FloatingXSize")
            + " FloatingYSize:" + number("FloatingYSize")
            + " MinWidth:" + number("MinWidth")
            + " MinHeight:" + number("MinHeight");
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "CatalogSearchParams")
    {
        // *** THREE MEMBERS ARE OMITTED WHEN THEY HOLD THEIR DEFAULT. ***
        // Measured: a fresh object prints ELEVEN entries, and MinPrice, MaxPrice
        // and CreatorId only appear once they differ from 0, 2147483647 and 0.
        // Assigning a default explicitly does NOT make them appear, so the rule
        // is the VALUE, not whether it was written. Limit is unconditional and
        // prints even at 0.
        //
        // The array members print their enum VALUES, comma separated with no
        // space -- "AssetTypes=2,8,11" -- and an empty list prints nothing after
        // the "=". Order below is a client's, not field order.
        const auto number = [&](const char* field) {
            const Value* value = recordField(*box, field);
            const double* found = value ? std::get_if<double>(value) : nullptr;
            return found ? *found : 0.0;
        };
        const auto text = [&](const char* field) {
            const Value* value = recordField(*box, field);
            const std::string* found = value ? std::get_if<std::string>(value) : nullptr;
            return found ? *found : std::string();
        };
        const auto item = [&](const char* field) {
            const Value* value = recordField(*box, field);
            const EnumValue* found = value ? std::get_if<EnumValue>(value) : nullptr;
            return found ? found->itemName : std::string();
        };
        const auto flag = [&](const char* field) {
            const Value* value = recordField(*box, field);
            const bool* found = value ? std::get_if<bool>(value) : nullptr;
            return std::string((found && *found) ? "true" : "false");
        };
        // The array members live in the side table, so they are read back off
        // the Lua side rather than out of `fields`.
        const auto list = [&](const char* field) {
            std::string joined;
            lua_getfield(state, LUA_REGISTRYINDEX, kRecordTableFieldsKey);
            if (lua_istable(state, -1))
            {
                lua_pushlightuserdata(state, box);
                lua_rawget(state, -2);
                if (lua_istable(state, -1))
                {
                    lua_getfield(state, -1, field);
                    if (lua_istable(state, -1))
                    {
                        for (int index = 1;; ++index)
                        {
                            lua_rawgeti(state, -1, index);
                            if (lua_isnil(state, -1))
                            {
                                lua_pop(state, 1);
                                break;
                            }
                            if (ValueBox* element = testValueBox(state, -1))
                                if (const EnumValue* enumItem =
                                        std::get_if<EnumValue>(&element->value))
                                {
                                    if (!joined.empty())
                                        joined += ",";
                                    joined += std::to_string(enumItem->value);
                                }
                            lua_pop(state, 1);
                        }
                    }
                    lua_pop(state, 1);
                }
                lua_pop(state, 1);
            }
            lua_pop(state, 1);
            return joined;
        };

        std::string out = "CatalogSearchParams{SearchKeyword=" + text("SearchKeyword");
        if (number("MinPrice") != 0.0)
            out += ", MinPrice=" + robloxValueToString(Value{number("MinPrice")});
        if (number("MaxPrice") != 2147483647.0)
            out += ", MaxPrice=" + robloxValueToString(Value{number("MaxPrice")});
        out += ", CategoryFilter=" + item("CategoryFilter");
        out += ", SortType=" + item("SortType");
        out += ", SortAggregation=" + item("SortAggregation");
        out += ", SalesTypeFilter=" + item("SalesTypeFilter");
        out += ", CreatorName=" + text("CreatorName");
        out += ", Limit=" + robloxValueToString(Value{number("Limit")});
        if (number("CreatorId") != 0.0)
            out += ", CreatorId=" + robloxValueToString(Value{number("CreatorId")});
        out += ", CreatorType=" + item("CreatorType");
        out += ", BundleTypes=" + list("BundleTypes");
        out += ", AssetTypes=" + list("AssetTypes");
        out += ", IncludeOffSale=" + flag("IncludeOffSale");
        out += "}";
        lua_pushlstring(state, out.data(), out.size());
        return 1;
    }

    if (box->typeName == "Content")
    {
        // Braced and PREFIXED with the type name, unlike the curve keys.
        // Measured: "Content{SourceType=None}" and
        // "Content{SourceType=Uri, Uri=rbxassetid://123}". The Uri clause is
        // present only when there is one -- a None content prints the source
        // type alone rather than "Uri=nil".
        const Value* source = recordField(*box, "SourceType");
        const EnumValue* item = source ? std::get_if<EnumValue>(source) : nullptr;
        std::string text = "Content{SourceType=" + (item ? item->itemName : std::string("None"));
        if (const Value* uri = recordField(*box, "Uri"))
            if (const std::string* value = std::get_if<std::string>(uri))
                text += ", Uri=" + *value;
        text += "}";
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "SecurityCapabilities")
    {
        // The capability names, " | "-separated. An EMPTY set prints as the
        // empty string -- measured, length 0, not "none" and not the type name.
        // That empty string is what every Instance.Capabilities answers offline,
        // so it is the common case rather than an edge one.
        std::string text;
        for (const Value& entry : box->positional)
        {
            const std::string* name = std::get_if<std::string>(&entry);
            if (!name)
                continue;
            if (!text.empty())
                text += " | ";
            text += *name;
        }
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "FloatCurveKey" || box->typeName == "RotationCurveKey")
    {
        // Braced, comma separated, in CONSTRUCTOR order with the interpolation
        // FIRST -- not field order, and not the order the members read back in.
        // Measured 2026-08-30:
        //   FloatCurveKey.new(0, 5)          "{Cubic, 0, 5, nil, nil}"
        //   after .LeftTangent = 7           "{Cubic, 0, 5, 7, nil}"
        //   RotationCurveKey.new(0,CFrame)   "{Cubic, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0}"
        // The rotation key expands its CFrame into all twelve components, so
        // the two types differ only in how the Value slot is rendered. An unset
        // FloatCurveKey tangent really does print the word `nil`, which the
        // shared formatter already produces for a monostate.
        const auto render = [&](const char* name) {
            const Value* value = recordField(*box, name);
            return value ? robloxValueToString(*value) : std::string("nil");
        };
        const Value* interpolation = recordField(*box, "Interpolation");
        const EnumValue* item = interpolation ? std::get_if<EnumValue>(interpolation) : nullptr;
        const std::string text = "{" + (item ? item->itemName : std::string())
            + ", " + render("Time")
            + ", " + render("Value")
            + ", " + render("LeftTangent")
            + ", " + render("RightTangent") + "}";
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "TweenInfo")
    {
        // Field-by-field, space separated, booleans Capitalised and the two enums
        // as their bare item NAMES. Measured, RBX_121:
        //   "Time:1 DelayTime:0 RepeatCount:0 Reverses:False
        //    EasingDirection:Out EasingStyle:Quad"
        // *** %g, SIX DIGITS -- NOT the %.9g the vector datatypes use. ***
        // Measured 2026-08-30 (FMT1) against a real client. The values are
        // stored as float32 either way; only the rendering differs:
        //     client   0.1 0.333333 0
        //     %.9g     0.100000001 0.333333343 0
        // The sequence family and TweenInfo print this way; Ray, Region3, Rect,
        // UDim and the rest print at %.9g, and a bare Vector3 wider still. Four
        // formatters, all measured, none derivable from the others.
        const auto number = [&](const char* name) {
            const Value* value = recordField(*box, name);
            const double* found = value ? std::get_if<double>(value) : nullptr;
            return formatShortComponent(found ? *found : 0.0);
        };
        const auto flag = [&](const char* name) {
            const Value* value = recordField(*box, name);
            const bool* found = value ? std::get_if<bool>(value) : nullptr;
            return std::string((found && *found) ? "True" : "False");
        };
        const auto item = [&](const char* name) {
            const Value* value = recordField(*box, name);
            const EnumValue* found = value ? std::get_if<EnumValue>(value) : nullptr;
            return found ? found->itemName : std::string();
        };
        const std::string text = "Time:" + number("Time")
            + " DelayTime:" + number("DelayTime")
            + " RepeatCount:" + number("RepeatCount")
            + " Reverses:" + flag("Reverses")
            + " EasingDirection:" + item("EasingDirection")
            + " EasingStyle:" + item("EasingStyle");
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "Path2DControlPoint")
    {
        // Roblox spells this one out member by member.
        std::string text = "Path2DControlPoint {";
        const char* separator = " ";
        for (const RecordField& field : box->fields)
        {
            text += separator;
            text += field.name;
            text += " = ";
            text += robloxValueToString(field.value);
            separator = ", ";
        }
        text += " }";
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    // *** THE SEQUENCE FORMS END WITH A TRAILING SPACE. *** Every keypoint emits
    // its fields each followed by a space, including the last, so the whole string
    // ends with one. Measured, RBX_116 -- and the probe pads only its LABEL, so
    // the trailing space is output rather than column padding.
    //
    //     NumberSequence.new(0.1, 0.9)   "0 0.1 0 1 0.9 0 "
    //     ColorSequence.new(red)         "0 1 0 0 0 1 1 0 0 0 "
    //
    // A NumberSequence keypoint is "Time Value Envelope"; a ColorSequence one is
    // "Time R G B Envelope", the colour expanded into its three channels.
    if (box->typeName == "NumberSequence" || box->typeName == "ColorSequence")
    {
        const bool colour = box->typeName == "ColorSequence";
        std::string text;
        for (const std::vector<RecordField>& keypoint : box->children)
        {
            const auto find = [&](std::string_view name) -> const Value* {
                for (const RecordField& entry : keypoint)
                    if (entry.name == name) return &entry.value;
                return nullptr;
            };
            // %g, six digits -- see the note on TweenInfo above.
            const auto number = [&](std::string_view name) {
                const Value* value = find(name);
                const double* found = value ? std::get_if<double>(value) : nullptr;
                text += formatShortComponent(found ? *found : 0.0);
                text += " ";
            };
            number("Time");
            if (colour)
            {
                const Value* value = find("Value");
                const Color3* channels = value ? std::get_if<Color3>(value) : nullptr;
                const Color3 rgb = channels ? *channels : Color3{};
                for (const double channel : {rgb.r, rgb.g, rgb.b})
                {
                    text += formatShortComponent(channel);
                    text += " ";
                }
            }
            else
            {
                number("Value");
            }
            // A ColorSequence keypoint carries no Envelope in this model and a
            // client always shows 0 for it, so it is emitted as that constant.
            number("Envelope");
        }
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "NumberSequenceKeypoint" || box->typeName == "ColorSequenceKeypoint")
    {
        // The same shape as one keypoint of the sequence above, trailing space
        // included: "0.5 0.75 0.125 " and "0.5 0 1 0 0 ".
        std::string text;
        const auto number = [&](std::string_view name) {
            const Value* value = recordField(*box, name);
            const double* found = value ? std::get_if<double>(value) : nullptr;
            // %g, six digits -- the same rule as the sequence that contains it.
            text += formatShortComponent(found ? *found : 0.0);
            text += " ";
        };
        number("Time");
        if (box->typeName == "ColorSequenceKeypoint")
        {
            const Value* value = recordField(*box, "Value");
            const Color3* channels = value ? std::get_if<Color3>(value) : nullptr;
            const Color3 rgb = channels ? *channels : Color3{};
            for (const double channel : {rgb.r, rgb.g, rgb.b})
            {
                text += formatShortComponent(channel);
                text += " ";
            }
        }
        else
        {
            number("Value");
        }
        number("Envelope");
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "PhysicalProperties")
    {
        // Comma separated, NO trailing space, and *** SIX values where this record
        // models five: *** measured "1.10000002, 0.300000012, 0.5, 1, 1, 1" for
        // PhysicalProperties.new(1.1, 0.3, 0.5).
        //
        // *** THE SIXTH IS AcousticAbsorption, AND IT IS NO LONGER A CONSTANT. ***
        // This note used to read "the sixth is 1 and this host has no member for
        // it ... one capture of the field name would settle it". It was captured
        // 2026-08-30 (probes ACOUSTIC1/ACOUSTIC2): the member exists, is readable,
        // and FOLLOWS THE MATERIAL -- Plastic 0.3, Ice 0.2, Rubber 0.5, Air 0.01,
        // ForceField 0 -- so emitting the constant 1 was wrong for all 45 material
        // overloads, not merely incomplete. The nine digits come from the shared
        // formatter; these fields hold float32s.
        // SIX fields, the last of them AcousticAbsorption -- named, not the
        // constant 1 this used to append. It follows the MATERIAL (Plastic 0.3,
        // Ice 0.2, Rubber 0.5, Air 0.01), so the constant was wrong for every
        // material overload. Measured 2026-08-30 (ACOUSTIC1/ACOUSTIC2).
        static constexpr const char* kFields[] = {
            "Density", "Friction", "Elasticity", "FrictionWeight",
            "ElasticityWeight", "AcousticAbsorption"};
        // The all-zero object -- what PhysicalProperties.new(<a number>) answers --
        // prints the word "default", not six zeroes. Measured 2026-08-30
        // (PHYSPROP1). No valid numeric call reaches all-zero because density
        // floors at 0.0001, so this cannot swallow a legitimate value.
        {
            bool allZero = true;
            for (const char* name : kFields)
            {
                const Value* value = recordField(*box, name);
                const double* found = value ? std::get_if<double>(value) : nullptr;
                if (!found || *found != 0.0) { allZero = false; break; }
            }
            if (allZero)
            {
                lua_pushliteral(state, "default");
                return 1;
            }
        }
        std::string text;
        for (const char* name : kFields)
        {
            const Value* value = recordField(*box, name);
            const double* found = value ? std::get_if<double>(value) : nullptr;
            if (!text.empty()) text += ", ";
            text += robloxValueToString(Value{found ? *found : 0.0});
        }
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    if (box->typeName == "Faces" || box->typeName == "Axes")
    {
        // These print their SET MEMBERS, not the type name: "Top", "X".
        //
        // *** Axes must be filtered to X/Y/Z. *** Axes.new(Enum.Axis.X) also sets
        // Left and Right -- correct, an axis spans two faces -- so printing every
        // true member would give "X, Left, Right" where a client says "X".
        //
        // *** THE ORDER IS Enum.NormalId ORDER, AND IT IS NOT THE ONE THAT WAS
        // HERE. *** This listed Top, Bottom, Left, Right, Back, Front; a client
        // prints Right, Top, Back, Left, Bottom, Front -- which is NormalId 0..5.
        // Measured 2026-08-31 (probe FACES1), and the order is CANONICAL, not
        // the construction order: Faces.new built forwards and backwards both
        // print the same thing, and Faces.new(Front, Top) prints "Top, Front".
        //
        // The separator was recorded here as UNMEASURED, with ", " assumed. It
        // is measured now and the assumption was right -- "Top, Front" and
        // "X, Z" -- so the note is replaced rather than left standing.
        static constexpr const char* kFaceNames[] = {
            "Right", "Top", "Back", "Left", "Bottom", "Front"};
        static constexpr const char* kAxisNames[] = {"X", "Y", "Z"};
        std::string text;
        const auto emit = [&](const char* name) {
            const Value* value = recordField(*box, name);
            const bool* flag = value ? std::get_if<bool>(value) : nullptr;
            if (flag && *flag)
            {
                if (!text.empty()) text += ", ";
                text += name;
            }
        };
        if (box->typeName == "Axes")
            for (const char* name : kAxisNames) emit(name);
        else
            for (const char* name : kFaceNames) emit(name);
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }
    // The rest print as their type name, which is what Roblox does for
    // datatypes that do not define their own conversion.
    lua_pushlstring(state, box->typeName.data(), box->typeName.size());
    return 1;
}

namespace
{
// The int16 vectors are the only records that do arithmetic. Every component of
// every result wraps exactly as the constructor does -- Roblox holds them as
// 16-bit integers throughout -- so Vector2int16.new(32767, 0) plus (1, 0) is
// (-32768, 0), and a fractional factor truncates toward zero before wrapping.
bool isInt16Vector(const RecordBox* box)
{
    return box && (box->typeName == "Vector2int16" || box->typeName == "Vector3int16");
}

} // namespace

int Environment::Impl::int16Arithmetic(lua_State* state, char op)
{
    RecordBox* left = testRecordBox(state, 1);
    RecordBox* right = testRecordBox(state, 2);
    const bool leftIsVector = isInt16Vector(left);
    const bool rightIsVector = isInt16Vector(right);
    if (!leftIsVector && !rightIsVector)
        return raiseLuaError(state, "attempt to perform arithmetic on Roblox datatypes");

    // A scalar is allowed on either side of a product and on the right of a
    // quotient, which is what a client accepts.
    const bool leftNumber = lua_isnumber(state, 1) != 0 && !left;
    const bool rightNumber = lua_isnumber(state, 2) != 0 && !right;
    const RecordBox* vector = leftIsVector ? left : right;
    const std::string& typeName = vector->typeName;
    const bool three = typeName == "Vector3int16";

    if (leftIsVector && rightIsVector && left->typeName != right->typeName)
        return raiseLuaError(state, "attempt to combine %s with %s",
                             left->typeName.c_str(), right->typeName.c_str());
    if (!leftIsVector || !rightIsVector)
    {
        if (!(leftNumber || rightNumber))
            return raiseLuaError(state, "attempt to perform arithmetic on %s", typeName.c_str());
        if (op == '+' || op == '-')
            return raiseLuaError(state, "attempt to perform arithmetic on %s and number",
                                 typeName.c_str());
        if (op == '/' && leftNumber)
            return raiseLuaError(state, "attempt to perform arithmetic on number and %s",
                                 typeName.c_str());
    }

    const auto component = [&](const RecordBox* box, const char* name) {
        const Value* value = recordField(*box, name);
        const double* number = value ? std::get_if<double>(value) : nullptr;
        return number ? *number : 0.0;
    };
    const double factor = leftNumber ? lua_tonumber(state, 1)
                        : (rightNumber ? lua_tonumber(state, 2) : 0.0);
    const auto apply = [&](const char* name) {
        const double a = component(vector, name);
        const double b = (leftIsVector && rightIsVector)
            ? component(leftIsVector ? right : left, name) : factor;
        // With a scalar on the left of a product the operands commute; every
        // other form has the vector first.
        switch (op)
        {
        case '+': return wrapToInt16(a + b);
        case '-': return wrapToInt16(leftIsVector ? a - b : b - a);
        case '*': return wrapToInt16(a * b);
        default:  return wrapToInt16(b != 0.0 ? a / b : 0.0);
        }
    };

    Impl* owner = static_cast<Impl*>(vector->owner);
    if (three)
        owner->pushRecord(state, typeName,
            {{"X", apply("X")}, {"Y", apply("Y")}, {"Z", apply("Z")}});
    else
        owner->pushRecord(state, typeName, {{"X", apply("X")}, {"Y", apply("Y")}});
    return 1;
}

int Environment::Impl::lRecordAdd(lua_State* state) { return int16Arithmetic(state, '+'); }
int Environment::Impl::lRecordSubtract(lua_State* state) { return int16Arithmetic(state, '-'); }
int Environment::Impl::lRecordMultiply(lua_State* state) { return int16Arithmetic(state, '*'); }
int Environment::Impl::lRecordDivide(lua_State* state) { return int16Arithmetic(state, '/'); }

int Environment::Impl::lRecordUnaryMinus(lua_State* state)
{
    RecordBox* box = testRecordBox(state, 1);
    if (!isInt16Vector(box))
        return raiseLuaError(state, "attempt to perform arithmetic on a Roblox datatype");
    const auto component = [&](const char* name) {
        const Value* value = recordField(*box, name);
        const double* number = value ? std::get_if<double>(value) : nullptr;
        return wrapToInt16(-(number ? *number : 0.0));
    };
    Impl* owner = static_cast<Impl*>(box->owner);
    if (box->typeName == "Vector3int16")
        owner->pushRecord(state, box->typeName,
            {{"X", component("X")}, {"Y", component("Y")}, {"Z", component("Z")}});
    else
        owner->pushRecord(state, box->typeName,
            {{"X", component("X")}, {"Y", component("Y")}});
    return 1;
}

int Environment::Impl::lRecordEqual(lua_State* state)
{
    RecordBox* left = testRecordBox(state, 1);
    RecordBox* right = testRecordBox(state, 2);
    bool equal = left && right && left->typeName == right->typeName &&
        left->fields.size() == right->fields.size() &&
        left->positional.size() == right->positional.size();
    if (equal)
        for (std::size_t index = 0; index < left->fields.size(); ++index)
            if (left->fields[index].name != right->fields[index].name ||
                robloxValueToString(left->fields[index].value) != robloxValueToString(right->fields[index].value))
            {
                equal = false;
                break;
            }
    if (equal)
        for (std::size_t index = 0; index < left->positional.size(); ++index)
            if (robloxValueToString(left->positional[index]) != robloxValueToString(right->positional[index]))
            {
                equal = false;
                break;
            }
    lua_pushboolean(state, equal);
    return 1;
}

// The key of an Enum index, as a client reads it.
//
// A string or a number is stringified into the message; ANYTHING ELSE takes a
// different path entirely, with a position prefix and WITHOUT naming the
// function -- which luaL_checkstring cannot produce, since it always names one.
std::string enumIndexKey(lua_State* state, int index)
{
    if (lua_type(state, index) == LUA_TSTRING || lua_type(state, index) == LUA_TNUMBER)
        return lua_tostring(state, index);
    luaL_error(state, "invalid argument #%d (string expected, got %s)",
               index, luaL_typename(state, index));
    return {};
}

// Every unknown index, at every level, reports the same way: the key, then the
// FULL DOTTED PATH of the thing being indexed, quoted, and no position prefix.
//
// The path is NOT tostring(). tostring(Enum.Material) is "Material" -- the bare
// name -- while this message says "Enum.Material". They coincide at the outer
// and inner levels and differ in the middle, so an implementation that formats
// from tostring passes two of the three tests and fails the one between them.
[[noreturn]] void raiseEnumMemberError(lua_State* state, const std::string& key,
                                       const std::string& path)
{
    raiseBareLuaError(state, key + " is not a valid member of \"" + path + "\"");
}

int Environment::Impl::lEnumRootIndex(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const std::string enumName = enumIndexKey(state, 2);

    // Enums:GetEnums() is a method on the root, not an enum type named
    // "GetEnums". Without this the generic path handed back a proxy and calling
    // it failed with "attempt to call a Enum value".
    if (enumName == "GetEnums")
    {
        lua_pushlightuserdata(state, owner);
        lua_pushcclosure(state, &lEnumsGetEnums, "GetEnums", 1);
        return 1;
    }

    // An unknown name RAISES. It used to manufacture an enum type for any
    // string at all, so Enum.IsA, Enum.__index and Enum.Nonexistent each handed
    // back a live object -- and a sample that probes for a method, gets one, and
    // calls it dies on "attempt to call a Enum value" instead of taking the
    // failure branch it was written for.
    //
    // The text is NOT measured. Raising is: a client cannot be handing back an
    // object for every name, or the probe would not be written this way. If a
    // capture says otherwise the wording is one line to change.
    {
        const std::vector<std::string>& known = robloxenums::names();
        if (std::find(known.begin(), known.end(), enumName) == known.end())
            raiseEnumMemberError(state, enumName, "Enum");
    }

    pushEnumType(state, owner, enumName);
    return 1;
}

// Pushes the enum type `enumName` (a known name) -- the one cached object, so
// `item.EnumType == Enum.Material` holds. Plain C++ and a raw registry read,
// no Lua-level call: EnumItem.EnumType comes here directly rather than
// through `Enum.<name>`, because that nested __index cost a call frame a
// client does not spend. Measured 2026-10-18 (probe LPHEDGE1): a client reads
// EnumType one frame deeper than this host could, and Luraph v15.1 (390e) runs
// its environment battery two frames from the 20,000-frame limit -- the read
// overflowed here, the battery's key update never happened, and the payload
// key came out wrong.
void Environment::Impl::pushEnumType(lua_State* state, Impl* owner, const std::string& enumName)
{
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
    // The cached proxy is userdata, so this cannot test for a table: doing so
    // missed every time and handed out a fresh object per lookup, which broke
    // `item.EnumType == Enum.Material` identity.
    if (!lua_isnil(state, -1))
    {
        lua_remove(state, -2); // the cache
        return;
    }
    lua_pop(state, 1);

    // An enum type is userdata on Roblox, not a table: `type` answers
    // "userdata", `typeof` answers "Enum" -- not the enum's own name -- and
    // tostring answers "Enum.<name>". As a bare table it answered "table" to
    // both and printed a heap address, which differs on every run.
    lua_newuserdata(state, 1);
    lua_newtable(state);
    lua_pushlightuserdata(state, owner);
    lua_pushlstring(state, enumName.data(), enumName.size());
    lua_pushcclosure(state, &lEnumTypeIndex, "__index", 2);
    lua_setfield(state, -2, "__index");
    // A write names the TYPE ("Enum"), not the path -- see the note on the
    // Enums root above. Measured: Enum.Axis.X = 1 answers
    // "X is not a valid member of Enum".
    lua_pushliteral(state, "Enum");
    lua_pushcclosure(state, [](lua_State* L) -> int {
        // A non-string key is refused with the bare argument error, not printed
        // as the literal "?". Measured RAWIDX1.
        const std::string keyStorage = checkMemberKey(L, 2, true);
        const char* typeName = lua_tostring(L, lua_upvalueindex(1));
        return raiseLuaError(L, "%s is not a valid member of %s",
            keyStorage.c_str(), typeName ? typeName : "?");
    }, "__newindex", 1);
    lua_setfield(state, -2, "__newindex");
    lua_pushliteral(state, "Enum");
    lua_setfield(state, -2, "__type");
    lua_pushlstring(state, enumName.data(), enumName.size());
    lua_pushcclosure(state, &lEnumTypeToString, "__tostring", 1);
    lua_setfield(state, -2, "__tostring");
    lua_pushliteral(state, "The metatable is locked");
    lua_setfield(state, -2, "__metatable");
    lua_setmetatable(state, -2);

    lua_pushvalue(state, -1);
    lua_setfield(state, -3, enumName.c_str());
    lua_remove(state, -2); // the cache
}

int Environment::Impl::lEnumItemIsA(lua_State* state)
{
    const std::string enumName = lua_tostring(state, lua_upvalueindex(1));
    // *** THE RECEIVER IS CHECKED FIRST, AND USED NOT TO BE. *** The comment
    // that stood here noted that a dot call puts the name in argument 1 and
    // then went straight to argument 2 anyway, so both dot forms reported the
    // wrong argument entirely:
    //
    //     ei.IsA()            was  missing argument #2 to 'IsA' (string expected)
    //                       client  missing argument #1 to 'IsA' (EnumItem expected)
    //     ei.IsA('Material')  was  missing argument #2 to 'IsA' (string expected)
    //                       client  invalid argument #1 to 'IsA' (EnumItem expected, got string)
    //
    // Same shape as the RBX_30 FromName defect: the receiver slot was never
    // read, so a call that got the receiver wrong was diagnosed as a call that
    // got the ARGUMENT wrong. The sample reads these strings.
    if (!testBox<ValueBox>(state, 1, valueMetatableName("EnumItem")))
        raiseLuaTypeError(state, 1, "EnumItem");
    const char* wanted = luaL_checkstring(state, 2);
    lua_pushboolean(state, wanted && enumName == wanted ? 1 : 0);
    return 1;
}

// Enum.<type>:FromName(name) and :FromValue(number).
//
// A GENUINE MISS -- right type, no such member -- answers nil, and FromValue
// TRUNCATES a non-integer into a hit: FromValue(256.5) finds value 256. Both
// measured against a client (RBX_30); the truncation looks like a bug and is
// not one.
//
// ARITY AND TYPE ERRORS RAISE. They used to answer nil like a miss, which is
// the worst shape this could take for a sample that harvests errors:
//     a client   pcall(FromName, self)  ->  false, "missing argument #2 ..."
//     this host  pcall(FromName, self)  ->  true, nil
// The pcall SUCCEEDED here and FAILED there, so a caller keyed on ok/err took
// the opposite branch and got no string to harvest. That is a control-flow
// inversion, not a wrong message.
int Environment::Impl::lEnumFromLookup(lua_State* state)
{
    Impl* owner = upvalueOwner(state, 1);
    const std::string enumName = lua_tostring(state, lua_upvalueindex(2));
    const bool byValue = lua_toboolean(state, lua_upvalueindex(3)) != 0;
    const char* function = byValue ? "FromValue" : "FromName";
    const int top = lua_gettop(state);

    // #1 is the receiver. Dot-calling shifts every argument down, so what the
    // caller meant as the key lands here and is reported as a bad receiver
    // rather than silently vanishing -- which is what produced the old
    // Enum.Material.FromName('Plastic') -> nil: the key was read from #2, and
    // on a dot call #2 is empty.
    if (top < 1)
        raiseEnumLookupArgError(state, true, 1, function, "Enum");
    if (std::strcmp(luaL_typename(state, 1), "Enum") != 0)
        raiseEnumLookupArgError(state, false, 1, function, "Enum");

    // #2 is the value. Tested with lua_type, NOT lua_isstring/lua_isnumber:
    // those honour Lua's number<->string coercion, and a client does not.
    // FromName(42) raises "string expected, got number" there, which
    // lua_isstring would have accepted.
    const char* expected = byValue ? "number" : "string";
    const int wanted = byValue ? LUA_TNUMBER : LUA_TSTRING;
    if (top < 2)
        raiseEnumLookupArgError(state, true, 2, function, expected);
    if (lua_type(state, 2) != wanted)
        raiseEnumLookupArgError(state, false, 2, function, expected);

    const std::vector<robloxenums::EnumMember>* members = robloxenums::members(enumName);
    if (!members)
    {
        lua_pushnil(state);
        return 1;
    }
    for (const robloxenums::EnumMember& member : *members)
    {
        const bool hit = byValue
            ? member.value == static_cast<std::int64_t>(lua_tonumber(state, 2))
            : member.name == std::string(lua_tostring(state, 2));
        if (hit)
        {
            owner->pushValue(state, EnumValue{enumName, member.name, member.value});
            return 1;
        }
    }

    // FromName resolves the same hidden aliases direct access does -- a client
    // answers Enum.KeyCode.None for FromName("Unknown") rather than nil. Only
    // FromName: an alias is a second NAME for one item, not a second value, so
    // FromValue has nothing extra to match.
    if (!byValue)
        if (const std::string* canonical =
                robloxenums::alias(enumName, lua_tostring(state, 2)))
            for (const robloxenums::EnumMember& member : *members)
                if (member.name == *canonical)
                {
                    owner->pushValue(state,
                        EnumValue{enumName, member.name, member.value});
                    return 1;
                }

    lua_pushnil(state);
    return 1;
}

int Environment::Impl::lEnumTypeIndex(lua_State* state)
{
    Impl* owner = upvalueOwner(state, 1);
    const std::string enumName = lua_tostring(state, lua_upvalueindex(2));
    const std::string itemName = enumIndexKey(state, 2);
    if (itemName == "GetEnumItems")
    {
        lua_pushvalue(state, lua_upvalueindex(1));
        lua_pushvalue(state, lua_upvalueindex(2));
        lua_pushcclosure(state, &lEnumGetItems, "GetEnumItems", 2);
        return 1;
    }
    // FromName and FromValue are the other two methods an enum type carries.
    // They were missing, so with the unknown-name raise now in place a sample
    // asking for either got "FromName is not a valid EnumItem" -- which is a
    // worse failure than the fabrication it replaced, because the member is
    // real. Both answer nil rather than raising when nothing matches, which is
    // what makes them usable as lookups.
    if (itemName == "FromName" || itemName == "FromValue")
    {
        lua_pushvalue(state, lua_upvalueindex(1));
        lua_pushvalue(state, lua_upvalueindex(2));
        lua_pushboolean(state, itemName == "FromValue" ? 1 : 0);
        lua_pushcclosure(state, &lEnumFromLookup, owner->internName(itemName), 3);
        return 1;
    }
    // An unknown item RAISES, for the same reason the level above does. The
    // EnumItem level below already behaved this way; these two did not, and the
    // asymmetry is what a probe walks into.
    // A hidden legacy alias resolves to its canonical item before anything
    // else looks at the name, exactly as a client does: Enum.KeyCode.Unknown IS
    // Enum.KeyCode.None, value 0, and neither side lists "Unknown" in
    // GetEnumItems(). Resolving here rather than adding a member keeps the item
    // list and its ordering untouched.
    std::string resolvedItem = itemName;
    if (const std::string* canonical = robloxenums::alias(enumName, itemName))
        resolvedItem = *canonical;

    if (const std::vector<robloxenums::EnumMember>* members = robloxenums::members(enumName))
    {
        bool valid = false;
        for (const robloxenums::EnumMember& member : *members)
            if (member.name == resolvedItem)
            {
                valid = true;
                break;
            }
        if (!valid)
            raiseEnumMemberError(state, itemName, "Enum." + enumName);
    }

    // pushValue INTERNS EnumItems, and that is load-bearing rather than an
    // optimisation. This comment previously read "no write-back cache needed,
    // because EnumItem equality is by value" -- true of ==, and false of the
    // thing that matters: a table keyed by an EnumItem is looked up by RAW
    // IDENTITY, so a fresh box per lookup MISSED while every value-level check
    // still passed. That was the Luraph v15 root cause.
    //
    // Direct access looked stable before the fix only because -O2 folds
    // Enum.Axis.Z into a GETIMPORT whose result the closure caches; the
    // accessor routes below had no such cover and minted a new object per call.
    // All four routes reach pushValue, so interning there covers them at once.
    owner->pushValue(state,
        EnumValue{enumName, resolvedItem, enumNumericValue(enumName, resolvedItem)});
    return 1;
}

// Every enum type, in the order the generated table reports them. Each goes
// through the normal Enum.<name> path so the returned objects are the cached
// proxies -- identity with `Enum.Material` holds.
int Environment::Impl::lEnumsGetEnums(lua_State* state)
{
    // *** THIS SUCCEEDED WITHOUT ITS SELF, where a client refuses. *** The
    // receiver rides as an upvalue here, so a bare call still had everything
    // it needed and answered a table -- the direction that fools a probe
    // asking only "did it work". Measured, RBX_121.
    if (lua_gettop(state) == 0)
        raiseEnumLookupArgError(state, true, 1, "GetEnums", "Enums");
    const std::vector<std::string>& all = robloxenums::names();
    lua_createtable(state, static_cast<int>(all.size()), 0);
    const int result = lua_gettop(state);
    int index = 1;
    for (const std::string& name : all)
    {
        lua_getglobal(state, "Enum");
        lua_getfield(state, -1, name.c_str());
        lua_remove(state, -2);
        lua_rawseti(state, result, index++);
    }
    return 1;
}

int Environment::Impl::lEnumTypeToString(lua_State* state)
{
    // The BARE name, not the dotted path: a client answers "Material" for
    // tostring(Enum.Material), while an EnumItem answers the full
    // "Enum.Material.Plastic" and the root answers "Enums". Only the middle
    // level is bare, which is why it reads like an inconsistency and is not one.
    const char* enumName = lua_tostring(state, lua_upvalueindex(1));
    lua_pushstring(state, enumName ? enumName : "");
    return 1;
}

int Environment::Impl::lEnumsToString(lua_State* state)
{
    lua_pushliteral(state, "Enums");
    return 1;
}

int Environment::Impl::lEnumGetItems(lua_State* state)
{
    // *** THIS SUCCEEDED WITHOUT ITS SELF, where a client refuses. *** The
    // receiver rides as an upvalue here, so a bare call still had everything
    // it needed and answered a table -- the direction that fools a probe
    // asking only "did it work". Measured, RBX_121.
    if (lua_gettop(state) == 0)
        raiseEnumLookupArgError(state, true, 1, "GetEnumItems", "Enum");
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
        // Roblox's wording, including the trailing period.
        return raiseLuaError(state, "Attempted to call require with invalid argument(s).");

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

// The RobloxGlobals surface that is not tied to the DataModel: singletons
// returned by a call, plus version/printidentity/ypcall. Each singleton is
// created once and returned by identity, the way Roblox hands back the same
// object every time.
// *** THE SETTINGS TREE IS NAMED FOR DISPLAY, NOT AFTER ITS CLASSES. ***
// tostring(service) answers the instance NAME, and for everything under game
// that is the class name -- checked, all of them (probe SVCNAME1). The settings
// tree is the exception, and this host named every singleton after its class:
//
//     settings()                    was GlobalSettings   is "Global Settings"
//     UserSettings()                was UserSettings     is "GlobalBasicSettings"
//     settings():GetService(...)
//         NetworkSettings           was NetworkSettings  is "Network"
//         TaskScheduler             was TaskScheduler    is "Task Scheduler"
//         GameSettings              was GameSettings     is "Game Options"
//         DebugSettings             was DebugSettings    is "Diagnostics"
//         RenderSettings            was RenderSettings   is "Rendering"
//         LuaSettings               was LuaSettings      is "Lua"
//         PhysicsSettings           was PhysicsSettings  is "Physics"
//     UserSettings():GetService(...)
//         UserGameSettings          was UserGameSettings is "GameSettings"
//
// Note UserGameSettings answers "GameSettings" while the OTHER GameSettings
// answers "Game Options" -- two different objects whose names cross over, which
// is exactly the sort of thing that has to be captured rather than derived.
[[nodiscard]] inline std::string_view settingsDisplayName(std::string_view className) noexcept
{
    if (className == "GlobalSettings") return "Global Settings";
    if (className == "UserSettings") return "GlobalBasicSettings";
    if (className == "UserGameSettings") return "GameSettings";
    if (className == "GameSettings") return "Game Options";
    if (className == "NetworkSettings") return "Network";
    if (className == "TaskScheduler") return "Task Scheduler";
    if (className == "DebugSettings") return "Diagnostics";
    if (className == "RenderSettings") return "Rendering";
    if (className == "LuaSettings") return "Lua";
    if (className == "PhysicsSettings") return "Physics";
    return {};
}

// *** THESE ARE PLUGIN-GATED ON A REAL CLIENT, AND THIS DOES NOT MODEL IT. ***
// Captured from a LocalScript in Play mode (bridge probe SWEEP2, 2026-10-05):
//     settings()         -> The current thread cannot call 'settings' (lacking capability Plugin)
//     DebuggerManager()  -> The current thread cannot call 'DebuggerManager' (lacking capability Plugin)
//     PluginManager()    -> The current thread cannot call 'PluginManager' (lacking capability Plugin)
//     stats(), UserSettings() -> Instance, both fine
// The message names the GLOBAL, not the class, so GlobalSettings reports as
// 'settings'.
//
// Raising here was tried and REVERTED, because the capability is contextual and
// there is no capability model to hang it on. tests/service_names_runtime.cmake
// and tests/captured_defaults_runtime.cmake reach NetworkSettings and
// TaskScheduler THROUGH settings(), and their expectations were themselves
// captured from Studio's PLUGIN context (probe SVCNAME1), where settings() does
// answer. So both captures are right for their own context, and refusing
// unconditionally would be wrong for the plugin one while costing 11 real
// captured-default checks. It also buys nothing for the Luraph corpus: samples
// 148/150 never call any of the three (their error count is unchanged either
// way). Deciding this needs a thread-capability/identity model -- an owner
// call, not a local fix.
int Environment::Impl::lSingletonGlobal(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const char* className = lua_tostring(state, lua_upvalueindex(2));
    if (!owner || !className)
    {
        lua_pushnil(state);
        return 1;
    }
    auto found = owner->singletons.find(className);
    if (found == owner->singletons.end())
    {
        found = owner->singletons.emplace(className,
            owner->model.createInstance(className)).first;
        if (found->second)
        {
            const std::string_view display = settingsDisplayName(className);
            found->second->setName(display.empty() ? std::string(className)
                                                   : std::string(display));
        }
    }
    owner->pushInstance(state, found->second);
    return 1;
}

int Environment::Impl::lVersion(lua_State* state)
{
    // Roblox reports the client version as four dotted components.
    // The version a client reports. Any script can read this and compare, which
    // makes a stale one the cheapest tell in the set.
    lua_pushliteral(state, "0.735.0.7351131");
    return 1;
}

int Environment::Impl::lPrintIdentity(lua_State* state)
{
    const char* prefix = luaL_optstring(state, 1, "Current identity is");
    Impl* owner = upvalueOwner(state);
    const int identity = owner ? owner->threadIdentity : 2;
    lua_getglobal(state, "print");
    lua_pushfstring(state, "%s %d", prefix, identity);
    lua_call(state, 1, 0);
    return 0;
}

// debug.profilebegin(label) / debug.profileend(). Roblox records a
// micro-profiler scope; there is no profiler here, so the pair validates its
// arguments and does nothing else. Being absent was itself a difference.
// The memory-category pair. Roblox tags allocations for the micro-profiler;
// there is no allocator tagging here, so the tag is remembered and reported
// back, which is what a script can observe.
int Environment::Impl::lGetMemoryCategory(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    const std::string& tag = owner ? owner->memoryCategory : std::string();
    lua_pushlstring(state, tag.data(), tag.size());
    return 1;
}

int Environment::Impl::lSetMemoryCategory(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    std::size_t length = 0;
    const char* tag = luaL_checklstring(state, 1, &length);
    std::string previous = owner ? owner->memoryCategory : std::string();
    if (owner)
        owner->memoryCategory.assign(tag, length);
    lua_pushlstring(state, previous.data(), previous.size());
    return 1;
}

int Environment::Impl::lResetMemoryCategory(lua_State* state)
{
    if (Impl* owner = upvalueOwner(state))
        owner->memoryCategory.clear();
    return 0;
}

// Roblox prints native code sizes to the output. Nothing is natively compiled
// here, so this reports nothing rather than pretending.
int Environment::Impl::lDumpCodeSize(lua_State* state)
{
    // *** A GATE THAT DOES NOT GATE IS THE DANGEROUS DIRECTION. *** This used
    // to return nothing and SUCCEED, where a client refuses -- so a loader
    // asking "did the call work" read the opposite answer. Measured, RBX_121.
    // The trailing full stop is a client's, not a typo.
    return raiseLuaError(state, "dumpcodesize can only be called from CommandBar");
}

// The four remaining Roblox debug diagnostics. They exist so that enumerating
// `debug`, and testing for them, matches a live client; what a client returns
// from them has not been harvested, so they report nothing.
int Environment::Impl::lDumpHeap(lua_State* state)
{
    // *** A GATE THAT DOES NOT GATE IS THE DANGEROUS DIRECTION. *** This used
    // to return nothing and SUCCEED, where a client refuses -- so a loader
    // asking "did the call work" read the opposite answer. Measured, RBX_121.
    // The trailing full stop is a client's, not a typo.
    return raiseLuaError(state, "debug.dumpheap is not enabled.");
}

int Environment::Impl::lLoadModule(lua_State* state)
{
    // *** A GATE THAT DOES NOT GATE IS THE DANGEROUS DIRECTION. *** This used
    // to return nothing and SUCCEED, where a client refuses -- so a loader
    // asking "did the call work" read the opposite answer. Measured, RBX_121.
    // The trailing full stop is a client's, not a typo.
    return raiseLuaError(state, "debug.loadmodule is not enabled.");
}

int Environment::Impl::lTraceRefs(lua_State* state)
{
    // *** A GATE THAT DOES NOT GATE IS THE DANGEROUS DIRECTION. *** This used
    // to return nothing and SUCCEED, where a client refuses -- so a loader
    // asking "did the call work" read the opposite answer. Measured, RBX_121.
    // The trailing full stop is a client's, not a typo.
    return raiseLuaError(state, "debug.tracerefs is not enabled.");
}

int Environment::Impl::lDumpRefs(lua_State* state)
{
    // *** A GATE THAT DOES NOT GATE IS THE DANGEROUS DIRECTION. *** This used
    // to return nothing and SUCCEED, where a client refuses -- so a loader
    // asking "did the call work" read the opposite answer. Measured, RBX_121.
    // The trailing full stop is a client's, not a typo.
    return raiseLuaError(state, "debug.dumprefs is not enabled.");
}

int Environment::Impl::lProfileBegin(lua_State* state)
{
    // A bespoke sentence, and it ends by saying what it did NOT do. Measured,
    // RBX_121; this used to give the generic luaL wording.
    if (lua_type(state, 1) != LUA_TSTRING)
        raiseBareLuaError(state, "debug.profilebegin(string) parameter must be string, "
            "got an unexpected type. Not opening profile block.");
    return 0;
}

int Environment::Impl::lProfileEnd(lua_State* state)
{
    return 0;
}

int Environment::Impl::lLoadString(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    // On Roblox loadstring exists everywhere but only runs on the server; a
    // LocalScript calling it gets this. Executors lift the restriction.
    if (owner && owner->config.clientContext && !owner->config.executor)
        raiseBareLuaError(state, "loadstring() is not available");
    std::size_t length = 0;
    const char* source = luaL_checklstring(state, 1, &length);
    // Roblox names the chunk after the source itself, which Luau renders as
    // [string "..."]. Passing "=loadstring" instead produced a bare
    // "loadstring:1:" prefix -- a visible difference from Roblox in the error
    // text of every failed loadstring, and in tracebacks from chunks that load.
    const std::string chunkName = lua_isnoneornil(state, 2)
        ? std::string(source, length)
        : std::string(luaL_checkstring(state, 2));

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

int Environment::Impl::lGetHui(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    owner->pushInstance(state, owner->model.getService("CoreGui"));
    return 1;
}

// A random uppercase-hex string of `nbytes` bytes. Seeded from the OS once, so
// it is stable within a run but different every execution -- what an executor's
// gethwid()/session id looks like to a license server.
static std::string cliRandomHexUpper(int nbytes)
{
    static std::mt19937_64 rng{std::random_device{}()};
    static const char digits[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(static_cast<std::size_t>(nbytes) * 2);
    for (int i = 0; i < nbytes * 2; ++i)
        out.push_back(digits[rng() & 0xF]);
    return out;
}

// A random lowercase 8-4-4-4-12 GUID, same rationale, for JobId.
static std::string cliRandomGuid()
{
    static std::mt19937_64 rng{std::random_device{}()};
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (int seg : {8, 4, 4, 4, 12})
    {
        if (!out.empty()) out.push_back('-');
        for (int i = 0; i < seg; ++i) out.push_back(digits[rng() & 0xF]);
    }
    return out;
}

int Environment::Impl::lGetHwid(lua_State* state)
{
    // Commercial protectors read gethwid() and send it to their license server.
    // A per-run random 64-hex-char id (SHA-256 length, the common executor
    // shape) is stable within the run so repeated reads/compares agree, but is
    // not a fixed tell. Registered only under --executor, so it is reachable
    // both directly and through getgenv().
    static const std::string hwid = cliRandomHexUpper(32);
    lua_pushlstring(state, hwid.data(), hwid.size());
    return 1;
}

int Environment::Impl::lIdentifyExecutor(lua_State* state)
{
    // Obscura (and other commercial protectors) gate on the executor NAME --
    // an unrecognised one takes the "unknown environment" path, which for
    // Obscura v4 ends in `Detected and blocked by Obscura`. Reporting a name
    // those checks know keeps the payload on its normal path so it can be
    // observed, which is the whole point of this host.
    lua_pushliteral(state, "Potassium");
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

// *** xdebug.fire_signal: THE ENGINE FIRES A SIGNAL. *** (owner, 2026-10-14)
// Every connection runs on a thread of its own, started at once (fireSignal,
// as for any engine event), and threads parked in signal:Wait() wake: the
// handler's stack holds nothing of what fired it. The signal is any
// RBXScriptSignal -- instance.Event, button.Activated, a property's
// GetPropertyChangedSignal -- fired with exactly the arguments given.
std::string Environment::signalToFire(lua_State* state, int index)
{
    SignalBox* signal = testBox<SignalBox>(state, index, kSignalMeta);
    if (!signal || !signal->owner)
        return std::string("expected an RBXScriptSignal, got ") + luaL_typename(state, index);
    if (signal->instance.expired())
        return "the signal's instance is gone";
    return std::string();
}

int Environment::fireSignalNow(lua_State* state)
{
    const std::string error = signalToFire(state, 1);
    if (!error.empty())
        luaL_error(state, "xdebug.fire_signal: %s", error.c_str());
    SignalBox* signal = testBox<SignalBox>(state, 1, kSignalMeta);
    Impl* owner = static_cast<Impl*>(signal->owner);
    Impl::ActiveStateScope scope(owner, state);
    const int top = lua_gettop(state);
    owner->fireSignal(signal->instance.lock(), signal->name, [&](lua_State* callbackState) {
        lua_checkstack(callbackState, top + 1);
        for (int index = 2; index <= top; ++index)
        {
            lua_pushvalue(state, index);
            if (callbackState != state)
                lua_xmove(state, callbackState, 1);
        }
        return top - 1;
    });
    return 0;
}

bool Environment::fireSignalLater(lua_State* state, int index, std::function<void(lua_State*)> fire)
{
    SignalBox* signal = testBox<SignalBox>(state, index, kSignalMeta);
    Impl* owner = signal ? static_cast<Impl*>(signal->owner) : nullptr;
    if (!owner || !owner->scheduler || !owner->globalState)
        return false;
    owner->scheduler->scheduleHostCallback(owner->scheduler->clock(), [owner, fire = std::move(fire)] {
        fire(owner->globalState);
    });
    return true;
}

int Environment::setReadonlyProperty(lua_State* state)
{
    InstanceBox* box = testBox<InstanceBox>(state, 1, kInstanceMeta);
    if (!box || !box->value || !box->owner)
        luaL_error(state, "xdebug.set_readonly_property: expected an Instance, got %s", luaL_typename(state, 1));
    if (lua_type(state, 2) != LUA_TSTRING)
        luaL_error(state, "xdebug.set_readonly_property: the member is a string, not a %s", luaL_typename(state, 2));
    luaL_checkany(state, 3);
    Impl* owner = static_cast<Impl*>(box->owner);
    const std::shared_ptr<Instance> instance = box->value;
    std::size_t length = 0;
    const char* text = lua_tolstring(state, 2, &length);
    const std::string member(text, length);

    // The model, where it keeps the member, so the host's own code sees it
    // too; no Changed fires.
    ++owner->muteModelEvents;
    if (member == "Name" && lua_type(state, 3) == LUA_TSTRING)
    {
        instance->setName(lua_tostring(state, 3));
    }
    else if (member == "Parent" && (lua_isnil(state, 3) || testBox<InstanceBox>(state, 3, kInstanceMeta)))
    {
        std::string ignored;
        instance->setParent(lua_isnil(state, 3) ? nullptr : testBox<InstanceBox>(state, 3, kInstanceMeta)->value, ignored);
    }
    else if (instance->property(member) != nullptr)
    {
        Value stored;
        std::string ignored;
        if (owner->readValue(state, 3, stored, ignored))
            instance->setProperty(member, std::move(stored));
    }
    --owner->muteModelEvents;

    // What a script reads: this value, whatever the member answers otherwise.
    const std::string key = std::to_string(instance->id()) + ":" + member;
    Impl::PropertyOverride override;
    if (lua_isnil(state, 3))
        override.isNil = true;
    else
        override.ref = debuggerRef(state, 3);
    if (const auto found = owner->propertyOverrides.find(key); found != owner->propertyOverrides.end())
    {
        if (found->second.ref != LUA_NOREF)
            debuggerUnref(state, found->second.ref);
        found->second = override;
    }
    else
    {
        owner->propertyOverrides.emplace(key, override);
    }
    return 0;
}

// *** MEMBERS AND CLASSES THE HOST ADDS. *** (owner, 2026-10-14) So a setup
// gives instances a method or a property -- or makes a class of its own --
// without hooking __index or __namecall from Lua. See Impl::addedMethods.
namespace
{
// A class name a member may be added to: one Roblox has, "Instance" (every
// instance), or one xdebug.add_class made.
bool classExists(const std::unordered_set<std::string>& customClasses, const std::string& name)
{
    return DataModel::isKnownClass(name) || customluau::robloxclasses::isCreatable(name)
        || customluau::robloxclasses::isService(name) || customClasses.count(name) != 0;
}

std::string checkMemberName(lua_State* state, int index, const char* routine, const char* what)
{
    if (lua_type(state, index) != LUA_TSTRING)
        luaL_error(state, "%s: %s is a string, not a %s", routine, what, luaL_typename(state, index));
    std::size_t length = 0;
    const char* text = lua_tolstring(state, index, &length);
    if (length == 0)
        luaL_error(state, "%s: %s is empty", routine, what);
    return std::string(text, length);
}
} // namespace

// xdebug.add_method(method, classname, callback) -> true: instance:method(...)
// and instance.method on every instance that IsA `classname` ("Instance": all
// of them) call callback(instance, ...) and return what it returns. A method
// added to a more derived class wins on its instances. callback nil removes
// it -> whether there was one.
int Environment::addMethod(lua_State* state)
{
    const char* routine = "xdebug.add_method";
    Impl* owner = Impl::active;
    if (!owner)
        luaL_error(state, "%s: there is no Roblox environment in this run", routine);
    const std::string method = checkMemberName(state, 1, routine, "the method");
    const std::string className = checkMemberName(state, 2, routine, "the class name");
    if (!classExists(owner->customClasses, className))
        luaL_error(state, "%s: there is no class \"%s\"", routine, className.c_str());
    if (!lua_isnoneornil(state, 3) && !lua_isfunction(state, 3))
        luaL_error(state, "%s: the callback is a function, or nil to remove the method, not a %s", routine, luaL_typename(state, 3));
    DebuggerAllocationScope scope(state);
    auto& list = owner->addedMethods[method];
    const auto existing = std::find_if(list.begin(), list.end(), [&](const Impl::AddedMethod& m) { return m.className == className; });
    if (lua_isnoneornil(state, 3))
    {
        const bool had = existing != list.end();
        if (had)
        {
            debuggerUnref(state, existing->callbackRef);
            list.erase(existing);
        }
        if (list.empty())
            owner->addedMethods.erase(method);
        lua_pushboolean(state, had);
        return 1;
    }
    const int ref = debuggerRef(state, 3);
    if (existing != list.end())
    {
        debuggerUnref(state, existing->callbackRef);
        existing->callbackRef = ref;
    }
    else
    {
        list.push_back({className, ref});
    }
    lua_pushboolean(state, 1);
    return 1;
}

// xdebug.add_property(classname, index, value, readonly) -> true: every
// instance that IsA `classname` ("Instance": all of them) has the property
// `index`, reading `value` until a script assigns it. readonly = true: an
// assignment raises "Unable to assign property <index>. Property is read only",
// as a client's read-only property does. Writable: each instance keeps what is
// assigned to it, and an assignment of a new value fires Changed and
// GetPropertyChangedSignal(index). Adding it again to the same class replaces
// the default and readonly (what instances were assigned stays).
int Environment::addProperty(lua_State* state)
{
    const char* routine = "xdebug.add_property";
    Impl* owner = Impl::active;
    if (!owner)
        luaL_error(state, "%s: there is no Roblox environment in this run", routine);
    const std::string className = checkMemberName(state, 1, routine, "the class name");
    const std::string name = checkMemberName(state, 2, routine, "the property");
    if (!classExists(owner->customClasses, className))
        luaL_error(state, "%s: there is no class \"%s\"", routine, className.c_str());
    if (!lua_isnoneornil(state, 4) && !lua_isboolean(state, 4))
        luaL_error(state, "%s: readonly is true or false, not a %s", routine, luaL_typename(state, 4));
    DebuggerAllocationScope scope(state);
    Impl::AddedProperty property;
    property.className = className;
    property.readOnly = lua_toboolean(state, 4) != 0;
    if (lua_isnoneornil(state, 3))
        property.value.isNil = true;
    else
        property.value.ref = debuggerRef(state, 3);
    auto& list = owner->addedProperties[name];
    const auto existing = std::find_if(list.begin(), list.end(), [&](const Impl::AddedProperty& p) { return p.className == className; });
    if (existing != list.end())
    {
        debuggerUnref(state, existing->value.ref);
        *existing = property;
    }
    else
    {
        list.push_back(property);
    }
    lua_pushboolean(state, 1);
    return 1;
}

// xdebug.add_class(classname, properties, methods) -> true: a class of the
// host's. Instance.new(classname) makes one, as it does a creatable class; it
// IsA itself and Instance, so it has every Instance member -- Destroy, Clone,
// GetChildren, Name, Parent, Changed, ... -- plus its own: properties =
// { name = {value, readonly} } and methods = { name = function(self, ...) },
// exactly as add_property and add_method would add them to it.
int Environment::addClass(lua_State* state)
{
    const char* routine = "xdebug.add_class";
    Impl* owner = Impl::active;
    if (!owner)
        luaL_error(state, "%s: there is no Roblox environment in this run", routine);
    const std::string className = checkMemberName(state, 1, routine, "the class name");
    if (classExists(owner->customClasses, className))
        luaL_error(state, "%s: the class \"%s\" exists already", routine, className.c_str());
    for (const int index : {2, 3})
        if (!lua_isnoneornil(state, index) && !lua_istable(state, index))
            luaL_error(state, "%s: %s is a table, not a %s", routine, index == 2 ? "instance_properties" : "instance_methods",
                luaL_typename(state, index));
    // everything is checked before anything is added
    if (lua_istable(state, 2))
    {
        lua_pushnil(state);
        while (lua_next(state, 2))
        {
            if (lua_type(state, -2) != LUA_TSTRING)
                luaL_error(state, "%s: a property's name is a string, not a %s", routine, luaL_typename(state, -2));
            if (!lua_istable(state, -1))
                luaL_error(state, "%s: property \"%s\" is {value, readonly}, not a %s", routine, lua_tostring(state, -2), luaL_typename(state, -1));
            lua_rawgeti(state, -1, 2);
            if (!lua_isnil(state, -1) && !lua_isboolean(state, -1))
                luaL_error(state, "%s: property \"%s\"'s readonly is true or false, not a %s", routine, lua_tostring(state, -3),
                    luaL_typename(state, -1));
            lua_pop(state, 2);
        }
    }
    if (lua_istable(state, 3))
    {
        lua_pushnil(state);
        while (lua_next(state, 3))
        {
            if (lua_type(state, -2) != LUA_TSTRING)
                luaL_error(state, "%s: a method's name is a string, not a %s", routine, luaL_typename(state, -2));
            if (!lua_isfunction(state, -1))
                luaL_error(state, "%s: method \"%s\" is a function, not a %s", routine, lua_tostring(state, -2), luaL_typename(state, -1));
            lua_pop(state, 1);
        }
    }
    DebuggerAllocationScope scope(state);
    owner->customClasses.insert(className);
    if (lua_istable(state, 2))
    {
        lua_pushnil(state);
        while (lua_next(state, 2))
        {
            Impl::AddedProperty property;
            property.className = className;
            lua_rawgeti(state, -1, 1);
            if (lua_isnil(state, -1))
                property.value.isNil = true;
            else
                property.value.ref = debuggerRef(state, -1);
            lua_rawgeti(state, -2, 2);
            property.readOnly = lua_toboolean(state, -1) != 0;
            lua_pop(state, 2);
            owner->addedProperties[lua_tostring(state, -2)].push_back(property);
            lua_pop(state, 1);
        }
    }
    if (lua_istable(state, 3))
    {
        lua_pushnil(state);
        while (lua_next(state, 3))
        {
            owner->addedMethods[lua_tostring(state, -2)].push_back({className, debuggerRef(state, -1)});
            lua_pop(state, 1);
        }
    }
    lua_pushboolean(state, 1);
    return 1;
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

// Roblox exposes only the "count" option, which answers the total in KILOBYTES.
// Anything else is refused there; what it says for an unknown option has not
// been captured, so this uses the base Lua wording rather than inventing one.
//
// *** THE OPTION IS REQUIRED, NOT OPTIONAL. *** This used to be optstring with
// a "count" default, so `collectgarbage()` quietly SUCCEEDED here while a real
// client raises. Captured from a LocalScript in Play mode (bridge probe
// GLOBALS3, 2026-10-05):
//     collectgarbage()  ->  missing argument #1 to 'collectgarbage' (string expected)
// It matters beyond tidiness: the Luraph loaders fingerprint the environment by
// calling builtins with no arguments and digesting the exact error text, so a
// call that returns a number where the client raises is a silent divergence
// that never shows up in an error log -- the one shape an error-only trace
// cannot see.
int Environment::Impl::lCollectGarbage(lua_State* state)
{
    const char* option = luaL_checkstring(state, 1);
    if (std::string_view(option) != "count")
        raiseLuaError(state, "invalid option '%s'", option);
    lua_pushnumber(state, static_cast<double>(guestHeapBytes(state)) / 1024.0);
    return 1;
}

// The heap as the program's own allocations make it: everything except the
// debugger's memory category. Reading lua_gc's raw count made the heap ~50 KB
// larger at the first instruction whenever --debugger was attached, which
// collectgarbage("count") and gcinfo() reported to any script that asked.
std::size_t Environment::Impl::guestHeapBytes(lua_State* state)
{
    const std::size_t total = lua_totalbytes(state, -1);
    const std::size_t debugger = lua_totalbytes(state, kDebuggerMemoryCategory);
    return total > debugger ? total - debugger : 0;
}

// gcinfo() is Luau's builtin, and reads the same raw count; it answers whole
// kilobytes, as the builtin does.
int Environment::Impl::lGcInfo(lua_State* state)
{
    lua_pushinteger(state, static_cast<int>(guestHeapBytes(state) >> 10));
    return 1;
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

// Roblox exposes utf8.nfcnormalize/nfdnormalize. These used to return their
// input unchanged, and both names were bound to the same function, so they
// could not both be correct.
//
// This is full canonical normalisation: decompose, canonically order combining
// marks, and for NFC compose again. Hangul is arithmetic (UAX #15) and needs no
// data; everything else comes from the generated tables in UnicodeNormTable.hpp.
//
// The Hangul case is what first exposed the stub -- Luraph v15 fingerprints the
// host by feeding decomposed jamo through nfcnormalize, where a pass-through
// returns 78 bytes against Roblox's 27 -- but accented Latin was equally wrong:
// nfcnormalize("e" U+0301) returned its input instead of U+00E9.
namespace
{
constexpr char32_t kHangulSBase = 0xAC00;
constexpr char32_t kHangulLBase = 0x1100;
constexpr char32_t kHangulVBase = 0x1161;
constexpr char32_t kHangulTBase = 0x11A7;
constexpr int kHangulLCount = 19;
constexpr int kHangulVCount = 21;
constexpr int kHangulTCount = 28;
constexpr int kHangulNCount = kHangulVCount * kHangulTCount; // 588
constexpr int kHangulSCount = kHangulLCount * kHangulNCount; // 11172

void appendCodepoint(std::string& out, char32_t codepoint)
{
    if (codepoint < 0x80)
    {
        out.push_back(static_cast<char>(codepoint));
    }
    else if (codepoint < 0x800)
    {
        out.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
    else if (codepoint < 0x10000)
    {
        out.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
    else
    {
        out.push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
}

bool decodeCodepointAt(const char* text, std::size_t length, std::size_t& offset, char32_t& codepoint)
{
    if (offset >= length)
        return false;
    const unsigned char lead = static_cast<unsigned char>(text[offset]);
    int extra = 0;
    if (lead < 0x80) { codepoint = lead; extra = 0; }
    else if (lead < 0xC2) return false; // continuation byte, or an overlong lead
    else if (lead < 0xE0) { codepoint = lead & 0x1Fu; extra = 1; }
    else if (lead < 0xF0) { codepoint = lead & 0x0Fu; extra = 2; }
    else if (lead < 0xF5) { codepoint = lead & 0x07u; extra = 3; }
    else return false;

    if (offset + static_cast<std::size_t>(extra) >= length)
        return false;
    for (int index = 1; index <= extra; ++index)
    {
        const unsigned char continuation = static_cast<unsigned char>(text[offset + static_cast<std::size_t>(index)]);
        if ((continuation & 0xC0) != 0x80)
            return false;
        codepoint = (codepoint << 6) | (continuation & 0x3Fu);
    }
    offset += static_cast<std::size_t>(extra) + 1;
    return true;
}

// Expand one codepoint: Hangul by arithmetic, everything else from the
// generated canonical decomposition table (already fully recursive).
// *** A SINGLETON IS TREATED SPECIALLY IN BOTH DIRECTIONS, AND NOT THE WAY
// UNICODE SAYS. *** Measured 2026-09-03 against a real client through the
// Studio harness (probes NORM1/NORM2/NORM3, 17 rows, 10 of which this host got
// wrong):
//
//   nfdnormalize expands a singleton AND THEN WRITES A NUL CODEPOINT.
//       U+212B  -> 41 CC 8A 00        U+2126 -> CE A9 00
//       U+FA00  -> E5 88 87 00        U+037E -> 3B 00
//   It is positional and one per singleton, not a terminator:
//       "a" U+2126 "b"      -> 61 CE A9 00 62
//       U+2126 U+212B       -> CE A9 00 41 CC 8A 00
//   A NON-singleton gets none: U+00E9 -> 65 CC 81, Hangul U+AC01 -> nine bytes.
//   That is a length bug in their normaliser, but it is what a client returns,
//   and a v14.8 sample digests these answers -- so it is reproduced, not fixed.
//   `utf8.len` counts the NUL, and nfd(nfd(x)) keeps it: it is a real codepoint.
//
//   nfcnormalize does the opposite: it NEVER expands a singleton, so the
//   character passes through untouched and no NUL appears.
//       U+212B -> E2 84 AB (unchanged), where the Unicode answer is U+00C5.
//
// The table cannot answer "is this a singleton", because it stores the FULLY
// EXPANDED form -- U+212B is a singleton but expands to two codepoints, exactly
// like U+00E9, which is not one. unicodenorm::isSingleton is generated from the
// PRIMARY decomposition for this.
void appendDecomposed(std::vector<char32_t>& out, char32_t codepoint, bool compose)
{
    if (codepoint >= kHangulSBase && codepoint < kHangulSBase + kHangulSCount)
    {
        const int index = static_cast<int>(codepoint - kHangulSBase);
        out.push_back(kHangulLBase + static_cast<char32_t>(index / kHangulNCount));
        out.push_back(kHangulVBase + static_cast<char32_t>((index % kHangulNCount) / kHangulTCount));
        if (index % kHangulTCount != 0)
            out.push_back(kHangulTBase + static_cast<char32_t>(index % kHangulTCount));
        return;
    }
    const bool singleton = unicodenorm::isSingleton(codepoint);
    // NFC leaves a singleton alone entirely -- decomposing it here and letting
    // canonicalCompose rebuild would answer U+00C5 for U+212B, because a
    // singleton is a composition exclusion and never recomposes.
    if (singleton && compose)
    {
        out.push_back(codepoint);
        return;
    }
    const char32_t* data = nullptr;
    std::size_t length = 0;
    if (unicodenorm::decomposition(codepoint, data, length))
    {
        out.insert(out.end(), data, data + length);
        if (singleton)
            out.push_back(0);   // the client's NUL, one per expanded singleton
        return;
    }
    out.push_back(codepoint);
}

// Canonical ordering: a stable insertion sort of each run of combining marks by
// combining class. Starters have class 0 and so are never passed over.
//
// Insertion sort is quadratic in the length of a single mark run, which is what
// ICU and most implementations also use: real runs are a handful of marks, and
// Unicode's stream-safe format caps them at 30. A deliberately hostile run does
// grow -- 8,000 alternating-class marks take ~26 ms here -- but that is not a
// new exposure, since a guest that wants to burn CPU can simply loop, and the
// host already bounds runs with --run-seconds.
void canonicalOrder(std::vector<char32_t>& codepoints)
{
    for (std::size_t index = 1; index < codepoints.size(); ++index)
    {
        const std::uint8_t klass = unicodenorm::combiningClass(codepoints[index]);
        if (klass == 0)
            continue;
        std::size_t position = index;
        while (position > 0 && unicodenorm::combiningClass(codepoints[position - 1]) > klass)
        {
            std::swap(codepoints[position], codepoints[position - 1]);
            --position;
        }
    }
}

// Decode to codepoints and decompose. *** NO CANONICAL ORDERING. *** Unicode
// says a normaliser sorts each run of combining marks by combining class; a
// real client does not, in either direction (NORM1/NORM2):
//
//     "q" U+0307 U+0331   ->   unchanged, 71 CC 87 CC B1
//
// where the Unicode answer puts U+0331 (class 220) before U+0307 (class 230).
// canonicalOrder is kept below because canonicalCompose's blocking rule is
// written against it and reads clearer with it present, but it is deliberately
// not called -- reordering here made ten of the seventeen measured rows wrong.
bool decomposeToNfd(const std::string& input, std::vector<char32_t>& out, bool compose)
{
    std::size_t offset = 0;
    char32_t codepoint = 0;
    while (offset < input.size())
    {
        if (!decodeCodepointAt(input.data(), input.size(), offset, codepoint))
            return false;
        appendDecomposed(out, codepoint, compose);
    }
    return true;
}

// One composition step, Hangul included. L+V and LV+T are arithmetic; the rest
// comes from the table, which omits exclusions and singletons so they answer 0.
char32_t composeOne(char32_t first, char32_t second)
{
    if (first >= kHangulLBase && first < kHangulLBase + kHangulLCount &&
        second >= kHangulVBase && second < kHangulVBase + kHangulVCount)
    {
        return kHangulSBase +
            ((first - kHangulLBase) * kHangulVCount + (second - kHangulVBase)) *
                static_cast<char32_t>(kHangulTCount);
    }
    if (first >= kHangulSBase && first < kHangulSBase + kHangulSCount &&
        (first - kHangulSBase) % static_cast<char32_t>(kHangulTCount) == 0 &&
        second > kHangulTBase && second < kHangulTBase + kHangulTCount)
    {
        return first + (second - kHangulTBase);
    }
    return unicodenorm::composePair(first, second);
}

// Canonical composition over an NFD sequence. A mark is blocked from its
// starter when something between them has an equal or higher combining class.
void canonicalCompose(std::vector<char32_t>& codepoints)
{
    std::vector<char32_t> out;
    out.reserve(codepoints.size());
    std::size_t starter = static_cast<std::size_t>(-1);
    std::uint8_t previousClass = 0;
    for (const char32_t codepoint : codepoints)
    {
        const std::uint8_t klass = unicodenorm::combiningClass(codepoint);
        if (starter != static_cast<std::size_t>(-1) && (previousClass == 0 || previousClass < klass))
        {
            const char32_t composed = composeOne(out[starter], codepoint);
            if (composed != 0)
            {
                out[starter] = composed;
                continue; // absorbed, so the blocking class is unchanged
            }
        }
        if (klass == 0)
            starter = out.size();
        previousClass = klass;
        out.push_back(codepoint);
    }
    codepoints.swap(out);
}

int normalizeText(lua_State* state, bool compose)
{
    std::size_t length = 0;
    const char* text = luaL_checklstring(state, 1, &length);
    const std::string input(text, length);

    std::vector<char32_t> codepoints;
    codepoints.reserve(input.size());
    if (!decomposeToNfd(input, codepoints, compose))
    {
        // *** NOW MEASURED. *** The note here used to say malformed input kept a
        // pass-through "because what Roblox does there has not been measured".
        // It does not pass through -- it RAISES
        //     String contains invalid UTF-8
        // WITH a position prefix, so this is an ordinary luaL_error and not one
        // of the bare ones (studio-harness/ENVDIGEST1.txt, utf8.nfcnormalize on
        // the bytes FF FE). Passing the input back meant a guest that fed
        // malformed bytes kept running here and stopped on a client -- and a
        // v14.8 sample digests exactly these calls, so a survived error is a
        // wrong digest rather than merely a missing one.
        return raiseLuaError(state, "%s", "String contains invalid UTF-8");
    }
    if (compose)
        canonicalCompose(codepoints);

    std::string output;
    output.reserve(input.size());
    for (const char32_t codepoint : codepoints)
        appendCodepoint(output, codepoint);
    lua_pushlstring(state, output.data(), output.size());
    return 1;
}
} // namespace

int Environment::Impl::lUtf8NormalizeNFC(lua_State* state)
{
    return normalizeText(state, true);
}

int Environment::Impl::lUtf8NormalizeNFD(lua_State* state)
{
    return normalizeText(state, false);
}

// Roblox adds utf8.graphemes(s [, i [, j]]), an iterator over extended
// grapheme clusters yielding each cluster's start and end byte offsets. A client
// segments by UAX #29 on Unicode 17.0.0 data -- it passes every case of 17.0's
// GraphemeBreakTest.txt, joins Hangul syllables, emoji ZWJ sequences, flag
// pairs and Indic conjuncts (GB9c), and breaks after a ZWJ before U+2701 and
// the other assigned non-emoji symbols 17.0 dropped from Extended_Pictographic.
// The tables are src/GraphemeBreakTable.hpp (tools/gen_grapheme_table.py).
// Measured in Studio 2026-10-17 (GRX1017, GGX1017, GB17X1017, EPX1017,
// IVX1017; tests/fixtures/client_maths/graphemes.lua). Until then this host
// broke at every codepoint but combining marks and raised on bad UTF-8.
namespace
{
using GraphemeGcb = customluau::graphemebreak::Gcb;
using GraphemeInCB = customluau::graphemebreak::InCB;

struct GraphemeUnit
{
    std::size_t size = 1;
    GraphemeGcb gcb = GraphemeGcb::Other;
    bool pictographic = false;
    GraphemeInCB incb = GraphemeInCB::None;
};

// One unit of the string at `offset`: a codepoint and its properties, or an
// ill-formed run that a client treats as an ordinary character (Other: it takes
// combining marks and follows a Prepend). A client's decoder does not raise. A
// lead byte that cannot start a sequence (80-C1, F5-FF) is a unit of one byte;
// a sequence stops at the first byte outside its allowed range and that byte
// is part of the bad unit (E2 28 A1 is [E2 28][A1]; ED A0 80 is [ED A0][80]);
// a sequence cut off by the end of the string is whatever it had read.
GraphemeUnit graphemeUnitAt(const unsigned char* text, std::size_t length, std::size_t offset)
{
    GraphemeUnit unit;
    const unsigned char lead = text[offset];
    std::uint32_t codepoint = lead;
    if (lead >= 0x80)
    {
        std::size_t need = 0;
        unsigned char low = 0x80;
        unsigned char high = 0xBF;
        if (lead >= 0xC2 && lead <= 0xDF)
        {
            need = 1;
            codepoint = lead & 0x1Fu;
        }
        else if (lead >= 0xE0 && lead <= 0xEF)
        {
            need = 2;
            codepoint = lead & 0x0Fu;
            if (lead == 0xE0)
                low = 0xA0;
            else if (lead == 0xED)
                high = 0x9F;
        }
        else if (lead >= 0xF0 && lead <= 0xF4)
        {
            need = 3;
            codepoint = lead & 0x07u;
            if (lead == 0xF0)
                low = 0x90;
            else if (lead == 0xF4)
                high = 0x8F;
        }
        else
            return unit;

        for (std::size_t index = 1; index <= need; ++index)
        {
            if (offset + index >= length)
            {
                unit.size = index;
                return unit;
            }
            const unsigned char byte = text[offset + index];
            if (byte < (index == 1 ? low : 0x80) || byte > (index == 1 ? high : 0xBF))
            {
                unit.size = index + 1;
                return unit;
            }
            codepoint = (codepoint << 6) | (byte & 0x3Fu);
        }
        unit.size = need + 1;
    }

    const auto& ranges = customluau::graphemebreak::kRanges;
    const auto* found = std::upper_bound(std::begin(ranges), std::end(ranges), codepoint,
                                         [](std::uint32_t value, const customluau::graphemebreak::Range& range) {
                                             return value < range.first;
                                         });
    if (found != std::begin(ranges) && codepoint <= (found - 1)->last)
    {
        --found;
        unit.gcb = found->gcb;
        unit.pictographic = found->pictographic;
        unit.incb = found->incb;
    }
    return unit;
}

// The end (exclusive) of the cluster that starts at `start`, which must be a
// cluster boundary: no rule looks back across one, so each cluster can be
// segmented on its own.
std::size_t graphemeClusterEnd(const unsigned char* text, std::size_t length, std::size_t start)
{
    GraphemeUnit previous = graphemeUnitAt(text, length, start);
    std::size_t offset = start + previous.size;

    // GB11: ExtPict Extend* ZWJ x ExtPict. 1 = after ExtPict Extend*, 2 = after its ZWJ.
    int emoji = previous.pictographic ? 1 : 0;
    // GB12/13: regional indicators pair up; the count of them ending here.
    int regional = previous.gcb == GraphemeGcb::Regional_Indicator ? 1 : 0;
    // GB9c: Consonant [Extend Linker]* Linker [Extend Linker]* x Consonant.
    // 1 = after a consonant and no linker yet, 2 = a linker seen since.
    int conjunct = previous.incb == GraphemeInCB::Consonant ? 1 : 0;

    while (offset < length)
    {
        const GraphemeUnit next = graphemeUnitAt(text, length, offset);
        const GraphemeGcb a = previous.gcb;
        const GraphemeGcb b = next.gcb;
        bool join = false;
        if (a == GraphemeGcb::CR && b == GraphemeGcb::LF)
            join = true; // GB3
        else if (a == GraphemeGcb::Control || a == GraphemeGcb::CR || a == GraphemeGcb::LF)
            join = false; // GB4
        else if (b == GraphemeGcb::Control || b == GraphemeGcb::CR || b == GraphemeGcb::LF)
            join = false; // GB5
        else if (a == GraphemeGcb::L &&
                 (b == GraphemeGcb::L || b == GraphemeGcb::V || b == GraphemeGcb::LV || b == GraphemeGcb::LVT))
            join = true; // GB6
        else if ((a == GraphemeGcb::LV || a == GraphemeGcb::V) && (b == GraphemeGcb::V || b == GraphemeGcb::T))
            join = true; // GB7
        else if ((a == GraphemeGcb::LVT || a == GraphemeGcb::T) && b == GraphemeGcb::T)
            join = true; // GB8
        else if (b == GraphemeGcb::Extend || b == GraphemeGcb::ZWJ)
            join = true; // GB9
        else if (b == GraphemeGcb::SpacingMark)
            join = true; // GB9a
        else if (a == GraphemeGcb::Prepend)
            join = true; // GB9b
        else if (conjunct == 2 && next.incb == GraphemeInCB::Consonant)
            join = true; // GB9c
        else if (emoji == 2 && next.pictographic)
            join = true; // GB11
        else if (a == GraphemeGcb::Regional_Indicator && b == GraphemeGcb::Regional_Indicator && regional % 2 == 1)
            join = true; // GB12/13
        if (!join)
            break; // GB999

        if (next.pictographic)
            emoji = 1;
        else if (emoji == 1 && b == GraphemeGcb::Extend)
            emoji = 1;
        else if (emoji == 1 && b == GraphemeGcb::ZWJ)
            emoji = 2;
        else
            emoji = 0;
        regional = b == GraphemeGcb::Regional_Indicator ? regional + 1 : 0;
        if (next.incb == GraphemeInCB::Consonant)
            conjunct = 1;
        else if (conjunct != 0 && next.incb == GraphemeInCB::Linker)
            conjunct = 2;
        else if (conjunct != 0 && next.incb == GraphemeInCB::Extend)
            ; // keeps what it had
        else
            conjunct = 0;

        previous = next;
        offset += next.size;
    }
    return offset;
}
} // namespace

int Environment::Impl::lUtf8GraphemesIterator(lua_State* state)
{
    std::size_t length = 0;
    const char* text = lua_tolstring(state, lua_upvalueindex(1), &length);
    // The last byte a cluster may START at (1-based): a cluster that starts at
    // or before it is yielded whole, however far past it it runs.
    const std::size_t last = static_cast<std::size_t>(lua_tointeger(state, lua_upvalueindex(2)));

    // Upvalue 3 is a one-slot table holding the cursor, because a C closure
    // cannot otherwise carry state across calls of a generic for loop.
    lua_rawgeti(state, lua_upvalueindex(3), 1);
    const std::size_t offset = static_cast<std::size_t>(lua_tointeger(state, -1));
    lua_pop(state, 1);

    if (!text || offset >= length || offset + 1 > last)
        return 0;

    const std::size_t end = graphemeClusterEnd(reinterpret_cast<const unsigned char*>(text), length, offset);
    lua_pushinteger(state, static_cast<lua_Integer>(end));
    lua_rawseti(state, lua_upvalueindex(3), 1);

    lua_pushinteger(state, static_cast<lua_Integer>(offset + 1));
    lua_pushinteger(state, static_cast<lua_Integer>(end));
    return 2;
}

int Environment::Impl::lUtf8Graphemes(lua_State* state)
{
    std::size_t length = 0;
    const char* text = luaL_checklstring(state, 1, &length);
    const auto size = static_cast<lua_Integer>(length);
    lua_Integer first = luaL_optinteger(state, 2, 1);
    lua_Integer last = luaL_optinteger(state, 3, size);

    // A client's bounds, measured over every i and j in -9..9 on two strings
    // (GGX1017): a negative position counts from the end and one that lands
    // before the string makes the iterator empty; 0 means 1; j past the end is
    // the end; the iterator starts at the cluster that CONTAINS byte i (so
    // "d" then U+034D, from byte 2 to 3, yields 1-3) and yields every cluster that
    // starts at or before j. Nothing here raises: an iterator that yields
    // nothing comes back instead.
    bool empty = false;
    if (first < 0)
    {
        first = size + first + 1;
        empty = empty || first < 1;
    }
    else if (first == 0)
        first = 1;
    if (last < 0)
    {
        last = size + last + 1;
        empty = empty || last < 1;
    }
    else if (last == 0)
        last = 1;
    if (last > size)
        last = size;
    empty = empty || first > size || first > last;

    std::size_t cursor = length;
    if (!empty)
    {
        const auto* bytes = reinterpret_cast<const unsigned char*>(text);
        for (std::size_t start = 0; start < length;)
        {
            const std::size_t end = graphemeClusterEnd(bytes, length, start);
            if (end >= static_cast<std::size_t>(first))
            {
                cursor = start;
                break;
            }
            start = end;
        }
    }

    lua_pushlstring(state, text, length);
    lua_pushinteger(state, empty ? 0 : last);
    lua_createtable(state, 1, 0);
    lua_pushinteger(state, static_cast<lua_Integer>(cursor));
    lua_rawseti(state, -2, 1);
    // The ITERATOR has no debug name on a client: debug.info(it, "n") is ""
    // there, as it is for utf8.codes' and pairs' iterators. It answered
    // "graphemes", the name of the function that made it -- and a Luraph v15.1
    // build calls exactly this iterator. Measured 2026-10-16 (ITERX1016).
    lua_pushcclosure(state, &lUtf8GraphemesIterator, nullptr, 3);
    return 1;
}

// Measured on a real client: wait() takes about 34.2ms and task.wait() about
// half that. The difference is which signal each is tied to -- wait() to the
// slower legacy cycle, task.wait() to the frame. Offline both resume as soon as
// the scheduler comes round, which is microseconds, so a script that measures
// its own waits can tell the two apart trivially.
//
// --slow-wait applies these as a floor. It is opt-in because it makes any
// wait-driven loop run at real speed, which is exactly what you want when
// timing is being measured and exactly what you do not want otherwise.
namespace
{
constexpr double kLegacyWaitQuantum = 0.03420220000043628;
constexpr double kTaskWaitQuantum = kLegacyWaitQuantum / 2.0;

double applyWaitFloor(bool slowWait, double requested, double quantum)
{
    const double wanted = std::max(0.0, requested);
    return slowWait ? std::max(wanted, quantum) : wanted;
}
} // namespace

int Environment::Impl::lTaskWait(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    // No argument waits one frame, exactly as Roblox does.
    const double requested = applyWaitFloor(
        owner && owner->config.slowWait, luaL_optnumber(state, 1, 0.0), kTaskWaitQuantum);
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
    // The legacy quantum, which is twice task.wait's -- see applyWaitFloor.
    // Legacy `wait` does not type-check its argument: wait({}) waits the
    // default quantum on Roblox rather than raising. Anything that is not a
    // number is simply not a duration.
    const double requested = applyWaitFloor(owner && owner->config.slowWait,
        lua_isnumber(state, 1) ? lua_tonumber(state, 1) : 0.0, kLegacyWaitQuantum);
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
    // Roblox accepts a function or a coroutine here and words the failure
    // without a ", got X" suffix, which is luaL_argerror rather than
    // luaL_typeerror.
    if (callableIndex(state, 1) == 0)
        luaL_argerror(state, 1, "function or thread expected");
    if (!owner || !owner->scheduler)
        return 0;
    lua_State* thread = owner->scheduler->spawn(state, 1);
    if (!thread)
        return 0;
    lua_pushthread(thread);
    lua_xmove(thread, state, 1);
    return 1;
}

// Legacy `spawn` is not task.spawn. It requires only that an argument be
// present: whatever it is gets scheduled, and the resumed thread raises
// "attempt to call a X value" if it turns out not to be callable, which is why
// a Roblox client reports those errors after the call rather than at it.
int Environment::Impl::lLegacySpawn(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    if (lua_gettop(state) == 0)
        raiseBareLuaError(state, "Spawn function requires 1 argument");
    if (!owner || !owner->scheduler)
        return 0;
    // A non-callable is ACCEPTED and simply not scheduled. Queuing it instead
    // made the scheduler report "attempt to call a nil value" later, which a
    // client never prints for spawn(nil) or delay(0, nil) -- it takes the call,
    // answers nil and does nothing. The lenient legacy globals swallow the
    // argument; they do not run it.
    if (callableIndex(state, 1) != 0)
        owner->scheduler->spawn(state, 1);
    // *** THE LEGACY GLOBAL RETURNS NOTHING. *** task.spawn hands back the
    // thread; its older sibling does not, and this returned the thread for
    // both. Measured against a client: spawn(nil) answers nil there and
    // answered "thread: 0x..." here. The sample READS these values, so it is
    // load-bearing rather than cosmetic.
    return 0;
}

int Environment::Impl::lTaskDefer(lua_State* state)
{
    Impl* owner = upvalueOwner(state);
    // Roblox accepts a function or a coroutine here and words the failure
    // without a ", got X" suffix, which is luaL_argerror rather than
    // luaL_typeerror.
    if (callableIndex(state, 1) == 0)
        luaL_argerror(state, 1, "function or thread expected");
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
    // A delay that was actually supplied is checked first -- task.delay({})
    // reports argument #1 -- but an absent or nil delay is not an error yet, so
    // task.delay() and task.delay(nil) fall through and report argument #2.
    if (!lua_isnoneornil(state, 1) && !lua_isnumber(state, 1))
        return raiseLuaTypeError(state, 1, "number");
    if (callableIndex(state, 2) == 0)
        luaL_argerror(state, 2, "function or thread expected");
    const double seconds = luaL_optnumber(state, 1, 0.0);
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
    // Legacy `delay` reports one bespoke message for every bad call -- no
    // argument index, no type name -- and reaches it before looking at the
    // delay, so delay(), delay(nil) and delay({}) all say the same thing.
    //
    // *** BUT IT COUNTS ARGUMENTS RATHER THAN TYPE-CHECKING THEM. *** This used
    // to refuse anything whose second argument was not callable, which caught
    // delay(0, nil) -- and a client ACCEPTS that and answers nil. The three
    // cases above all raise because they pass FEWER THAN TWO arguments, not
    // because the callee is unusable; reading their shared message as a type
    // check was the wrong generalisation from them.
    //
    // This is the strict/lenient split between the two families: task.delay(0,
    // nil) DOES raise "invalid argument #2 to 'delay' (function or thread
    // expected)", and this host already matches there. Only the legacy global
    // is lenient.
    if (lua_gettop(state) < 2)
        raiseBareLuaError(state, "delay function requires 2 arguments");
    // Argument 1 is not type-checked either: delay({}, {}) is ACCEPTED and
    // answers nil on a client, where luaL_optnumber raised
    // "invalid argument #1 to 'delay' (number expected, got table)". Same
    // leniency as argument 2 -- the legacy global validates ARITY and nothing
    // else. lua_tonumber yields 0 for anything unconvertible, which is the
    // delay a client behaves as if it got.
    const double seconds = lua_tonumber(state, 1);
    // A non-callable is ACCEPTED and simply not scheduled. Queuing it instead
    // made the scheduler report "attempt to call a nil value" later, which a
    // client never prints for spawn(nil) or delay(0, nil) -- it takes the call,
    // answers nil and does nothing. The lenient legacy globals swallow the
    // argument; they do not run it.
    if (owner && owner->scheduler && callableIndex(state, 2) != 0)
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

// *** BOTH GATE ON A CLIENT AND NEITHER DID HERE. *** They returned nothing and
// succeeded; a client refuses unless the script descends from an Actor, and this
// host has no Actor, so refusing is the faithful answer. Each names ITSELF in the
// message, which is why they no longer share one handler. Measured, RBX_121.
int Environment::Impl::lTaskSynchronize(lua_State* state)
{
    return raiseLuaError(state, "task.synchronize() may only be called from a "
        "script that is a descendant of an Actor");
}

int Environment::Impl::lTaskDesynchronize(lua_State* state)
{
    return raiseLuaError(state, "task.desynchronize() may only be called from a "
        "script that is a descendant of an Actor");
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
    Impl::active = impl_.get();
}

Environment::~Environment()
{
    if (Impl::active == impl_.get())
    {
        Impl::active = nullptr;
        symbolic::setInstanceOracle(nullptr);
    }
}

bool Environment::initialize(std::vector<std::string>& warnings, std::string& error)
{
    if (impl_->initialized)
        return true;
    if (!impl_->globalState)
    {
        error = "Roblox environment requires a Luau state";
        return false;
    }

    // NON-ZERO on purpose. All-zero identity is what an UNPUBLISHED Studio place
    // looks like, not a client attached to a running game -- which is what
    // --executor represents -- so non-zero is the more faithful default here,
    // not a fudge.
    //
    // It is also load-bearing. Obscura's check, read from its own recovered
    // code (work/obscura/recovered, proto 18):
    //
    //     local id = game.GameId
    //     if type(id) ~= "number" then ... end
    //     if not (id <= 0) then return end
    //     error("", 0)
    //
    // i.e. GameId must be a number STRICTLY GREATER THAN ZERO; with 0 it errors
    // with an empty message, which is what took every Obscura sample down after
    // the GetMemStats gate was cleared. PlaceId is checked the same way
    // elsewhere in that program.
    //
    // The default is a REAL-LOOKING place id, not 1818. A five-digit id is a
    // tell in itself: nothing published sits down there, so a protector that
    // reads PlaceId to decide whether it is running somewhere real gets a
    // suspicious answer even though the value is technically valid. --placeid
    // overrides it; zero means "not given" and falls back to this default
    // rather than reaching the DataModel, where it would trip the `id <= 0`
    // check above.
    //
    // PlaceId and GameId are given the SAME value. They are different things on
    // Roblox -- a place versus its universe -- but this host has always
    // reported them equal, and splitting them would need a second flag and a
    // second invented number, neither of which anything has asked for.
    static constexpr std::int64_t kDefaultPlaceId = 2521313714;
    const std::int64_t placeId =
        impl_->config.placeId > 0 ? impl_->config.placeId : kDefaultPlaceId;
    impl_->model.root()->setProperty("PlaceId", placeId);
    impl_->model.root()->setProperty("GameId", placeId);
    // *** THE DataModel IS NAMED AFTER THE PLACE, NOT "Game". *** Measured
    // 2026-08-30 (probes DMNAME1 and INST1) against a real client, which
    // answered its place name in all four places the string surfaces:
    //
    //     game.Name          = Place5      (this host said "Game")
    //     tostring(game)     = Place5
    //     game:GetFullName() = Place5
    //     game.NoSuchProp    = NoSuchProp is not a valid member of DataModel "Place5"
    //
    // The name VARIES with the place -- two captures minutes apart read Place4
    // and then Place5 -- so there is no single right literal to bake in, which
    // is why it is a flag. Everything else about paths was already right: a
    // descendant's GetFullName still leaves the DataModel out (Workspace.Part,
    // not Place5.Workspace.Part), which the same capture confirms.
    if (!impl_->config.placeName.empty())
        impl_->model.root()->setProperty("Name", impl_->config.placeName);

    // Player.CharacterAppearance is the avatar-fetch URL for THIS account in
    // THIS place, so it can only be built once both ids are known. Measured
    // (probe PLAYER9) against a real client, which answered
    //   https://api.roblox.com/v1.1/avatar-fetch/?placeId=<place>&userId=<user>
    if (const std::shared_ptr<Instance> player = impl_->model.localPlayer())
    {
        std::int64_t userId = 0;
        if (const Value* value = player->property("UserId"))
            if (const std::int64_t* found = std::get_if<std::int64_t>(value))
                userId = *found;
        player->setProperty("CharacterAppearance",
            "https://api.roblox.com/v1.1/avatar-fetch/?placeId="
            + std::to_string(placeId) + "&userId=" + std::to_string(userId));
    }
    // A real running game server reports a real job GUID. Randomised per run so
    // a protector's license request carries a plausible, non-fixed JobId rather
    // than the nil GUID (which is itself a tell that no live client produces).
    impl_->model.root()->setProperty("JobId", cliRandomGuid());
    impl_->model.root()->setProperty("CreatorType", EnumValue{"CreatorType", "User", 0});
    impl_->model.root()->setProperty("PlaceVersion", std::int64_t{1});
    impl_->model.root()->setProperty("CreatorId", std::int64_t{1});
    impl_->model.root()->setProperty("PrivateServerId", std::string{});
    impl_->model.root()->setProperty("PrivateServerOwnerId", std::int64_t{0});
    // *** Loaded IS AN EVENT, NOT A BOOLEAN. *** Setting it as a property
    // shadowed the signal: game.Loaded answered `true`, so the extremely
    // common `game.Loaded:Wait()` failed with "attempt to index boolean"
    // where a client hands back an RBXScriptSignal. kSignalOwners already
    // scopes {"Loaded", "DataModel"}, so removing the property is all it
    // takes. The boolean lives on game:IsLoaded(), a separate member that
    // turns true when Loaded fires (gameLoaded).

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
        if (!owner->muteModelEvents)
        {
            // the symbolic engine's instance tracing: what changed, before the
            // handlers it fires run
            symbolic::noteModelEvent(static_cast<int>(event.type), event.instance, event.related);
            owner->fireModelEvent(event);
        }
    });
    {
        // instance tracing: the engine asks this environment about instances
        symbolic::InstanceOracle& oracle = Impl::oracle;
        lua_State* L = impl_->globalState;
        luaL_getmetatable(L, kInstanceMeta);
        oracle.instanceMetatable = lua_topointer(L, -1);
        lua_pop(L, 1);
        luaL_getmetatable(L, kSignalMeta);
        oracle.signalMetatable = lua_topointer(L, -1);
        lua_pop(L, 1);
        oracle.instanceOf = &Impl::oracleInstanceOf;
        oracle.signalOf = &Impl::oracleSignalOf;
        oracle.idOf = &Impl::oracleIdOf;
        oracle.nextId = &Impl::oracleNextId;
        oracle.underGame = &Impl::oracleUnderGame;
        oracle.within = &Impl::oracleWithin;
        oracle.connected = &Impl::oracleConnected;
        oracle.instanceNew = &Impl::lInstanceNew;
        symbolic::setInstanceOracle(&oracle);
    }

    impl_->initialized = true;
    return true;
}

std::string Environment::scriptChunkName(std::string_view fileChunkName) const
{
    // Executor mode keeps the host file name: there is no DataModel path to
    // report, and the file name is what the capture logs are keyed on.
    if (impl_->config.executor)
        return std::string();
    const std::shared_ptr<Instance> parent =
        impl_->model.findPath(impl_->config.scriptParent);
    const std::string base = chunkBaseName(fileChunkName);
    if (!parent)
        return base;
    const std::string parentName = parent->fullName();
    return parentName.empty() ? base : parentName + "." + base;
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
    // Two independent questions, which used to share one flag:
    //   detached      -- is the script outside the DataModel? Only --executor is.
    //   clientContext -- is it a LocalScript? --executor and --roblox local are.
    // Conflating them meant `--roblox local <parent>` resolved and validated the
    // parent and then threw it away, so script.Parent was nil and
    // GetFullName() answered "script" while the chunk name said otherwise.
    const bool detached = impl_->config.executor;
    const bool clientContext = impl_->config.executor || impl_->config.clientContext;
    impl_->script = impl_->model.createInstance(clientContext ? "LocalScript" : "Script");
    impl_->script->setName(detached ? "script" : chunkBaseName(chunkName));
    impl_->script->setProperty("Source", std::string(source));
    impl_->script->setProperty("Disabled", false);
    impl_->script->setProperty("Enabled", true);
    impl_->script->setProperty(
        "RunContext",
        EnumValue{"RunContext", clientContext ? "Client" : "Server", clientContext ? 2 : 1}
    );
    if (!detached && !impl_->script->setParent(parent, error))
        return false;

    // luaL_sandbox makes the shared global table readonly.  Script-specific
    // globals belong in the mutable per-thread environment created by
    // luaL_sandboxthread, not in the shared global table.
    impl_->installThreadGlobals(thread);

    // The first script's start is when loading began (the REPL prepares a
    // script per line).
    if (impl_->scheduler && !impl_->gameLoadScheduled)
    {
        impl_->gameLoadScheduled = true;
        Impl* owner = impl_.get();
        impl_->scheduler->scheduleHostCallback(impl_->scheduler->clock() + 0.1, [owner] {
            owner->gameLoaded = true;
            owner->fireSignal(owner->model.root(), "Loaded");
        });
    }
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

std::vector<Scheduler::PendingThread> Environment::pendingThreads() const
{
    return impl_->scheduler ? impl_->scheduler->pendingThreads()
                            : std::vector<Scheduler::PendingThread>{};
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
