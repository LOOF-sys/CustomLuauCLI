#include "LuauSymbolizer.hpp"

#include "LuauAssemblyFormatter.hpp"
#include "LlvmLuauBytecodeOptimizer.hpp"
#include "SpillableRecordList.hpp"

#include "Luau/Bytecode.h"
#include "Luau/BytecodeUtils.h"
#include "Luau/Compiler.h"
#include "lua.h"

// Raw Luau registers are private VM implementation details. This tracer is
// intentionally pinned to Luau 0.731 and must be reviewed when that ABI moves.
#include "lstate.h"
#include "ltable.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <bitset>
#include <charconv>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <queue>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
class DeferredTextStream
{
public:
    explicit DeferredTextStream(bool enabled)
    {
        if (enabled)
            stream_.emplace();
    }

    template<typename T>
    DeferredTextStream& operator<<(T&& value)
    {
        if (stream_)
            *stream_ << std::forward<T>(value);
        return *this;
    }

    [[nodiscard]] std::streampos tellp()
    {
        return stream_ ? stream_->tellp() : std::streampos(0);
    }

    [[nodiscard]] std::string str() const
    {
        return stream_ ? stream_->str() : std::string{};
    }

private:
    std::optional<std::ostringstream> stream_;
};

enum class LocationKind : std::uint8_t
{
    None,
    Register,
    TableSlot,
    Global,
    Upvalue,
    Constant,
    Literal,
    CallArgument,
    CallReturn,
    Vararg,
    Closure,
    Operation,
    Method,
    Pair,
    Unknown,
};

struct LocationKey
{
    LocationKind kind = LocationKind::None;
    std::uint32_t thread = 0;
    std::uint32_t frame = 0;
    std::int32_t depth = 0;
    std::int32_t index = 0;
    std::uint32_t textId = 0;
    std::uint32_t aux = 0;

    bool operator==(const LocationKey&) const = default;
};

struct LocationKeyHash
{
    std::size_t operator()(const LocationKey& value) const noexcept
    {
        std::size_t seed = static_cast<std::size_t>(value.kind);
        auto mix = [&](std::uint64_t part) {
            seed ^= static_cast<std::size_t>(part + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2));
        };
        mix(value.thread);
        mix(value.frame);
        mix(static_cast<std::uint32_t>(value.depth));
        mix(static_cast<std::uint32_t>(value.index));
        mix(value.textId);
        mix(value.aux);
        return seed;
    }
};

struct PathNode
{
    std::uint32_t parent = 0;
    std::uint32_t location = 0;
};

struct HistoryNode
{
    std::uint32_t parent = 0;
    std::uint32_t sourceLocation = 0;
};

struct ValueFingerprint
{
    std::int32_t type = -1;
    std::uint64_t first = 0;
    std::uint64_t second = 0;

    bool operator==(const ValueFingerprint&) const = default;
};

struct ValueFingerprintHash
{
    std::size_t operator()(const ValueFingerprint& value) const noexcept
    {
        std::size_t seed = static_cast<std::size_t>(value.type);
        auto mix = [&](std::uint64_t part) {
            seed ^= static_cast<std::size_t>(
                part + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2)
            );
        };
        mix(value.first);
        mix(value.second);
        return seed;
    }
};

struct TableLoadSnapshot
{
    std::string slotKey;
    std::string slotLabel;
    std::string value;
    ValueFingerprint identity;
    std::uint32_t slotLocation = 0;
    bool suppressed = false;
    bool nativeGlobalFunction = false;
    bool instanceDerived = false;
    std::string nativePath;
};

struct RegisterWriteSource
{
    // Numeric/interned location of the value read by this write.
    std::uint32_t location = 0;
    // Exact immutable write-node version of the source register at read time.
    // Zero means the source is terminal/non-register or had no prior write.
    std::uint32_t sourceWriteNode = 0;
    // Per-register write index of sourceWriteNode at the instant this edge was
    // recorded. This is deliberately stored rather than inferred from the
    // register's current state during a later backward walk.
    std::uint32_t sourceWriteIndex = 0;
    std::uint32_t tableLoadIndex = 0;
    std::uint32_t nextSource = 0;
    std::uint8_t kind = 0;
    // Exact bytecode operands are structural dependencies: once their
    // instruction survives, the producers needed to execute that instruction
    // must survive as well.  This is separate from semantic partner edges,
    // whose expansion is intentionally bounded by autonomousBranchDepth.
    std::uint8_t flags = 0;
};

constexpr std::uint8_t RegisterWriteSourceStructural = 1u << 0;

struct StoredTableLoadSnapshot
{
    ValueFingerprint identity;
    std::uint32_t slotKeyId = 0;
    std::uint32_t slotLabelId = 0;
    std::uint32_t valueId = 0;
    std::uint32_t slotLocation = 0;
    std::uint32_t nativePathId = 0;
    std::uint8_t flags = 0;
};

struct RegisterWriteNode
{
    // Index in registerWriteNodes is the globally ordered tree position.
    std::uint64_t instruction = 0;
    std::uint32_t functionIndex = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t programCounter = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t frameSerial = 0;
    std::uint32_t destination = 0;
    // One-based write number within this destination register's lifetime.
    std::uint32_t destinationWriteIndex = 0;
    // Previous write to this same destination register (chronological history).
    std::uint32_t previousDestinationWrite = 0;
    // Interned opcode/operation location when the write derives a new value.
    std::uint32_t operationLocation = 0;
    std::uint32_t debugNameId = 0;
    std::uint32_t valueId = 0;
    std::uint32_t firstSource = 0;
    std::uint32_t lastSource = 0;
    std::uint32_t sourceCount = 0;
    std::uint8_t kind = 0;
};

static_assert(std::is_trivially_copyable_v<RegisterWriteSource>);
static_assert(std::is_trivially_copyable_v<StoredTableLoadSnapshot>);
static_assert(std::is_trivially_copyable_v<RegisterWriteNode>);

struct VersionedWriteSource
{
    std::uint32_t location = 0;
    std::uint32_t writeNode = 0;
};

enum class AutonomousTriggerKind : std::uint8_t
{
    NativeCall,
    InstanceIndexRead,
    InstanceIndexWrite,
    InstanceNamecall,
};

struct AutonomousOperand
{
    std::uint32_t writeNode = 0;
    std::string fallbackExpression;
    std::string observedValue;
};

struct AutonomousTrigger
{
    AutonomousTriggerKind kind = AutonomousTriggerKind::NativeCall;
    std::uint64_t instruction = 0;
    std::uint32_t functionIndex = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t programCounter = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t frameSerial = 0;
    std::uint32_t calleeWriteNode = 0;
    std::string calleeExpression;
    std::string calleeObservedValue;
    std::uint32_t receiverWriteNode = 0;
    std::string receiverExpression;
    std::uint32_t keyWriteNode = 0;
    std::string member;
    bool memberIsLiteral = true;
    std::vector<AutonomousOperand> arguments;
    std::vector<std::uint32_t> resultWriteNodes;
};

struct AutonomousNamecallResolution
{
    std::uint64_t instruction = 0;
    std::uint32_t receiverWriteNode = 0;
    std::string receiverExpression;
    std::string method;
};

struct AutonomousLuaCallSite
{
    std::uint32_t firstCalleeWriteNode = 0;
    std::uint32_t latestCalleeWriteNode = 0;
    std::uint32_t firstSetupWriteNode = 0;
    std::uint32_t latestSetupWriteNode = 0;
};

struct AutonomousLuaCallEvent
{
    std::uint64_t instruction = 0;
    std::uint32_t functionIndex = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t programCounter = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t childFunctionIndex = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t frameSerial = 0;
    std::uint32_t childFrameSerial = 0;
    std::uint32_t calleeWriteNode = 0;
    std::vector<AutonomousOperand> arguments;
    std::vector<std::uint32_t> resultWriteNodes;
};

struct AutonomousStructuralOperandVersion
{
    std::uint16_t registerIndex = 0;
    std::uint32_t firstWriteNode = 0;
    std::uint32_t latestWriteNode = 0;
};

struct AutonomousClosureDefinition
{
    std::uint64_t firstInstruction = 0;
    std::uint32_t sourceLocation = 0;
    std::uint32_t prototypeIndex = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t parentPrototypeIndex = std::numeric_limits<std::uint32_t>::max();
    std::uint8_t parameterCount = 0;
    bool vararg = false;
};

struct ProvenanceStep
{
    std::uint32_t writeNode = 0;
    std::uint32_t destination = 0;
    std::uint32_t source = 0;
    std::uint32_t sourceWriteNode = 0;
    std::uint32_t operationLocation = 0;
};

struct OriginDiscovery
{
    int argumentIndex = 0;
    int registerIndex = 0;
    std::uint64_t historyInstruction = 0;
    std::uint64_t symbolId = 0;
    std::uint32_t writeNode = 0;
    std::uint32_t originLocation = 0;
    std::string slotLabel;
    std::string originPath;
    bool created = false;
    bool attachedToArgument = false;
};

struct Symbol
{
    std::uint64_t id = 0;
    std::string text;
    std::string originalValue;
    ValueFingerprint originalIdentity;
    bool suppressed = false;
    bool pure = true;
    bool persistent = false;
    bool globalDerived = false;
    bool globalFunction = false;
    bool instanceDerived = false;
    bool vregDerived = false;
    std::uint64_t vregAccessInstruction = 0;
    std::uint64_t vregInvalidationAge = 0;
    std::uint64_t tableVregSetInstruction = 0;
    std::uint64_t tableVregInvalidationAge = 0;
    std::uint64_t outputLifetime = 0;
    std::uint64_t outputReferences = 0;
    bool variableCreationSymbolized = false;
    bool variableCreationOnly = false;
    std::uint64_t variableCreationInstruction = 0;
    std::uint64_t variableCreationAge = 0;
    std::uint64_t bornInstruction = 0;
    std::uint64_t lastTransferInstruction = 0;
    std::uint64_t lastRelevantUse = 0;
    std::uint32_t valuePath = 0;
    std::string nativePath;

    [[nodiscard]] bool empty() const noexcept { return id == 0; }
};

// Retained for the formatter helpers below. The optimized tracer uses compact
// ValueFingerprint snapshots instead of formatting every register every step.
struct RegisterSnapshot
{
    std::string value;
    std::string identity;
};

struct Usage
{
    std::vector<int> reads;
    std::vector<int> writes;
};

struct PendingInstruction
{
    bool valid = false;
    int pc = 0;
    int line = -1;
    std::string source;
    std::uint32_t instruction = 0;
    std::uint32_t auxiliary = 0;
    Usage usage;
    std::vector<ValueFingerprint> preIdentities;
    std::vector<std::string> preValues;
    std::vector<VersionedWriteSource> luaReturnSources;
    std::vector<VersionedWriteSource> luaReturnArguments;
    // A Luau Lua-call frame aliases the caller's argument area. Writes made
    // by the callee outside the formal result range therefore remain visible
    // in the caller after RETURN. Keep the exact final child-register versions
    // so reconstruction can retain those otherwise implicit stack-slot writes.
    std::vector<VersionedWriteSource> luaPostCallSlots;
    // Exact value/error lineage returned by a Lua callback that a C closure
    // invoked (pcall/xpcall and host callback APIs).  These edges are attached
    // only to the C result write; the callback body is never retained as a
    // blanket region.
    std::vector<VersionedWriteSource> unwindOutcomeSources;
    std::uint64_t luaReturnInstruction = 0;
    int luaReturnLine = -1;
    // Set when this CALL enters a Lua frame. It lets reconstruction emit the
    // concrete Lua invocation without treating that invocation as a new root.
    std::uint32_t luaCalleeFunctionIndex = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t luaCalleeFrameSerial = 0;
    bool calleeIsCClosure = false;
    int preActiveSlots = 0;
};

struct FrameTrace
{
    Proto* proto = nullptr;
    std::uint32_t serial = 0;
    bool parametersSeeded = false;
    std::vector<Symbol> symbols;
    // Recycled autonomous hot-path storage. Keeping these buffers with their
    // frame removes millions of allocator calls without weakening the exact
    // pre-instruction version snapshots.
    std::vector<Symbol> beforeSymbolScratch;
    std::vector<int> beforeSymbolScratchUsed;
    std::vector<ValueFingerprint> identityScratch;
    std::vector<std::string> valueScratch;
    std::vector<std::uint32_t> writeVersionScratch;
    Usage usageScratch;
    PendingInstruction pending;
};

struct RecentInstruction
{
    std::uint64_t number = 0;
    std::uint32_t raw = 0;
    std::int32_t depth = 0;
    std::int32_t pc = 0;
};

struct ThreadTrace
{
    std::uint64_t id = 0;
    std::vector<FrameTrace> frames;
    std::deque<RecentInstruction> recentInstructions;
};

struct TransferRecord
{
    std::uint32_t destination = 0;
    std::uint32_t source = 0;
    std::uint32_t destinationHistory = 0;
    std::uint32_t valuePath = 0;
    std::uint32_t destinationWriteNode = 0;
    std::uint32_t sourceWriteNode = 0;
    std::uint8_t kind = 0;
};

struct CallArgumentRecord
{
    std::uint16_t reg = 0;
    std::uint32_t registerLocation = 0;
    std::uint32_t valueId = 0;
    std::uint32_t valuePath = 0;
    std::uint32_t destinationHistory = 0;
    std::uint32_t writeNode = 0;
};

struct CallRecord
{
    std::uint32_t functionLocation = 0;
    std::uint32_t functionValueId = 0;
    std::uint32_t functionPath = 0;
    std::uint32_t argumentOffset = 0;
    std::uint16_t argumentCount = 0;
    std::uint8_t globalCall = 0;
};

struct BacktraceRegisterState
{
    std::uint16_t reg = 0;
    std::uint32_t valueId = 0;
    std::uint32_t symbolId = 0;
    std::uint32_t valuePath = 0;
    std::uint32_t destinationHistory = 0;
    std::uint32_t writeNode = 0;
    std::uint8_t flags = 0;
};

struct BacktraceInstruction
{
    std::uint64_t sequence = 0;
    std::uint64_t instructionNumber = 0;
    std::uint32_t rawInstruction = 0;
    std::uint32_t auxiliary = 0;
    std::uint32_t threadId = 0;
    std::uint32_t frameSerial = 0;
    std::uint32_t protoId = 0;
    std::uint32_t sourceId = 0;
    std::uint32_t namecallId = 0;
    std::uint32_t registerOffset = 0;
    std::uint32_t transferOffset = 0;
    std::uint32_t callOffset = 0;
    std::uint16_t registerCount = 0;
    std::uint16_t transferCount = 0;
    std::uint16_t callCount = 0;
    std::uint16_t depth = 0;
    std::int32_t pc = 0;
    std::int32_t line = -1;
    std::int32_t stackSlots = -1;
    std::int32_t activeBase = -1;
    std::uint8_t confirmed = 1;
};

struct ReassemblyInstruction
{
    std::uint64_t instructionNumber = 0;
    std::uint32_t threadId = 0;
    std::uint32_t frameSerial = 0;
    std::uint32_t protoId = 0;
    std::uint32_t sourceId = 0;
    std::uint32_t rawInstruction = 0;
    std::uint32_t auxiliary = 0;
    std::int32_t depth = 0;
    std::int32_t pc = 0;
    std::int32_t line = -1;
    std::uint8_t confirmed = 0;
    std::uint8_t reserved[7]{};
};

enum class VmTableAccessKind : std::uint8_t
{
    Read,
    Write,
};

// Compact, spillable evidence used only by --devirtualize.  It records the
// concrete table identity and key alongside the exact immutable write nodes
// that produced or consumed the value.  The later VM analysis can therefore
// decide which table is the virtual register bank without making that guess
// while the interpreter is still deserializing its payload.
struct VmTableAccess
{
    std::uint64_t instruction = 0;
    std::uint32_t frameSerial = 0;
    ValueFingerprint tableIdentity;
    ValueFingerprint valueIdentity;
    ValueFingerprint keyIdentity;
    std::int64_t integerKey = 0;
    std::uint32_t keyTextId = 0;
    std::uint32_t valueTextId = 0;
    std::uint32_t valueWriteNode = 0;
    std::uint32_t receiverWriteNode = 0;
    std::uint32_t keyWriteNode = 0;
    std::uint32_t exactSourceWriteNode = 0;
    std::uint8_t kind = 0;
    std::uint8_t keyIsInteger = 0;
};

struct VmTableSlotKey
{
    ValueFingerprint table;
    ValueFingerprint key;

    bool operator==(const VmTableSlotKey&) const = default;
};

struct VmTableSlotKeyHash
{
    std::size_t operator()(const VmTableSlotKey& value) const noexcept
    {
        std::size_t seed = ValueFingerprintHash{}(value.table);
        const std::size_t key = ValueFingerprintHash{}(value.key);
        seed ^= key + 0x9e3779b97f4a7c15ull + (seed << 6u) + (seed >> 2u);
        return seed;
    }
};

struct VmBranchRecord
{
    std::uint64_t instruction = 0;
    std::uint32_t functionIndex = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t programCounter = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t frameSerial = 0;
    std::uint32_t firstWriteNode = 0;
    std::uint32_t secondWriteNode = 0;
    std::uint32_t constantValueId = 0;
    std::uint8_t opcode = 0;
    std::uint8_t jumped = 0;
    std::uint8_t negated = 0;
};

struct VmReturnRecord
{
    std::uint64_t instruction = 0;
    std::uint32_t frameSerial = 0;
    std::uint32_t sourceOffset = 0;
    std::uint16_t sourceCount = 0;
};

struct VmReturnSource
{
    std::uint32_t writeNode = 0;
    std::uint32_t valueId = 0;
};

struct VmClosureCaptureRecord
{
    std::uint64_t instruction = 0;
    std::uint32_t frameSerial = 0;
    ValueFingerprint closureIdentity;
    ValueFingerprint capturedIdentity;
    std::uint32_t upvalueNameId = 0;
    std::uint16_t upvalueIndex = 0;
};

// Some VM closure descriptors are assembled by a C helper or before the
// traced payload boundary, so their SETTABLE operations never appear in the
// ordinary instruction log.  Snapshot only children that prove to have
// Luraph's m[index] = {parentRegister, parentRegisterBank} shape when the
// closure is stored; decoded operand arrays and mutable register banks are not
// copied.
struct VmCapturedTableSlotRecord
{
    std::uint64_t instruction = 0;
    std::uint32_t frameSerial = 0;
    ValueFingerprint closureIdentity;
    ValueFingerprint tableIdentity;
    ValueFingerprint valueIdentity;
    std::uint32_t valueTextId = 0;
    std::int64_t integerKey = 0;
    std::uint16_t upvalueIndex = 0;
    std::uint8_t depth = 0;
};

// Pure native helpers are extremely common in a VM's payload decoder, but the
// same functions (type/tostring/string/math and friends) are real virtual
// operations after the payload starts.  Keep all of them in compact spillable
// form and materialize only records owned by selected interpreter frames.
struct VmNativeCallRecord
{
    std::uint64_t instruction = 0;
    std::uint32_t functionIndex = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t programCounter = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t frameSerial = 0;
    std::uint32_t calleeWriteNode = 0;
    std::uint32_t calleeExpressionId = 0;
    std::uint32_t calleeObservedValueId = 0;
    std::uint32_t argumentOffset = 0;
    std::uint32_t resultOffset = 0;
    std::uint16_t argumentCount = 0;
    std::uint16_t resultCount = 0;
};

struct VmNativeCallOperandRecord
{
    std::uint32_t writeNode = 0;
    std::uint32_t fallbackExpressionId = 0;
    std::uint32_t observedValueId = 0;
};

static_assert(std::is_trivially_copyable_v<VmTableAccess>);
static_assert(std::is_trivially_copyable_v<VmBranchRecord>);
static_assert(std::is_trivially_copyable_v<VmReturnRecord>);
static_assert(std::is_trivially_copyable_v<VmReturnSource>);
static_assert(std::is_trivially_copyable_v<VmClosureCaptureRecord>);
static_assert(std::is_trivially_copyable_v<VmCapturedTableSlotRecord>);
static_assert(std::is_trivially_copyable_v<VmNativeCallRecord>);
static_assert(std::is_trivially_copyable_v<VmNativeCallOperandRecord>);

std::string escapeText(std::string_view text, std::size_t limit = 240)
{
    std::ostringstream out;
    const std::size_t count = std::min(text.size(), limit);

    for (std::size_t i = 0; i < count; ++i)
    {
        const unsigned char ch = static_cast<unsigned char>(text[i]);
        switch (ch)
        {
        case '\\': out << "\\\\"; break;
        case '"': out << "\\\""; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:
            if (std::isprint(ch))
                out << static_cast<char>(ch);
            else
                out << "\\x" << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(ch) << std::dec;
            break;
        }
    }

    if (text.size() > count)
        out << "...<" << (text.size() - count) << " more bytes>";

    return out.str();
}

std::string traceValueToLuauExpression(std::string_view value)
{
    auto observedComment = [](std::string_view observed) {
        std::string text = escapeText(observed, 180);
        std::size_t position = 0;
        while ((position = text.find("]]", position)) != std::string::npos)
        {
            text.replace(position, 2, "] ]");
            position += 3;
        }
        return text;
    };

    const std::size_t separator = value.find(':');
    if (separator == std::string_view::npos)
        return "nil --[[unavailable runtime value]]";

    const std::string_view type = value.substr(0, separator);
    const std::string_view payload = value.substr(separator + 1);
    if (type == "nil")
        return "nil --[[observed runtime nil]]";
    if (type == "boolean")
        return payload == "true" ? "true" : "false";
    if (type == "integer")
        return std::string(payload);
    if (type == "number")
    {
        if (payload == "inf" || payload == "+inf" || payload == "infinity" || payload == "+infinity")
            return "(1/0)";
        if (payload == "-inf" || payload == "-infinity")
            return "(-1/0)";
        if (payload == "nan" || payload == "-nan")
            return "(0/0)";
        return std::string(payload);
    }
    if (type == "string" && payload.size() >= 2 && payload.front() == '"' && payload.back() == '"')
        return std::string(payload);
    if (type == "vector" && payload.size() >= 2 && payload.front() == '(' && payload.back() == ')')
        return "vector.create" + std::string(payload);
    if (type == "function")
        return "(function(...) end) --[[observed " + observedComment(value) + "]]";
    if (type == "table")
        return "{} --[[observed " + observedComment(value) + "]]";

    return "nil --[[observed " + observedComment(value) + "]]";
}

std::string autonomousValueExpression(std::string_view value)
{
    const std::size_t separator = value.find(':');
    if (separator == std::string_view::npos)
        return "nil";

    const std::string_view type = value.substr(0, separator);
    const std::string_view payload = value.substr(separator + 1);
    if (type == "nil")
        return "nil";
    if (type == "boolean")
        return payload == "true" ? "true" : "false";
    if (type == "integer")
        return std::string(payload);
    if (type == "number")
    {
        if (payload == "inf" || payload == "+inf" || payload == "infinity" || payload == "+infinity")
            return "(1/0)";
        if (payload == "-inf" || payload == "-infinity")
            return "(-1/0)";
        if (payload == "nan" || payload == "-nan")
            return "(0/0)";
        return std::string(payload);
    }
    if (type == "string" && payload.size() >= 2 && payload.front() == '"' && payload.back() == '"')
        return std::string(payload);
    if (type == "vector" && payload.size() >= 2 && payload.front() == '(' && payload.back() == ')')
        return "vector.create" + std::string(payload);
    if (type == "table")
        return "{}";
    if (type == "function")
        return "function(...) end";
    return "nil";
}

bool autonomousIdentifier(std::string_view text)
{
    if (text.empty() || !(std::isalpha(static_cast<unsigned char>(text.front())) || text.front() == '_'))
        return false;
    if (!std::all_of(text.begin() + 1, text.end(), [](unsigned char ch) {
        return std::isalnum(ch) || ch == '_';
    }))
    {
        return false;
    }
    constexpr std::array<std::string_view, 21> keywords{
        "and", "break", "continue", "do", "else", "elseif", "end", "export",
        "false", "for", "function", "if", "in", "local", "nil", "not", "or",
        "repeat", "return", "then", "true",
    };
    return std::find(keywords.begin(), keywords.end(), text) == keywords.end();
}

bool autonomousReservedLocal(std::string_view text)
{
    constexpr std::array<std::string_view, 42> names{
        "_G", "assert", "bit32", "buffer", "collectgarbage", "coroutine",
        "debug", "error", "game", "gcinfo", "getfenv", "getmetatable",
        "Instance", "ipairs", "loadstring", "math", "newproxy", "next",
        "os", "pairs", "pcall", "print", "rawequal", "rawget", "rawset",
        "select", "setfenv", "setmetatable", "string", "table", "task",
        "tonumber", "tostring", "type", "typeof", "unpack", "utf8", "vector",
        "warn", "xpcall", "require", "shared",
    };
    if (std::find(names.begin(), names.end(), text) != names.end())
        return true;
    return text.size() > 4 && text.starts_with("ar_v") &&
        std::all_of(text.begin() + 4, text.end(), [](unsigned char ch) {
            return std::isdigit(ch);
        });
}

std::string pointerText(const void* pointer)
{
    std::ostringstream out;
    out << "0x" << std::hex << reinterpret_cast<std::uintptr_t>(pointer);
    return out.str();
}

std::string stringFromTString(const TString* string)
{
    if (!string)
        return {};

    return std::string(getstr(string), string->len);
}

std::string typeName(int type)
{
    switch (type)
    {
    case LUA_TNIL: return "nil";
    case LUA_TBOOLEAN: return "boolean";
    case LUA_TLIGHTUSERDATA: return "lightuserdata";
    case LUA_TNUMBER: return "number";
    case LUA_TINTEGER: return "integer";
    case LUA_TVECTOR: return "vector";
    case LUA_TSTRING: return "string";
    case LUA_TTABLE: return "table";
    case LUA_TFUNCTION: return "function";
    case LUA_TUSERDATA: return "userdata";
    case LUA_TTHREAD: return "thread";
    case LUA_TBUFFER: return "buffer";
    case LUA_TCLASS: return "class";
    case LUA_TOBJECT: return "object";
    default: return "type#" + std::to_string(type);
    }
}

std::string valueIdentity(const TValue* value)
{
    if (!value)
        return "invalid";

    std::ostringstream out;
    out << value->tt << ':';

    switch (value->tt)
    {
    case LUA_TNIL:
        out << "nil";
        break;
    case LUA_TBOOLEAN:
        out << value->value.b;
        break;
    case LUA_TNUMBER:
    {
        std::uint64_t bits = 0;
        static_assert(sizeof(bits) == sizeof(value->value.n));
        std::memcpy(&bits, &value->value.n, sizeof(bits));
        out << std::hex << bits;
        break;
    }
    case LUA_TINTEGER:
        out << value->value.l;
        break;
    case LUA_TLIGHTUSERDATA:
        out << pointerText(value->value.p) << ':' << value->extra[0];
        break;
#if LUA_VECTOR_DOUBLE == 0
    case LUA_TVECTOR:
    {
        const LUA_VECTOR_TYPE* vector = vvalue(value);
        for (int i = 0; i < LUA_VECTOR_SIZE; ++i)
            out << std::setprecision(9) << vector[i] << ',';
        break;
    }
#endif
    default:
        out << pointerText(value->value.gc);
        break;
    }

    return out.str();
}

std::string functionDescription(const Closure* closure)
{
    if (!closure)
        return "function@null";

    std::ostringstream out;
    out << (closure->isC ? "C-function" : "Luau-function") << '@' << pointerText(closure);

    if (closure->isC)
    {
        if (closure->c.debugname)
            out << '<' << closure->c.debugname << '>';
    }
    else if (closure->l.p)
    {
        if (closure->l.p->debugname)
            out << '<' << escapeText(stringFromTString(closure->l.p->debugname), 100) << '>';
        else if (closure->l.p->source)
            out << '<' << escapeText(stringFromTString(closure->l.p->source), 100) << '>';
    }

    return out.str();
}

std::string formatValue(const TValue* value)
{
    if (!value)
        return "<invalid>";

    std::ostringstream out;
    out << typeName(value->tt) << ':';

    switch (value->tt)
    {
    case LUA_TNIL:
        out << "nil";
        break;
    case LUA_TBOOLEAN:
        out << (value->value.b ? "true" : "false");
        break;
    case LUA_TNUMBER:
        out << std::setprecision(17) << value->value.n;
        break;
    case LUA_TINTEGER:
        out << value->value.l;
        break;
    case LUA_TLIGHTUSERDATA:
        out << pointerText(value->value.p) << " tag=" << value->extra[0];
        break;
    case LUA_TSTRING:
        out << '"' << escapeText(std::string_view(svalue(value), tsvalue(value)->len)) << '"';
        break;
    case LUA_TFUNCTION:
        out << functionDescription(clvalue(value));
        break;
    case LUA_TTABLE:
        out << pointerText(hvalue(value)) << " array=" << hvalue(value)->sizearray << " hash=2^" << int(hvalue(value)->lsizenode);
        break;
    case LUA_TUSERDATA:
        out << pointerText(uvalue(value)) << " tag=" << int(uvalue(value)->tag) << " bytes=" << uvalue(value)->len;
        break;
    case LUA_TTHREAD:
        out << pointerText(thvalue(value));
        break;
    case LUA_TBUFFER:
        out << pointerText(bufvalue(value)) << " bytes=" << bufvalue(value)->len;
        break;
#if LUA_VECTOR_DOUBLE == 0
    case LUA_TVECTOR:
    {
        const LUA_VECTOR_TYPE* vector = vvalue(value);
        out << '(';
        for (int i = 0; i < LUA_VECTOR_SIZE; ++i)
        {
            if (i)
                out << ", ";
            out << std::setprecision(9) << vector[i];
        }
        out << ')';
        break;
    }
#else
    case LUA_TVECTOR:
    {
        const LUA_VECTOR_TYPE* vector = vvalue(value);
        out << '(';
        for (int i = 0; i < LUA_VECTOR_SIZE; ++i)
        {
            if (i)
                out << ", ";
            out << std::setprecision(17) << vector[i];
        }
        out << ')';
        break;
    }
#endif
    default:
        out << pointerText(value->value.gc);
        break;
    }

    return out.str();
}

RegisterSnapshot snapshotValue(const TValue* value)
{
    return {formatValue(value), valueIdentity(value)};
}

std::string constantString(const Proto* proto, int index)
{
    if (!proto || index < 0 || index >= proto->sizek)
        return "<bad-constant:" + std::to_string(index) + '>';

    const TValue* value = &proto->k[index];
    if (!ttisstring(value))
        return "<non-string-constant:" + std::to_string(index) + '>';

    return std::string(svalue(value), tsvalue(value)->len);
}

std::string constantDescription(const Proto* proto, int index)
{
    if (!proto || index < 0 || index >= proto->sizek)
        return "K?" + std::to_string(index);

    return "K" + std::to_string(index) + '=' + formatValue(&proto->k[index]);
}

std::string decodeImportPath(const Proto* proto, std::uint32_t auxiliary)
{
    const unsigned count = auxiliary >> 30;
    if (count < 1 || count > 3)
        return "<bad-import>";

    const std::array<unsigned, 3> indices = {
        (auxiliary >> 20) & 1023u,
        (auxiliary >> 10) & 1023u,
        auxiliary & 1023u,
    };

    std::ostringstream out;
    for (unsigned i = 0; i < count; ++i)
    {
        if (i)
            out << '.';
        out << constantString(proto, static_cast<int>(indices[i]));
    }
    return out.str();
}

std::string_view builtinName(int id)
{
    // LuauBuiltinFunction is an ABI-like bytecode enum. This table deliberately
    // follows the exact order in Luau 0.731's Common/include/Luau/Bytecode.h.
    static constexpr std::array<std::string_view, 133> names = {
        "<none>",
        "assert",
        "math.abs", "math.acos", "math.asin", "math.atan2", "math.atan", "math.ceil", "math.cosh", "math.cos",
        "math.deg", "math.exp", "math.floor", "math.fmod", "math.frexp", "math.ldexp", "math.log10", "math.log",
        "math.max", "math.min", "math.modf", "math.pow", "math.rad", "math.sinh", "math.sin", "math.sqrt", "math.tanh", "math.tan",
        "bit32.arshift", "bit32.band", "bit32.bnot", "bit32.bor", "bit32.bxor", "bit32.btest", "bit32.extract",
        "bit32.lrotate", "bit32.lshift", "bit32.replace", "bit32.rrotate", "bit32.rshift",
        "type",
        "string.byte", "string.char", "string.len",
        "typeof",
        "string.sub",
        "math.clamp", "math.sign", "math.round",
        "rawset", "rawget", "rawequal",
        "table.insert", "table.unpack",
        "vector",
        "bit32.countlz", "bit32.countrz",
        "select",
        "rawlen",
        "bit32.extract",
        "getmetatable", "setmetatable",
        "tonumber", "tostring",
        "bit32.byteswap",
        "buffer.readi8", "buffer.readu8", "buffer.writeu8",
        "buffer.readi16", "buffer.readu16", "buffer.writeu16",
        "buffer.readi32", "buffer.readu32", "buffer.writeu32",
        "buffer.readf32", "buffer.writef32", "buffer.readf64", "buffer.writef64",
        "vector.magnitude", "vector.normalize", "vector.cross", "vector.dot", "vector.floor", "vector.ceil", "vector.abs", "vector.sign",
        "vector.clamp", "vector.min", "vector.max",
        "math.lerp", "vector.lerp",
        "math.isnan", "math.isinf", "math.isfinite",
        "integer.create", "integer.tonumber", "integer.neg", "integer.add", "integer.sub", "integer.mul", "integer.div",
        "integer.min", "integer.max", "integer.rem", "integer.idiv", "integer.udiv", "integer.urem", "integer.mod", "integer.clamp",
        "integer.band", "integer.bor", "integer.bnot", "integer.bxor",
        "integer.lt", "integer.le", "integer.ult", "integer.ule", "integer.gt", "integer.ge", "integer.ugt", "integer.uge",
        "integer.lshift", "integer.rshift", "integer.arshift", "integer.lrotate", "integer.rrotate", "integer.extract", "integer.btest",
        "integer.countrz", "integer.countlz", "integer.bswap",
        "buffer.readinteger", "buffer.writeinteger",
    };

    return id >= 0 && id < static_cast<int>(names.size()) ? names[static_cast<std::size_t>(id)] : std::string_view{};
}

const char* opcodeName(int opcode)
{
    switch (opcode)
    {
    case LOP_NOP: return "NOP";
    case LOP_BREAK: return "BREAK";
    case LOP_LOADNIL: return "LOADNIL";
    case LOP_LOADB: return "LOADB";
    case LOP_LOADN: return "LOADN";
    case LOP_LOADK: return "LOADK";
    case LOP_MOVE: return "MOVE";
    case LOP_GETGLOBAL: return "GETGLOBAL";
    case LOP_SETGLOBAL: return "SETGLOBAL";
    case LOP_GETUPVAL: return "GETUPVAL";
    case LOP_SETUPVAL: return "SETUPVAL";
    case LOP_CLOSEUPVALS: return "CLOSEUPVALS";
    case LOP_GETIMPORT: return "GETIMPORT";
    case LOP_GETTABLE: return "GETTABLE";
    case LOP_SETTABLE: return "SETTABLE";
    case LOP_GETTABLEKS: return "GETTABLEKS";
    case LOP_SETTABLEKS: return "SETTABLEKS";
    case LOP_GETTABLEN: return "GETTABLEN";
    case LOP_SETTABLEN: return "SETTABLEN";
    case LOP_NEWCLOSURE: return "NEWCLOSURE";
    case LOP_NAMECALL: return "NAMECALL";
    case LOP_CALL: return "CALL";
    case LOP_RETURN: return "RETURN";
    case LOP_JUMP: return "JUMP";
    case LOP_JUMPBACK: return "JUMPBACK";
    case LOP_JUMPIF: return "JUMPIF";
    case LOP_JUMPIFNOT: return "JUMPIFNOT";
    case LOP_JUMPIFEQ: return "JUMPIFEQ";
    case LOP_JUMPIFLE: return "JUMPIFLE";
    case LOP_JUMPIFLT: return "JUMPIFLT";
    case LOP_JUMPIFNOTEQ: return "JUMPIFNOTEQ";
    case LOP_JUMPIFNOTLE: return "JUMPIFNOTLE";
    case LOP_JUMPIFNOTLT: return "JUMPIFNOTLT";
    case LOP_ADD: return "ADD";
    case LOP_SUB: return "SUB";
    case LOP_MUL: return "MUL";
    case LOP_DIV: return "DIV";
    case LOP_MOD: return "MOD";
    case LOP_POW: return "POW";
    case LOP_ADDK: return "ADDK";
    case LOP_SUBK: return "SUBK";
    case LOP_MULK: return "MULK";
    case LOP_DIVK: return "DIVK";
    case LOP_MODK: return "MODK";
    case LOP_POWK: return "POWK";
    case LOP_AND: return "AND";
    case LOP_OR: return "OR";
    case LOP_ANDK: return "ANDK";
    case LOP_ORK: return "ORK";
    case LOP_CONCAT: return "CONCAT";
    case LOP_NOT: return "NOT";
    case LOP_MINUS: return "MINUS";
    case LOP_LENGTH: return "LENGTH";
    case LOP_NEWTABLE: return "NEWTABLE";
    case LOP_DUPTABLE: return "DUPTABLE";
    case LOP_SETLIST: return "SETLIST";
    case LOP_FORNPREP: return "FORNPREP";
    case LOP_FORNLOOP: return "FORNLOOP";
    case LOP_FORGLOOP: return "FORGLOOP";
    case LOP_FORGPREP_INEXT: return "FORGPREP_INEXT";
    case LOP_FASTCALL3: return "FASTCALL3";
    case LOP_FORGPREP_NEXT: return "FORGPREP_NEXT";
    case LOP_NATIVECALL: return "NATIVECALL";
    case LOP_GETVARARGS: return "GETVARARGS";
    case LOP_DUPCLOSURE: return "DUPCLOSURE";
    case LOP_PREPVARARGS: return "PREPVARARGS";
    case LOP_LOADKX: return "LOADKX";
    case LOP_JUMPX: return "JUMPX";
    case LOP_FASTCALL: return "FASTCALL";
    case LOP_COVERAGE: return "COVERAGE";
    case LOP_CAPTURE: return "CAPTURE";
    case LOP_SUBRK: return "SUBRK";
    case LOP_DIVRK: return "DIVRK";
    case LOP_FASTCALL1: return "FASTCALL1";
    case LOP_FASTCALL2: return "FASTCALL2";
    case LOP_FASTCALL2K: return "FASTCALL2K";
    case LOP_FORGPREP: return "FORGPREP";
    case LOP_JUMPXEQKNIL: return "JUMPXEQKNIL";
    case LOP_JUMPXEQKB: return "JUMPXEQKB";
    case LOP_JUMPXEQKN: return "JUMPXEQKN";
    case LOP_JUMPXEQKS: return "JUMPXEQKS";
    case LOP_IDIV: return "IDIV";
    case LOP_IDIVK: return "IDIVK";
    case LOP_GETUDATAKS: return "GETUDATAKS";
    case LOP_SETUDATAKS: return "SETUDATAKS";
    case LOP_NAMECALLUDATA: return "NAMECALLUDATA";
    case LOP_NEWCLASSMEMBER: return "NEWCLASSMEMBER";
    case LOP_CALLFB: return "CALLFB";
    case LOP_CMPPROTO: return "CMPPROTO";
    default: return "UNKNOWN";
    }
}

bool isAutonomousConditionalOpcode(int opcode)
{
    switch (opcode)
    {
    case LOP_JUMPIF:
    case LOP_JUMPIFNOT:
    case LOP_JUMPIFEQ:
    case LOP_JUMPIFLE:
    case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ:
    case LOP_JUMPIFNOTLE:
    case LOP_JUMPIFNOTLT:
    case LOP_JUMPXEQKNIL:
    case LOP_JUMPXEQKB:
    case LOP_JUMPXEQKN:
    case LOP_JUMPXEQKS:
        return true;
    default:
        return false;
    }
}

bool isAutonomousStructuralOpcode(int opcode)
{
    if (isAutonomousConditionalOpcode(opcode))
        return true;

    switch (opcode)
    {
    case LOP_JUMP:
    case LOP_JUMPBACK:
    case LOP_JUMPX:
    case LOP_FORNPREP:
    case LOP_FORNLOOP:
    case LOP_FORGPREP:
    case LOP_FORGPREP_INEXT:
    case LOP_FORGPREP_NEXT:
    case LOP_FORGLOOP:
    case LOP_NEWCLOSURE:
    case LOP_DUPCLOSURE:
    case LOP_CAPTURE:
    case LOP_CLOSEUPVALS:
    case LOP_PREPVARARGS:
    case LOP_RETURN:
        return true;
    default:
        return false;
    }
}

bool isMathSymbolizationOpcode(int opcode)
{
    switch (opcode)
    {
    case LOP_ADD: case LOP_SUB: case LOP_MUL: case LOP_DIV: case LOP_MOD: case LOP_POW:
    case LOP_IDIV: case LOP_ADDK: case LOP_SUBK: case LOP_MULK: case LOP_DIVK:
    case LOP_MODK: case LOP_POWK: case LOP_IDIVK: case LOP_SUBRK: case LOP_DIVRK:
    case LOP_MINUS:
        return true;
    default:
        return false;
    }
}

bool isMathNativePath(std::string_view path)
{
    static constexpr std::array<std::string_view, 4> prefixes{
        "math.",
        "bit32.",
        "bit.",
        "vector.",
    };
    return std::any_of(prefixes.begin(), prefixes.end(), [&](std::string_view prefix) {
        return path.starts_with(prefix);
    });
}

std::string opcodeText(std::uint32_t instruction)
{
    const int opcode = LUAU_INSN_OP(instruction);
    std::ostringstream out;
    out << opcodeName(opcode) << " A=" << LUAU_INSN_A(instruction)
        << " B=" << LUAU_INSN_B(instruction)
        << " C=" << LUAU_INSN_C(instruction)
        << " D=" << LUAU_INSN_D(instruction);
    if (std::string_view(opcodeName(opcode)) == "UNKNOWN")
        out << " opcode=" << opcode;
    return out.str();
}

Proto* frameProto(const CallInfo* frame)
{
    if (!frame || !frame->func || !ttisfunction(frame->func))
        return nullptr;

    // The function slot is authoritative for both configurations of Luau's
    // internal LuauCIProto feature flag. CallInfo::p is only a fallback; it is
    // not assumed to be initialized in every private-VM configuration.
    Closure* closure = clvalue(frame->func);
    if (closure && !closure->isC && closure->l.p)
        return closure->l.p;

    return frame->p;
}

std::string protoName(const Proto* proto)
{
    if (!proto)
        return "<C-frame>";
    if (proto->debugname)
        return stringFromTString(proto->debugname);
    if (proto->source)
        return stringFromTString(proto->source);
    return "<anonymous>";
}

[[maybe_unused]] std::string localName(const Proto* proto, int pc, int reg)
{
    if (!proto || !proto->locvars)
        return {};

    for (int i = proto->sizelocvars - 1; i >= 0; --i)
    {
        const LocVar& local = proto->locvars[i];
        if (local.reg == reg && pc >= local.startpc && pc < local.endpc && local.varname)
            return stringFromTString(local.varname);
    }

    return {};
}

std::optional<std::ptrdiff_t> stackSlotIndex(const lua_State* thread, const TValue* slot, bool allowEnd = false)
{
    if (!thread || !thread->stack || !thread->stack_last || !slot)
        return std::nullopt;

    const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(thread->stack);
    const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(thread->stack_last);
    const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(slot);
    if (end < begin || address < begin || address > end || (!allowEnd && address == end))
        return std::nullopt;

    const std::uintptr_t bytes = address - begin;
    if (bytes % sizeof(TValue) != 0)
        return std::nullopt;

    return static_cast<std::ptrdiff_t>(bytes / sizeof(TValue));
}

bool readableStackSlot(const lua_State* thread, const TValue* slot)
{
    return stackSlotIndex(thread, slot, false).has_value();
}

int activeFrameSlots(const lua_State* thread, const CallInfo* frame)
{
    if (!thread || !frame || !frame->base)
        return 0;

    const std::optional<std::ptrdiff_t> base = stackSlotIndex(thread, frame->base, false);
    const std::optional<std::ptrdiff_t> top = stackSlotIndex(thread, thread->top, true);
    if (!base || !top || *top < *base)
        return 0;

    const std::ptrdiff_t count = *top - *base;
    return count > std::numeric_limits<int>::max() ? std::numeric_limits<int>::max() : static_cast<int>(count);
}

[[maybe_unused]] std::vector<RegisterSnapshot> snapshotRegisters(const lua_State* thread, const CallInfo* frame)
{
    std::vector<RegisterSnapshot> result;
    Proto* proto = frameProto(frame);
    if (!thread || !frame || !proto || !frame->base)
        return result;

    result.reserve(proto->maxstacksize);
    for (int reg = 0; reg < proto->maxstacksize; ++reg)
    {
        const TValue* value = frame->base + reg;
        if (readableStackSlot(thread, value))
            result.push_back(snapshotValue(value));
        else
            result.push_back({"<unavailable>", "unavailable:" + std::to_string(reg)});
    }
    return result;
}


ValueFingerprint fingerprintValue(const TValue* value)
{
    ValueFingerprint result;
    if (!value)
        return result;

    result.type = value->tt;
    switch (value->tt)
    {
    case LUA_TNIL:
        break;
    case LUA_TBOOLEAN:
        result.first = static_cast<std::uint64_t>(value->value.b);
        break;
    case LUA_TNUMBER:
        std::memcpy(&result.first, &value->value.n, sizeof(result.first));
        break;
    case LUA_TINTEGER:
        result.first = static_cast<std::uint64_t>(value->value.l);
        break;
    case LUA_TLIGHTUSERDATA:
        result.first = reinterpret_cast<std::uintptr_t>(value->value.p);
        result.second = value->extra[0];
        break;
#if LUA_VECTOR_DOUBLE == 0
    case LUA_TVECTOR:
    {
        const LUA_VECTOR_TYPE* vector = vvalue(value);
        std::uint64_t hash = 1469598103934665603ull;
        for (int i = 0; i < LUA_VECTOR_SIZE; ++i)
        {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &vector[i], sizeof(bits));
            hash ^= bits;
            hash *= 1099511628211ull;
        }
        result.first = hash;
        break;
    }
#endif
    default:
        result.first = reinterpret_cast<std::uintptr_t>(value->value.gc);
        break;
    }
    return result;
}

std::string fingerprintText(const ValueFingerprint& value)
{
    std::ostringstream out;
    out << value.type << ':' << std::hex << value.first;
    if (value.second)
        out << ':' << value.second;
    return out.str();
}

std::optional<std::int64_t> fingerprintInteger(const ValueFingerprint& value)
{
    if (value.type == LUA_TINTEGER)
        return static_cast<std::int64_t>(value.first);
    if (value.type != LUA_TNUMBER)
        return std::nullopt;

    double number = 0.0;
    static_assert(sizeof(number) == sizeof(value.first));
    std::memcpy(&number, &value.first, sizeof(number));
    if (!std::isfinite(number) || std::trunc(number) != number ||
        number < static_cast<double>(std::numeric_limits<std::int64_t>::min()) ||
        number > static_cast<double>(std::numeric_limits<std::int64_t>::max()))
    {
        return std::nullopt;
    }
    return static_cast<std::int64_t>(number);
}

ValueFingerprint canonicalVmTableKey(ValueFingerprint value)
{
    if (const std::optional<std::int64_t> integer = fingerprintInteger(value))
    {
        value.type = LUA_TINTEGER;
        value.first = static_cast<std::uint64_t>(*integer);
        value.second = 0;
    }
    return value;
}

std::optional<std::string> vmScalarLiteral(const ValueFingerprint& value)
{
    switch (value.type)
    {
    case LUA_TNIL:
        return std::string{"nil"};
    case LUA_TBOOLEAN:
        return std::string{value.first != 0 ? "true" : "false"};
    case LUA_TINTEGER:
        return std::to_string(static_cast<std::int64_t>(value.first));
    case LUA_TNUMBER:
    {
        double number = 0.0;
        std::memcpy(&number, &value.first, sizeof(number));
        if (std::isnan(number))
            return std::string{"(0/0)"};
        if (std::isinf(number))
            return std::string{number < 0 ? "(-1/0)" : "(1/0)"};
        std::ostringstream out;
        out << std::setprecision(17) << number;
        return out.str();
    }
    default:
        return std::nullopt;
    }
}


void snapshotFingerprints(std::vector<ValueFingerprint>& result, const lua_State* thread,
    const CallInfo* frame)
{
    Proto* proto = frameProto(frame);
    if (!thread || !frame || !proto || !frame->base)
    {
        result.clear();
        return;
    }

    result.resize(proto->maxstacksize);
    for (int reg = 0; reg < proto->maxstacksize; ++reg)
    {
        const TValue* value = frame->base + reg;
        result[reg] = readableStackSlot(thread, value)
            ? fingerprintValue(value)
            : ValueFingerprint{};
    }
}

void addUnique(std::vector<int>& values, int value, int limit)
{
    if (value < 0 || value >= limit)
        return;
    if (std::find(values.begin(), values.end(), value) == values.end())
        values.push_back(value);
}

void decodeUsage(Usage& usage, std::uint32_t instruction, std::uint32_t auxiliary,
    int registerCount, int activeSlots)
{
    usage.reads.clear();
    usage.writes.clear();
    const int opcode = LUAU_INSN_OP(instruction);
    const int a = LUAU_INSN_A(instruction);
    const int b = LUAU_INSN_B(instruction);
    const int c = LUAU_INSN_C(instruction);
    auto read = [&](int reg) { addUnique(usage.reads, reg, registerCount); };
    auto write = [&](int reg) { addUnique(usage.writes, reg, registerCount); };
    auto readRange = [&](int first, int count) {
        for (int i = 0; i < count; ++i)
            read(first + i);
    };
    auto writeRange = [&](int first, int count) {
        for (int i = 0; i < count; ++i)
            write(first + i);
    };

    switch (opcode)
    {
    case LOP_LOADNIL: case LOP_LOADB: case LOP_LOADN: case LOP_LOADK: case LOP_LOADKX:
    case LOP_NEWCLOSURE: case LOP_DUPCLOSURE: case LOP_NEWTABLE: case LOP_DUPTABLE:
        write(a); break;
    case LOP_MOVE:
        read(b); write(a); break;
    case LOP_GETGLOBAL: case LOP_GETIMPORT: case LOP_GETUPVAL:
        write(a); break;
    case LOP_SETGLOBAL: case LOP_SETUPVAL:
        read(a); break;
    case LOP_CLOSEUPVALS:
        readRange(a, std::max(0, registerCount - a)); break;
    case LOP_GETTABLE:
        read(b); read(c); write(a); break;
    case LOP_SETTABLE:
        read(a); read(b); read(c); break;
    case LOP_GETTABLEKS: case LOP_GETUDATAKS:
        read(b); write(a); break;
    case LOP_SETTABLEKS: case LOP_SETUDATAKS:
        read(a); read(b); break;
    case LOP_GETTABLEN:
        read(b); write(a); break;
    case LOP_SETTABLEN:
        read(a); read(b); break;
    case LOP_NAMECALL: case LOP_NAMECALLUDATA:
        read(b); write(a); write(a + 1); break;
    case LOP_CALL: case LOP_CALLFB:
    {
        const int argc = b == 0 ? std::max(0, activeSlots - a - 1) : b - 1;
        // Dynamic-result CALLs are resolved from the post-call frame state.
        // Pre-call active slots contain the function and arguments and must not
        // be interpreted as return registers.
        const int retc = c == 0 ? 0 : c - 1;
        read(a);
        readRange(a + 1, argc);
        writeRange(a, retc);
        break;
    }
    case LOP_RETURN:
        readRange(a, b == 0 ? std::max(0, activeSlots - a) : b - 1); break;
    case LOP_JUMPIF: case LOP_JUMPIFNOT:
    case LOP_JUMPXEQKNIL: case LOP_JUMPXEQKB: case LOP_JUMPXEQKN: case LOP_JUMPXEQKS:
        read(a); break;
    case LOP_JUMPIFEQ: case LOP_JUMPIFLE: case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ: case LOP_JUMPIFNOTLE: case LOP_JUMPIFNOTLT:
        read(a); read(static_cast<int>(auxiliary & 0xffu)); break;
    case LOP_ADD: case LOP_SUB: case LOP_MUL: case LOP_DIV: case LOP_MOD: case LOP_POW:
    case LOP_AND: case LOP_OR: case LOP_IDIV:
        read(b); read(c); write(a); break;
    case LOP_ADDK: case LOP_SUBK: case LOP_MULK: case LOP_DIVK: case LOP_MODK: case LOP_POWK:
    case LOP_ANDK: case LOP_ORK: case LOP_IDIVK:
        read(b); write(a); break;
    case LOP_SUBRK: case LOP_DIVRK:
        read(c); write(a); break;
    case LOP_CONCAT:
        readRange(b, std::max(0, c - b + 1)); write(a); break;
    case LOP_NOT: case LOP_MINUS: case LOP_LENGTH:
        read(b); write(a); break;
    case LOP_SETLIST:
    {
        read(a);
        const int count = c == 0 ? std::max(0, activeSlots - b) : c - 1;
        readRange(b, count);
        break;
    }
    case LOP_FORNPREP:
        // Normal numeric-loop preparation only validates/branches on
        // limit, step, and index. Slow-path numeric conversion is detected
        // from the post-state by finalizeInstruction.
        read(a); read(a + 1); read(a + 2); break;
    case LOP_FORNLOOP:
        // Luau writes only the updated internal index (A+2 = old index + step).
        read(a); read(a + 1); read(a + 2); write(a + 2); break;
    case LOP_FORGPREP: case LOP_FORGPREP_INEXT: case LOP_FORGPREP_NEXT:
        read(a); read(a + 1); read(a + 2); write(a + 2); break;
    case LOP_FORGLOOP:
    {
        read(a); read(a + 1); read(a + 2);
        const int count = static_cast<int>(auxiliary & 0xffu);
        writeRange(a + 2, std::max(1, count + 1));
        break;
    }
    case LOP_GETVARARGS:
        writeRange(a, b == 0 ? std::max(0, activeSlots - a) : b - 1); break;
    case LOP_FASTCALL:
        break;
    case LOP_FASTCALL1:
        read(b); break;
    case LOP_FASTCALL2:
        read(b); read(static_cast<int>(auxiliary & 0xffu)); break;
    case LOP_FASTCALL2K:
        read(b); break;
    case LOP_FASTCALL3:
        read(b); read(static_cast<int>(LUAU_INSN_AUX_A(auxiliary))); read(static_cast<int>(LUAU_INSN_AUX_B(auxiliary))); break;
    case LOP_CAPTURE:
        if (a == 0 || a == 2)
            read(b);
        break;
    case LOP_NEWCLASSMEMBER:
        read(b); write(a); break;
    case LOP_CMPPROTO:
        read(a); read(b); write(a); break;
    default:
        break;
    }

    // addUnique preserves bytecode operand order. That order is semantically
    // significant for autonomous history: the first operand is the main
    // lineage and subsequent operands are depth-counted side branches.
}

bool capturesOpaqueRuntimeResult(int opcode)
{
    switch (opcode)
    {
    case LOP_GETGLOBAL:
    case LOP_GETIMPORT:
    case LOP_GETUPVAL:
    case LOP_GETTABLE:
    case LOP_GETTABLEKS:
    case LOP_GETUDATAKS:
    case LOP_GETTABLEN:
    case LOP_NAMECALL:
    case LOP_NAMECALLUDATA:
    case LOP_CALL:
    case LOP_CALLFB:
    case LOP_FASTCALL:
    case LOP_FASTCALL1:
    case LOP_FASTCALL2:
    case LOP_FASTCALL2K:
    case LOP_FASTCALL3:
    case LOP_GETVARARGS:
    case LOP_CONCAT:
    case LOP_LENGTH:
    case LOP_FORGLOOP:
    case LOP_NEWCLASSMEMBER:
    case LOP_CMPPROTO:
        return true;
    default:
        return false;
    }
}

bool capturesAllRuntimeResultKinds(int opcode)
{
    switch (opcode)
    {
    case LOP_CALL:
    case LOP_CALLFB:
    case LOP_FASTCALL:
    case LOP_FASTCALL1:
    case LOP_FASTCALL2:
    case LOP_FASTCALL2K:
    case LOP_FASTCALL3:
    case LOP_GETVARARGS:
    case LOP_CONCAT:
    case LOP_LENGTH:
    case LOP_FORGLOOP:
    case LOP_NEWCLASSMEMBER:
    case LOP_CMPPROTO:
        return true;
    default:
        return false;
    }
}

bool symbolUnsuppressed(const Symbol& symbol)
{
    return !symbol.empty() && !symbol.suppressed;
}

} // namespace


struct LuauSymbolizer::Impl
{
    struct RuntimeValueSiteKey
    {
        std::uint32_t functionIndex = 0;
        std::uint32_t programCounter = 0;
        std::uint32_t registerIndex = 0;
        medal::RuntimeValueKind kind = medal::RuntimeValueKind::Nil;

        bool operator==(const RuntimeValueSiteKey&) const = default;
    };

    struct RuntimeValueSiteKeyHash
    {
        std::size_t operator()(const RuntimeValueSiteKey& value) const noexcept
        {
            std::size_t seed = value.functionIndex;
            auto mix = [&](std::uint64_t part) {
                seed ^= static_cast<std::size_t>(
                    part + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2)
                );
            };
            mix(value.programCounter);
            mix(value.registerIndex);
            mix(static_cast<std::uint8_t>(value.kind));
            return seed;
        }
    };

    struct RuntimeValueEvidenceKey
    {
        RuntimeValueSiteKey site;
        std::uint64_t payload = 0;

        bool operator==(const RuntimeValueEvidenceKey&) const = default;
    };

    struct RuntimeValueEvidenceKeyHash
    {
        std::size_t operator()(const RuntimeValueEvidenceKey& value) const noexcept
        {
            std::size_t seed = RuntimeValueSiteKeyHash{}(value.site);
            seed ^= static_cast<std::size_t>(
                value.payload + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2)
            );
            return seed;
        }
    };

    static std::uint32_t runtimeValueEvidenceLimit(medal::RuntimeValueKind kind) noexcept
    {
        switch (kind)
        {
        case medal::RuntimeValueKind::String: return 4096;
        case medal::RuntimeValueKind::Table: return 64;
        default: return 256;
        }
    }

    explicit Impl(SymbolizerConfig configuration)
        : config(std::move(configuration))
        , ignoredGlobals(config.ignoredGlobals.begin(), config.ignoredGlobals.end())
        , autonomousSpillController(config.autonomousSpillFreeMemoryFloor)
        , registerWriteNodes(autonomousSpillController, "autonomous-write-nodes")
        , registerWriteSources(autonomousSpillController, "autonomous-write-edges")
        , tableLoadSnapshots(autonomousSpillController, "autonomous-table-loads")
        , vmNodeValueIdentities(autonomousSpillController, "devirtualization-node-identities")
        , vmTableAccesses(autonomousSpillController, "devirtualization-table-accesses")
        , vmBranches(autonomousSpillController, "devirtualization-branches")
        , vmReturns(autonomousSpillController, "devirtualization-returns")
        , vmReturnSources(autonomousSpillController, "devirtualization-return-sources")
        , vmClosureCaptures(autonomousSpillController, "devirtualization-closure-captures")
        , vmCapturedTableSlots(autonomousSpillController, "devirtualization-captured-table-slots")
        , vmNativeCalls(autonomousSpillController, "devirtualization-native-calls")
        , vmNativeCallOperands(autonomousSpillController, "devirtualization-native-call-operands")
        , vmNativeCallResults(autonomousSpillController, "devirtualization-native-call-results")
    {
        registerWriteNodes.push_back(RegisterWriteNode{});
        registerWriteSources.push_back(RegisterWriteSource{});
        tableLoadSnapshots.push_back(StoredTableLoadSnapshot{});
        vmNodeValueIdentities.push_back(ValueFingerprint{});
    }

    SymbolizerConfig config;
    std::unordered_set<std::string> ignoredGlobals;
    custom_luau_detail::AutonomousSpillController autonomousSpillController;
    custom_luau_detail::SpillableRecordList<RegisterWriteNode> registerWriteNodes;
    custom_luau_detail::SpillableRecordList<RegisterWriteSource> registerWriteSources;
    custom_luau_detail::SpillableRecordList<StoredTableLoadSnapshot> tableLoadSnapshots;
    // Kept out of RegisterWriteNode so ordinary autonomous --symbolize does
    // not pay per-node memory for identities needed only by --devirtualize.
    custom_luau_detail::SpillableRecordList<ValueFingerprint> vmNodeValueIdentities;
    custom_luau_detail::SpillableRecordList<VmTableAccess> vmTableAccesses;
    custom_luau_detail::SpillableRecordList<VmBranchRecord> vmBranches;
    custom_luau_detail::SpillableRecordList<VmReturnRecord> vmReturns;
    custom_luau_detail::SpillableRecordList<VmReturnSource> vmReturnSources;
    custom_luau_detail::SpillableRecordList<VmClosureCaptureRecord> vmClosureCaptures;
    custom_luau_detail::SpillableRecordList<VmCapturedTableSlotRecord> vmCapturedTableSlots;
    custom_luau_detail::SpillableRecordList<VmNativeCallRecord> vmNativeCalls;
    custom_luau_detail::SpillableRecordList<VmNativeCallOperandRecord> vmNativeCallOperands;
    custom_luau_detail::SpillableRecordList<std::uint32_t> vmNativeCallResults;
    std::unordered_map<VmTableSlotKey, std::uint32_t, VmTableSlotKeyHash>
        vmLatestTableSlotWrites;
    std::unordered_set<std::uint64_t> vmRecordedLuaCallSites;
    std::string outputBuffer;
    std::chrono::steady_clock::time_point nextOutputCommit{};
    std::unordered_map<lua_State*, ThreadTrace> threads;
    using TableSlotMap = std::unordered_map<std::string, Symbol>;
    TableSlotMap tableSlots;
    std::unordered_map<std::string, Symbol> globalSlots;
    std::unordered_map<std::string, Symbol> upvalueSlots;
    std::unordered_map<std::uint64_t, Symbol> symbolCatalog;
    std::unordered_map<std::string, ValueFingerprint> nativeGlobals;
    std::unordered_map<std::string, std::string> autonomousNativeValuePaths;
    bool nativeEnvironmentCaptured = false;

    std::uint64_t nextThreadId = 1;
    std::uint32_t nextFrameSerial = 1;
    std::uint64_t nextSymbolId = 1;
    std::uint64_t nextOutputLifetime = 1;
    std::uint64_t stepCallbacks = 0;
    std::uint64_t instructions = 0;
    std::uint64_t events = 0;
    std::uint64_t accessesLogged = 0;
    std::uint64_t transfersAccepted = 0;
    std::uint64_t transfersRejected = 0;
    std::uint64_t localsInvalidated = 0;
    std::uint64_t originTableSymbols = 0;
    std::uint64_t pairSymbolsCreated = 0;
    std::uint64_t vregSymbolsExpired = 0;
    std::uint64_t tableVregSymbolsExpired = 0;
    std::uint64_t vregReinforcements = 0;
    std::uint64_t tableVregReinforcements = 0;
    std::uint64_t outputReinforcedInstructions = 0;
    std::uint64_t outputNonReinforcedInstructions = 0;
    std::uint64_t concatSymbolizationEvents = 0;
    std::uint64_t mathSymbolizationEvents = 0;
    std::uint64_t variableCreationSymbols = 0;
    std::uint64_t variableCreationSymbolsExpired = 0;
    std::unordered_set<std::uint64_t> emittedSymbolDefinitions;
    bool active = false;
    bool wasTruncated = false;
    bool callbackFailed = false;
    std::string callbackFailure;
    std::string chunk;
    std::string compiledBytecode;
    std::vector<ReassemblyInstruction> reassemblyInstructions;
    std::vector<std::string> pureReassemblyInstructions;
    std::vector<FullDecompileInstructionRecord> fullDecompileInstructions;
    std::vector<RuntimeSymbolizationAnnotationRecord> fullDecompileSymbolizationAnnotations;
    std::vector<medal::RuntimeRegisterValue> fullDecompileRegisterValues;
    std::vector<std::string> fullDecompileValueStrings;
    std::unordered_map<std::string, std::uint64_t> fullDecompileValueStringIds;
    std::unordered_map<RuntimeValueSiteKey, std::uint32_t, RuntimeValueSiteKeyHash>
        fullDecompileRuntimeValueSiteCounts;
    std::unordered_set<RuntimeValueEvidenceKey, RuntimeValueEvidenceKeyHash>
        fullDecompileRuntimeValueEvidence;
    std::uint64_t runtimeValueObservationsDeduplicated = 0;
    std::uint64_t runtimeValueObservationsCapped = 0;
    std::unordered_set<std::uint64_t> segmentedInstructionKeys;
    mutable std::mutex segmentedDecompileMutex;
    std::vector<SegmentedInstructionRecord> segmentedInstructions;
    std::vector<SegmentedCallRecord> segmentedCalls;
    std::unordered_map<std::uint64_t, RuntimeCallHintRecord> runtimeCallHints;
    int finalStatus = 0;
    bool finalTimedOut = false;
    std::string finalError;

    // The background decompiler reads only the immutable compiled chunk, the
    // compact execution inventory, and lightweight metadata. These published
    // fields avoid racing over the large symbolic trace tables.
    mutable std::mutex decompileSnapshotMutex;
    std::atomic<std::uint64_t> publishedInstructionCount{0};
    std::atomic<std::uint32_t> publishedFlags{0};
    std::atomic<std::int32_t> publishedStatus{0};

    // Numeric/interned representation used by --backtrace while the VM runs.
    std::vector<std::string> strings{std::string{}};
    std::unordered_map<std::string, std::uint32_t> stringIds;
    std::vector<LocationKey> locations{LocationKey{}};
    std::unordered_map<LocationKey, std::uint32_t, LocationKeyHash> locationIds;
    std::vector<PathNode> paths{PathNode{}};
    std::vector<HistoryNode> histories{HistoryNode{}};
    std::unordered_map<std::uint32_t, std::uint32_t> destinationHistories;
    std::unordered_map<std::uint32_t, std::unordered_set<std::uint32_t>> destinationHistorySources;
    // Immutable, globally ordered register write graph. Index zero is null;
    // every register write appends one node and captures exact source versions.
    std::unordered_map<std::uint32_t, std::uint32_t> currentRegisterWrite;
    // Per-location counters give each register write the local index used by
    // exact-version edges (R2 write 1, R2 write 2, and so on).
    std::unordered_map<std::uint32_t, std::uint32_t> registerWriteCounts;
    std::unordered_map<ValueFingerprint, std::uint32_t, ValueFingerprintHash> autonomousTableStates;
    std::unordered_map<std::uint32_t, std::string> autonomousTerminalValues;
    std::unordered_map<std::uint32_t, AutonomousNamecallResolution> autonomousNamecalls;
    std::vector<AutonomousTrigger> autonomousTriggers;
    std::unordered_set<std::uint32_t> autonomousExecutedFunctions;
    // child prototype -> (encoded parent CALL location -> bounded callee
    // versions). This connects a selected child-side write back to the caller
    // instruction and closure/table slot that made that invocation possible.
    std::unordered_map<std::uint32_t,
        std::unordered_map<std::uint64_t, AutonomousLuaCallSite>> autonomousLuaCallSites;
    std::vector<AutonomousLuaCallEvent> autonomousLuaCalls;
    std::uint32_t autonomousEntryFunctionIndex =
        std::numeric_limits<std::uint32_t>::max();
    std::unordered_map<std::uint32_t, AutonomousClosureDefinition>
        autonomousClosureDefinitions;
    // Scope/control markers are collected sparsely by static bytecode
    // location. Branch flags use bit 0 for fallthrough and bit 1 for target.
    // Both containers are bounded by the compiled chunk, not execution count.
    std::unordered_set<std::uint64_t> autonomousStructuralLocations;
    std::unordered_map<std::uint64_t, std::uint8_t> autonomousObservedBranches;
    // Scope/control instructions are unconditional reconstruction roots once
    // their owning prototype is selected by a concrete event. Keep the first
    // and latest exact version observed for each operand register. This is
    // bounded by static (prototype, PC, register) sites rather than loop count,
    // while still retaining initializers and loop-carried updates needed to
    // render the original condition instead of an empty structural shell.
    std::unordered_map<std::uint64_t, std::vector<AutonomousStructuralOperandVersion>>
        autonomousStructuralOperands;
    std::vector<BacktraceInstruction> backtraceInstructions;
    std::vector<BacktraceRegisterState> backtraceRegisters;
    std::vector<TransferRecord> backtraceTransfers;
    std::vector<CallRecord> backtraceCalls;
    std::vector<CallArgumentRecord> backtraceCallArguments;

    void publishFlags() noexcept
    {
        std::uint32_t flags = 0;
        if (config.logAllInstructions) flags |= 1u << 0;
        if (wasTruncated) flags |= 1u << 1;
        if (finalTimedOut) flags |= 1u << 2;
        if (callbackFailed) flags |= 1u << 3;
        publishedFlags.store(flags, std::memory_order_release);
    }

    void appendOutput(std::string_view text)
    {
        if (!config.writeTextTrace)
            return;
        outputBuffer.append(text.data(), text.size());
    }

    static bool ensureParentDirectory(const std::filesystem::path& path)
    {
        if (path.parent_path().empty())
            return true;
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        return !error;
    }

    bool initializeOutputFile(const std::filesystem::path& path)
    {
        if (!ensureParentDirectory(path))
            return false;
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        return static_cast<bool>(stream);
    }

    void commitTextOutput()
    {
        if (!config.writeTextTrace || outputBuffer.empty())
            return;
        const std::filesystem::path path = config.outputPath;
        if (!ensureParentDirectory(path))
            return;
        std::ofstream stream(path, std::ios::binary | std::ios::app);
        if (!stream)
            return;
        stream.write(outputBuffer.data(), static_cast<std::streamsize>(outputBuffer.size()));
        stream.flush();
        if (stream)
            outputBuffer.clear();
    }

    ThreadTrace& threadTrace(lua_State* thread)
    {
        auto [iterator, inserted] = threads.try_emplace(thread);
        if (inserted)
            iterator->second.id = nextThreadId++;
        return iterator->second;
    }

    bool ignored(std::string_view name) const
    {
        return ignoredGlobals.find(std::string(name)) != ignoredGlobals.end();
    }

    bool ignoredPath(std::string_view path) const
    {
        if (ignored(path))
            return true;
        const std::size_t separator = path.find('.');
        return separator != std::string_view::npos && ignored(path.substr(0, separator));
    }

    bool retainVmNativeCall(std::string_view path) const
    {
        if (!config.virtualMachineAnalysisOnly || path.empty())
            return true;

        // Pure decoder helpers are concretized into their observed scalar or
        // string result.  Keeping a heap-heavy trigger for every string.byte,
        // bit32 operation, or conversion preserves the obfuscator rather than
        // the virtual program and is catastrophic on Luraph payloads.
        static constexpr std::array<std::string_view, 6> purePrefixes{
            "string.", "bit32.", "bit.", "utf8.", "buffer.", "vector.",
        };
        if (std::any_of(purePrefixes.begin(), purePrefixes.end(),
                [&](std::string_view prefix) { return path.starts_with(prefix); }))
        {
            // Formatting is normally application semantics and its argument
            // graph is exactly what a later print/log sink needs. Decoder
            // primitives such as string.byte/char/sub remain concretized so
            // Luraph's payload unpacker does not dominate the retained VM.
            return path == "string.format" || path == "string.gsub" ||
                path == "string.gmatch";
        }
        if (path.starts_with("math."))
            return path == "math.random" || path == "math.randomseed";

        static constexpr std::array<std::string_view, 13> pureFunctions{
            "type", "typeof", "tonumber", "tostring", "select", "unpack",
            "rawequal", "rawget", "getfenv", "getmetatable", "newproxy",
            "gcinfo", "collectgarbage",
        };
        return std::find(pureFunctions.begin(), pureFunctions.end(), path) ==
            pureFunctions.end();
    }

    bool retainVmLuaCallSite(std::uint32_t functionIndex, std::uint32_t pc)
    {
        if (!config.virtualMachineAnalysisOnly)
            return true;
        // A table-dispatch VM executes every virtual CALL through the same one
        // or two host CALL instructions.  Deduplicating by the host prototype
        // and pc therefore keeps only the first virtual call and silently
        // discards the rest of the payload.  VM analysis needs each concrete
        // invocation so post-processing can fold loop observations by virtual
        // pc after the instruction stream has been identified.
        (void)functionIndex;
        (void)pc;
        return true;
    }

    std::uint32_t internString(std::string_view text)
    {
        if (!config.writeBacktrace && !config.trackRegisterHistory)
            return 0;
        auto iterator = stringIds.find(std::string(text));
        if (iterator != stringIds.end())
            return iterator->second;
        const std::uint32_t id = static_cast<std::uint32_t>(strings.size());
        strings.emplace_back(text);
        stringIds.emplace(strings.back(), id);
        return id;
    }

    std::uint32_t internLocation(const LocationKey& key)
    {
        if (!config.writeBacktrace && !config.trackRegisterHistory)
            return 0;
        auto iterator = locationIds.find(key);
        if (iterator != locationIds.end())
            return iterator->second;
        const std::uint32_t id = static_cast<std::uint32_t>(locations.size());
        locations.push_back(key);
        locationIds.emplace(key, id);
        return id;
    }

    std::uint32_t registerLocation(const ThreadTrace& trace, const FrameTrace& frame, int depth, int reg)
    {
        if (config.virtualMachineAnalysisOnly)
        {
            // Luau frames have at most 255 registers.  A globally unique frame
            // serial plus the raw register index is sufficient for immutable
            // VM provenance and avoids retaining a LocationKey/hash entry for
            // every short-lived Luraph handler invocation.
            constexpr std::uint32_t tag = 0x80000000u;
            constexpr std::uint32_t maximumFrame = 0x007fffffu;
            if (frame.serial == 0 || frame.serial > maximumFrame || reg < 0 || reg > 255)
                throw std::overflow_error("devirtualization register-location encoding overflow");
            return tag | (frame.serial << 8u) | static_cast<std::uint32_t>(reg);
        }
        return internLocation({LocationKind::Register, static_cast<std::uint32_t>(trace.id), frame.serial, depth, reg, 0, 0});
    }

    std::uint32_t textLocation(LocationKind kind, std::string_view text, std::uint32_t aux = 0)
    {
        std::string compact;
        if (config.virtualMachineAnalysisOnly)
        {
            if (kind == LocationKind::CallReturn)
                text = "vm-call-return";
            else if (kind == LocationKind::Operation)
            {
                compact.assign(text);
                if (const std::size_t marker = compact.find("@I"); marker != std::string::npos)
                    compact.resize(marker);
                text = compact;
            }
        }
        return internLocation({kind, 0, 0, 0, 0, internString(text), aux});
    }

    std::uint32_t appendPath(std::uint32_t parent, std::uint32_t location)
    {
        if (!config.writeBacktrace)
            return 0;
        if (location == 0)
            return parent;
        paths.push_back({parent, location});
        return static_cast<std::uint32_t>(paths.size() - 1);
    }

    std::uint32_t appendHistory(std::uint32_t destination, std::uint32_t source)
    {
        // The autonomous pass walks RegisterWriteNode/Source directly. Its
        // previousDestinationWrite link and exact sourceWriteNode indexes are
        // the complete version history; building the older backtrace-only
        // destination chain beside it duplicates the same edges in nested hash
        // tables. Backtrace output is disabled in analysis-only mode, so omit
        // only that redundant representation without dropping provenance.
        if (config.autonomousAnalysisOnly && !config.writeBacktrace)
            return 0;
        if ((!config.writeBacktrace && !config.trackRegisterHistory) || destination == 0 || source == 0)
            return destinationHistories[destination];

        auto& seen = destinationHistorySources[destination];
        if (!seen.insert(source).second)
            return destinationHistories[destination];

        const std::uint32_t parent = destinationHistories[destination];
        histories.push_back({parent, source});
        const std::uint32_t id = static_cast<std::uint32_t>(histories.size() - 1);
        destinationHistories[destination] = id;
        return id;
    }

    bool isRegisterLocation(std::uint32_t location) const
    {
        if (config.virtualMachineAnalysisOnly && (location & 0x80000000u) != 0)
            return true;
        return location != 0 && location < locations.size() && locations[location].kind == LocationKind::Register;
    }

    static std::uint32_t encodedVmRegisterFrame(std::uint32_t location) noexcept
    {
        return (location & 0x7fffff00u) >> 8u;
    }

    static std::uint32_t encodedVmRegisterIndex(std::uint32_t location) noexcept
    {
        return location & 0xffu;
    }

    void releaseVmFrameRegisterIndexes(const FrameTrace& frame)
    {
        if (!config.virtualMachineAnalysisOnly || frame.serial == 0 || !frame.proto)
            return;
        constexpr std::uint32_t tag = 0x80000000u;
        for (int reg = 0; reg < frame.proto->maxstacksize; ++reg)
        {
            const std::uint32_t location = tag | (frame.serial << 8u) |
                static_cast<std::uint32_t>(reg);
            currentRegisterWrite.erase(location);
            registerWriteCounts.erase(location);
        }
    }

    std::uint32_t registerWriteVersion(std::uint32_t registerLocationId) const
    {
        auto iterator = currentRegisterWrite.find(registerLocationId);
        return iterator == currentRegisterWrite.end() ? 0 : iterator->second;
    }

    template<typename Callback>
    void forEachRegisterWriteSource(const RegisterWriteNode& node, Callback&& callback) const
    {
        std::uint32_t sourceId = node.firstSource;
        for (std::uint32_t index = 0; index < node.sourceCount && sourceId != 0; ++index)
        {
            const RegisterWriteSource source = registerWriteSources.get(sourceId);
            callback(source);
            sourceId = source.nextSource;
        }
    }

    template<typename Predicate>
    bool anyRegisterWriteSource(const RegisterWriteNode& node, Predicate&& predicate) const
    {
        bool matched = false;
        forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
            if (!matched && predicate(source))
                matched = true;
        });
        return matched;
    }

    RegisterWriteSource registerWriteSourceAt(const RegisterWriteNode& node, std::uint32_t wanted) const
    {
        std::uint32_t sourceId = node.firstSource;
        for (std::uint32_t index = 0; index < node.sourceCount && sourceId != 0; ++index)
        {
            const RegisterWriteSource source = registerWriteSources.get(sourceId);
            if (index == wanted)
                return source;
            sourceId = source.nextSource;
        }
        return {};
    }

    std::uint32_t storeTableLoadSnapshot(const TableLoadSnapshot& source)
    {
        StoredTableLoadSnapshot stored;
        stored.identity = source.identity;
        stored.slotKeyId = internString(source.slotKey);
        stored.slotLabelId = internString(source.slotLabel);
        stored.valueId = internString(source.value);
        stored.slotLocation = source.slotLocation;
        stored.nativePathId = source.nativePath.empty() ? 0 : internString(source.nativePath);
        if (source.suppressed) stored.flags |= 1u << 0;
        if (source.nativeGlobalFunction) stored.flags |= 1u << 1;
        if (source.instanceDerived) stored.flags |= 1u << 2;
        return tableLoadSnapshots.push_back(stored);
    }

    std::string_view storedString(std::uint32_t id) const
    {
        return id < strings.size() ? std::string_view(strings[id]) : std::string_view{};
    }

    void appendRegisterWriteSource(
        std::uint32_t nodeId,
        RegisterWriteSource source,
        bool prepend = false
    )
    {
        RegisterWriteNode node = registerWriteNodes.get(nodeId);
        if (prepend)
            source.nextSource = node.firstSource;
        const std::uint32_t sourceId = registerWriteSources.push_back(source);
        if (prepend)
        {
            node.firstSource = sourceId;
            if (node.lastSource == 0)
                node.lastSource = sourceId;
        }
        else
        {
            if (node.lastSource != 0)
            {
                RegisterWriteSource previous = registerWriteSources.get(node.lastSource);
                previous.nextSource = sourceId;
                registerWriteSources.set(node.lastSource, previous);
            }
            else
                node.firstSource = sourceId;
            node.lastSource = sourceId;
        }
        ++node.sourceCount;
        registerWriteNodes.set(nodeId, node);
    }

    std::uint32_t recordRegisterWrite(std::uint32_t destination, std::uint32_t source,
        std::uint32_t sourceWriteNode, const TableLoadSnapshot* tableLoad,
        std::uint32_t operationLocation, std::uint8_t kind, bool forceNewWrite = false,
        bool structuralOperand = false)
    {
        const bool registerDestination = isRegisterLocation(destination);
        if (destination == 0 ||
            (!registerDestination && destination >= locations.size()) ||
            (!registerDestination && config.autonomousBranchDepth <= 0))
            return 0;

        std::uint32_t nodeId = registerWriteVersion(destination);
        if (forceNewWrite || nodeId == 0 || nodeId >= registerWriteNodes.size() ||
            registerWriteNodes.get(nodeId).instruction != instructions)
        {
            RegisterWriteNode node;
            node.instruction = instructions;
            node.destination = destination;
            node.previousDestinationWrite = nodeId;
            if (config.virtualMachineAnalysisOnly && registerDestination)
            {
                node.destinationWriteIndex = nodeId != 0 && nodeId < registerWriteNodes.size()
                    ? registerWriteNodes.get(nodeId).destinationWriteIndex + 1u
                    : 1u;
                if (node.destinationWriteIndex == 0)
                    throw std::overflow_error("devirtualization per-register write index overflow");
            }
            else
            {
                std::uint32_t& destinationWriteCount = registerWriteCounts[destination];
                if (destinationWriteCount == std::numeric_limits<std::uint32_t>::max())
                    throw std::overflow_error("autonomous per-register write index overflow");
                node.destinationWriteIndex = ++destinationWriteCount;
            }
            node.operationLocation = operationLocation;
            node.kind = kind;
            nodeId = registerWriteNodes.push_back(node);
            if (config.virtualMachineAnalysisOnly)
            {
                const std::uint32_t identityId =
                    vmNodeValueIdentities.push_back(ValueFingerprint{});
                if (identityId != nodeId)
                    throw std::logic_error("devirtualization node identity index mismatch");
            }
            currentRegisterWrite[destination] = nodeId;
        }

        RegisterWriteNode node = registerWriteNodes.get(nodeId);
        if (operationLocation != 0)
            node.operationLocation = operationLocation;
        if (node.kind == 0)
            node.kind = kind;
        registerWriteNodes.set(nodeId, node);

        if (source != 0)
        {
            const std::uint32_t incomingSlotKeyId = tableLoad ? internString(tableLoad->slotKey) : 0;
            bool duplicate = false;
            std::uint32_t existingSourceId = node.firstSource;
            for (std::uint32_t index = 0;
                 index < node.sourceCount && existingSourceId != 0;
                 ++index)
            {
                RegisterWriteSource existing = registerWriteSources.get(existingSourceId);
                const bool sameTableLoad =
                    (existing.tableLoadIndex == 0 && !tableLoad) ||
                    (existing.tableLoadIndex != 0 && tableLoad &&
                        tableLoadSnapshots.get(existing.tableLoadIndex).slotKeyId == incomingSlotKeyId);
                if (existing.location == source &&
                    existing.sourceWriteNode == sourceWriteNode &&
                    existing.kind == kind && sameTableLoad)
                {
                    duplicate = true;
                    if (structuralOperand &&
                        (existing.flags & RegisterWriteSourceStructural) == 0)
                    {
                        existing.flags |= RegisterWriteSourceStructural;
                        registerWriteSources.set(existingSourceId, existing);
                    }
                    break;
                }
                existingSourceId = existing.nextSource;
            }
            if (!duplicate)
            {
                RegisterWriteSource edge;
                edge.location = source;
                edge.sourceWriteNode = sourceWriteNode;
                if (sourceWriteNode != 0 && sourceWriteNode < registerWriteNodes.size())
                    edge.sourceWriteIndex = registerWriteNodes.get(sourceWriteNode).destinationWriteIndex;
                edge.kind = kind;
                if (tableLoad)
                    edge.tableLoadIndex = storeTableLoadSnapshot(*tableLoad);
                if (structuralOperand)
                    edge.flags |= RegisterWriteSourceStructural;
                appendRegisterWriteSource(nodeId, edge);
            }
        }

        return nodeId;
    }

    void rememberAutonomousNodeName(
        std::uint32_t nodeId,
        const Proto* proto,
        int pc,
        int reg,
        std::uint32_t frameSerial
    )
    {
        if (config.autonomousBranchDepth <= 0 || nodeId == 0 ||
            nodeId >= registerWriteNodes.size() || !proto)
        {
            return;
        }
        const int opcode = pc >= 0 && pc < proto->sizecode
            ? LUAU_INSN_OP(proto->code[pc])
            : -1;
        const int nextPc = opcode >= 0
            ? pc + Luau::getOpLength(static_cast<LuauOpcode>(opcode))
            : pc;
        RegisterWriteNode node = registerWriteNodes.get(nodeId);
        node.frameSerial = frameSerial;
        if (proto->bytecodeid >= 0 && pc >= 0 && pc < proto->sizecode)
        {
            node.functionIndex = static_cast<std::uint32_t>(proto->bytecodeid);
            node.programCounter = static_cast<std::uint32_t>(pc);
        }
        std::string name = localName(proto, nextPc, reg);
        if (name.empty())
            name = localName(proto, pc, reg);
        if (autonomousIdentifier(name))
            node.debugNameId = internString(name);
        registerWriteNodes.set(nodeId, node);
    }

    void rememberAutonomousNodeValue(std::uint32_t nodeId, std::string_view value,
        ValueFingerprint identity = {})
    {
        if (config.autonomousBranchDepth <= 0 || nodeId == 0 ||
            nodeId >= registerWriteNodes.size() || value.empty())
        {
            return;
        }
        RegisterWriteNode node = registerWriteNodes.get(nodeId);
        const bool needsStoredText = !config.virtualMachineAnalysisOnly ||
            identity.type == LUA_TSTRING || identity.type == LUA_TFUNCTION ||
            identity.type == LUA_TVECTOR;
        node.valueId = needsStoredText ? internString(value) : 0;
        registerWriteNodes.set(nodeId, node);
        if (config.virtualMachineAnalysisOnly && nodeId < vmNodeValueIdentities.size())
            vmNodeValueIdentities.set(nodeId, identity);
    }

    [[nodiscard]] ValueFingerprint autonomousNodeIdentity(std::uint32_t nodeId) const
    {
        if (!config.virtualMachineAnalysisOnly || nodeId >= vmNodeValueIdentities.size())
            return {};
        return vmNodeValueIdentities.get(nodeId);
    }

    std::uint32_t autonomousTableState(const ValueFingerprint& identity) const
    {
        if (config.autonomousBranchDepth <= 0 || identity.type != LUA_TTABLE)
            return 0;
        const auto found = autonomousTableStates.find(identity);
        return found == autonomousTableStates.end() ? 0 : found->second;
    }

    void attachAutonomousTableState(std::uint32_t nodeId, const ValueFingerprint& identity)
    {
        if (config.autonomousBranchDepth <= 0 || identity.type != LUA_TTABLE ||
            nodeId == 0 || nodeId >= registerWriteNodes.size())
        {
            return;
        }

        auto [state, inserted] = autonomousTableStates.try_emplace(identity, nodeId);
        if (inserted || state->second == nodeId || state->second >= registerWriteNodes.size())
            return;

        const std::uint32_t stateNode = state->second;
        const RegisterWriteNode node = registerWriteNodes.get(nodeId);
        const bool alreadyAttached = anyRegisterWriteSource(
            node,
            [&](const RegisterWriteSource& source) {
                return source.sourceWriteNode == stateNode;
            }
        );
        if (!alreadyAttached)
        {
            RegisterWriteSource source;
            const RegisterWriteNode stateWrite = registerWriteNodes.get(stateNode);
            source.location = stateWrite.destination;
            source.sourceWriteNode = stateNode;
            source.sourceWriteIndex = stateWrite.destinationWriteIndex;
            source.kind = 24;
            // The instruction's explicit value source is the main lineage.
            // Table-state history is a partner edge; prepending it repeatedly
            // can consume branch depth before the real MOVE/RETURN/GETTABLE
            // chain is reached.
            appendRegisterWriteSource(nodeId, source, false);
        }
    }

    void rememberAutonomousTerminalValue(std::uint32_t location, std::string value)
    {
        if (config.autonomousBranchDepth > 0 && location != 0 && !value.empty())
            autonomousTerminalValues[location] = std::move(value);
    }

    bool nativeGlobalMatches(std::string_view path, const ValueFingerprint& identity) const
    {
        // Unit/integration harnesses that directly construct the symbolizer can
        // omit the host snapshot. The real runtime always captures it before
        // script execution.
        if (!nativeEnvironmentCaptured)
            return true;

        auto matches = [&](std::string_view candidate) {
            auto iterator = nativeGlobals.find(std::string(candidate));
            return iterator != nativeGlobals.end() && iterator->second == identity;
        };

        if (matches(path))
            return true;

        // _G points at the native environment itself; avoid recursively walking
        // that cycle while still recognizing _G.print, _G.math.floor, etc.
        constexpr std::string_view globalPrefix = "_G.";
        return path.starts_with(globalPrefix) && matches(path.substr(globalPrefix.size()));
    }

    std::string nativePathForIdentity(const ValueFingerprint& identity) const
    {
        if (!nativeEnvironmentCaptured ||
            (identity.type != LUA_TFUNCTION && identity.type != LUA_TTABLE))
            return {};

        std::string best;
        for (const auto& [path, candidate] : nativeGlobals)
        {
            if (candidate != identity)
                continue;

            // The same C function can be reachable through aliases such as
            // unpack/table.unpack.  Prefer the shortest stable expression so
            // the segmented runtime transcript stays readable.
            if (best.empty() || path.size() < best.size() ||
                (path.size() == best.size() && path < best))
            {
                best = path;
            }
        }
        return best;
    }

    bool isRobloxInstanceValue(const TValue* value) const noexcept
    {
        return value && ttisuserdata(value) && config.robloxInstanceMetatable &&
            static_cast<const void*>(uvalue(value)->metatable) == config.robloxInstanceMetatable;
    }

    void captureNativeTable(lua_State* state, int tableIndex, std::string_view prefix,
        std::unordered_set<const void*>& activeTables)
    {
        if (!state || lua_type(state, tableIndex) != LUA_TTABLE)
            return;

        const int absolute = lua_absindex(state, tableIndex);
        const void* tablePointer = lua_topointer(state, absolute);
        if (!tablePointer || !activeTables.insert(tablePointer).second)
            return;

        lua_pushnil(state);
        while (lua_next(state, absolute) != 0)
        {
            if (lua_type(state, -2) == LUA_TSTRING)
            {
                std::size_t length = 0;
                const char* keyText = lua_tolstring(state, -2, &length);
                if (keyText)
                {
                    const std::string key(keyText, length);
                    const std::string path = prefix.empty() ? key : std::string(prefix) + "." + key;
                    if (state->top > state->stack)
                    {
                        const TValue* nativeValue = state->top - 1;
                        nativeGlobals[path] = fingerprintValue(nativeValue);
                        if (ttisfunction(nativeValue) || ttistable(nativeValue))
                        {
                            const std::string formatted = formatValue(nativeValue);
                            auto [known, inserted] =
                                autonomousNativeValuePaths.try_emplace(formatted, path);
                            if (!inserted && (path.size() < known->second.size() ||
                                (path.size() == known->second.size() && path < known->second)))
                            {
                                known->second = path;
                            }
                        }
                    }
                    if (lua_type(state, -1) == LUA_TTABLE)
                        captureNativeTable(state, -1, path, activeTables);
                }
            }
            lua_pop(state, 1);
        }
        activeTables.erase(tablePointer);
    }

    void captureNativeEnvironment(lua_State* state)
    {
        nativeGlobals.clear();
        autonomousNativeValuePaths.clear();
        nativeEnvironmentCaptured = true;
        if (!state)
            return;
        const int originalTop = lua_gettop(state);
        lua_pushvalue(state, LUA_GLOBALSINDEX);
        std::unordered_set<const void*> activeTables;
        captureNativeTable(state, -1, {}, activeTables);
        lua_settop(state, originalTop);
    }

    void appendRecent(ThreadTrace& trace, std::uint32_t raw, int depth, int pc)
    {
        if (config.autonomousAnalysisOnly)
            return;
        trace.recentInstructions.push_back({instructions, raw, depth, pc});
        while (trace.recentInstructions.size() > 32)
            trace.recentInstructions.pop_front();
    }

    void catalogSymbol(const Symbol& symbol)
    {
        if (!symbol.empty())
            symbolCatalog[symbol.id] = symbol;
    }

    static bool reinforceInvalidationAge(std::uint64_t& age)
    {
        if (age == 0 || age == std::numeric_limits<std::uint64_t>::max())
            return false;

        // Integer lifetimes use ceil(age * 1.1), so even a one-instruction
        // lifetime gains useful time instead of being rounded back to one.
        const std::uint64_t increment = age / 10 + (age % 10 == 0 ? 0 : 1);
        if (std::numeric_limits<std::uint64_t>::max() - age < increment)
            age = std::numeric_limits<std::uint64_t>::max();
        else
            age += increment;
        return true;
    }

    void beginOutputLifetime(Symbol& symbol)
    {
        if (symbol.empty())
            return;
        symbol.outputLifetime = nextOutputLifetime++;
        symbol.outputReferences = 0;
    }

    void markVariableCreation(Symbol& symbol, bool creationOnly)
    {
        if (symbol.empty() || config.symbolizeVariableCreation == 0)
            return;
        symbol.variableCreationSymbolized = true;
        symbol.variableCreationOnly = creationOnly;
        symbol.variableCreationInstruction = instructions;
        symbol.variableCreationAge = config.symbolizeVariableCreation;
        symbol.lastRelevantUse = instructions;
        catalogSymbol(symbol);
    }

    bool variableCreationAlive(const Symbol& symbol) const
    {
        return symbol.variableCreationSymbolized && symbol.variableCreationAge != 0 &&
            instructions - symbol.variableCreationInstruction <= symbol.variableCreationAge;
    }

    void noteOutputReference(Symbol& symbol)
    {
        if (symbol.empty())
            return;
        if (symbol.outputReferences != std::numeric_limits<std::uint64_t>::max())
            ++symbol.outputReferences;
        catalogSymbol(symbol);
    }

    void markAsRegisterVreg(Symbol& symbol)
    {
        if (symbol.empty())
            return;
        symbol.vregDerived = true;
        symbol.vregAccessInstruction = instructions;
        symbol.vregInvalidationAge = config.vregTime;
        symbol.tableVregSetInstruction = 0;
        symbol.tableVregInvalidationAge = 0;
        beginOutputLifetime(symbol);
    }

    void markAsTableVreg(Symbol& symbol)
    {
        if (symbol.empty())
            return;
        symbol.tableVregSetInstruction = instructions;
        symbol.tableVregInvalidationAge = config.tableVregTime;
        beginOutputLifetime(symbol);
    }

    void reinforceRegisterVreg(Symbol& symbol)
    {
        if (!config.vregLearning || symbol.empty() || !symbol.vregDerived ||
            symbol.instanceDerived || symbol.vregInvalidationAge == 0)
            return;
        if (reinforceInvalidationAge(symbol.vregInvalidationAge))
        {
            ++vregReinforcements;
            catalogSymbol(symbol);
        }
    }

    TableSlotMap::iterator accessTableVreg(const std::string& slotKey, bool reinforceLifetime = true)
    {
        auto slot = tableSlots.find(slotKey);
        if (slot == tableSlots.end())
            return slot;

        Symbol& symbol = slot->second;
        if (symbol.variableCreationOnly && !variableCreationAlive(symbol))
        {
            tableSlots.erase(slot);
            ++variableCreationSymbolsExpired;
            return tableSlots.end();
        }
        if (symbol.tableVregInvalidationAge != 0 &&
            instructions - symbol.tableVregSetInstruction > symbol.tableVregInvalidationAge)
        {
            tableSlots.erase(slot);
            ++tableVregSymbolsExpired;
            return tableSlots.end();
        }

        if (reinforceLifetime && config.vregLearning && symbol.tableVregInvalidationAge != 0 &&
            reinforceInvalidationAge(symbol.tableVregInvalidationAge))
        {
            ++tableVregReinforcements;
            catalogSymbol(symbol);
        }
        return slot;
    }

    Symbol makeRoot(std::string label, std::string value, const ValueFingerprint& identity, bool suppressed,
        bool globalDerived, bool globalFunction, std::uint32_t rootLocation, std::uint32_t destinationLocation,
        std::string nativePath = {}, bool instanceDerived = false)
    {
        Symbol symbol;
        symbol.id = nextSymbolId++;
        symbol.text = std::move(label) + '#' + std::to_string(symbol.id);
        symbol.originalValue = std::move(value);
        symbol.originalIdentity = identity;
        symbol.suppressed = suppressed;
        symbol.pure = true;
        // Exact Roblox Instances are persistent symbolic roots. They must not
        // disappear merely because ordinary local invalidation or vreg expiry
        // is enabled while the userdata remains in a register.
        symbol.persistent = instanceDerived;
        symbol.globalDerived = globalDerived;
        symbol.globalFunction = globalFunction;
        symbol.instanceDerived = instanceDerived;
        symbol.bornInstruction = instructions;
        symbol.lastTransferInstruction = instructions;
        symbol.lastRelevantUse = instructions;
        symbol.valuePath = appendPath(appendPath(0, rootLocation), destinationLocation);
        symbol.nativePath = std::move(nativePath);
        beginOutputLifetime(symbol);
        catalogSymbol(symbol);
        return symbol;
    }

    Symbol makeDerived(std::string label, const std::vector<Symbol>& inputs, std::string value,
        const ValueFingerprint& identity, std::uint32_t operationLocation, std::uint32_t destinationLocation,
        bool pure = false)
    {
        const auto iterator = std::find_if(inputs.begin(), inputs.end(), [](const Symbol& symbol) { return !symbol.empty(); });
        if (iterator == inputs.end())
            return {};

        Symbol symbol;
        symbol.id = nextSymbolId++;
        symbol.text = std::move(label) + '#' + std::to_string(symbol.id);
        // The provenance path retains the original capture.  The value and
        // identity printed on a derived symbol must describe the destination
        // after this instruction, not a stale source operand.
        symbol.originalValue = std::move(value);
        symbol.originalIdentity = identity;
        symbol.suppressed = std::all_of(inputs.begin(), inputs.end(), [](const Symbol& input) {
            return input.empty() || input.suppressed;
        });
        symbol.pure = pure;
        symbol.globalDerived = std::any_of(inputs.begin(), inputs.end(), [](const Symbol& input) {
            return !input.empty() && input.globalDerived;
        });
        symbol.globalFunction = false;
        symbol.vregDerived = std::any_of(inputs.begin(), inputs.end(), [](const Symbol& input) {
            return !input.empty() && input.vregDerived;
        });
        const bool hasCreationOnlyInput = std::any_of(inputs.begin(), inputs.end(), [](const Symbol& input) {
            return !input.empty() && input.variableCreationOnly;
        });
        const bool hasNonCreationInput = std::any_of(inputs.begin(), inputs.end(), [](const Symbol& input) {
            return !input.empty() && !input.variableCreationOnly;
        });
        if (hasCreationOnlyInput && !hasNonCreationInput)
        {
            symbol.variableCreationSymbolized = true;
            symbol.variableCreationOnly = true;
            symbol.variableCreationInstruction = instructions;
            symbol.variableCreationAge = config.symbolizeVariableCreation;
        }
        symbol.vregAccessInstruction = 0;
        symbol.vregInvalidationAge = 0;
        for (const Symbol& input : inputs)
        {
            if (!input.empty() && input.vregDerived)
            {
                symbol.vregAccessInstruction = std::max(symbol.vregAccessInstruction, input.vregAccessInstruction);
                symbol.vregInvalidationAge = std::max(symbol.vregInvalidationAge, input.vregInvalidationAge);
            }
        }
        if (symbol.vregDerived && symbol.vregInvalidationAge == 0)
            symbol.vregInvalidationAge = config.vregTime;
        symbol.persistent = symbol.vregDerived;
        symbol.bornInstruction = instructions;
        symbol.lastTransferInstruction = instructions;
        symbol.lastRelevantUse = instructions;
        symbol.valuePath = appendPath(iterator->valuePath, operationLocation);
        symbol.valuePath = appendPath(symbol.valuePath, destinationLocation);
        beginOutputLifetime(symbol);
        catalogSymbol(symbol);
        return symbol;
    }

    bool localAlive(const Symbol& symbol) const
    {
        if (symbol.empty())
            return false;
        if (variableCreationAlive(symbol))
            return true;
        if (symbol.variableCreationOnly)
            return false;
        if (symbol.instanceDerived)
            return true;
        if (symbol.vregDerived)
            return symbol.vregInvalidationAge == 0 ||
                instructions - symbol.vregAccessInstruction < symbol.vregInvalidationAge;
        if (symbol.persistent || config.invalidateLocalsAfter == 0)
            return true;
        return instructions - symbol.lastRelevantUse <= config.invalidateLocalsAfter;
    }

    bool transferEligible(const Symbol& symbol, std::string* reason = nullptr) const
    {
        if (symbol.empty())
        {
            if (reason) *reason = "unsymbolized";
            return false;
        }
        if (!localAlive(symbol))
        {
            if (reason) *reason = "expired-local";
            return false;
        }
        if (config.requirePureTransfers && !symbol.pure)
        {
            if (reason) *reason = "impure";
            return false;
        }
        if (config.transferLimit != 0 && instructions - symbol.lastTransferInstruction > config.transferLimit)
        {
            if (reason) *reason = "transfer-age";
            return false;
        }
        return true;
    }

    void expireLocals(FrameTrace& frame)
    {
        for (Symbol& symbol : frame.symbols)
        {
            if (symbol.empty())
                continue;
            if (symbol.variableCreationOnly && !variableCreationAlive(symbol))
            {
                symbol = {};
                ++variableCreationSymbolsExpired;
                continue;
            }
            if (symbol.instanceDerived)
                continue;
            if (symbol.vregDerived && symbol.vregInvalidationAge != 0 &&
                instructions - symbol.vregAccessInstruction >= symbol.vregInvalidationAge)
            {
                symbol = {};
                ++vregSymbolsExpired;
                continue;
            }
            if (!symbol.vregDerived && config.invalidateLocalsAfter != 0 && !symbol.persistent &&
                instructions - symbol.lastRelevantUse > config.invalidateLocalsAfter)
            {
                symbol = {};
                ++localsInvalidated;
            }
        }
    }

    void markRelevant(Symbol& symbol)
    {
        if (!symbol.empty())
            symbol.lastRelevantUse = instructions;
    }

    Symbol directClone(const Symbol& source, std::uint32_t destinationLocation, bool freshLocal, std::string* rejection = nullptr)
    {
        if (!transferEligible(source, rejection))
            return {};
        Symbol clone = source;
        beginOutputLifetime(clone);
        clone.persistent = clone.vregDerived || clone.instanceDerived;
        clone.lastTransferInstruction = instructions;
        if (freshLocal)
        {
            clone.bornInstruction = instructions;
            clone.lastRelevantUse = instructions;
        }
        clone.valuePath = appendPath(source.valuePath, destinationLocation);
        return clone;
    }

    Symbol persistentClone(const Symbol& source, std::uint32_t destinationLocation, std::string* rejection = nullptr)
    {
        Symbol clone = directClone(source, destinationLocation, false, rejection);
        if (!clone.empty())
        {
            clone.persistent = true;
            clone.lastRelevantUse = instructions;
        }
        return clone;
    }

    std::string tableBaseKey(const PendingInstruction& pending, int reg) const
    {
        if (reg >= 0 && reg < static_cast<int>(pending.preIdentities.size()))
            return fingerprintText(pending.preIdentities[reg]);
        return "invalid-table";
    }

    std::string tableSlotKey(const PendingInstruction& pending, int tableReg, std::string_view key) const
    {
        return tableBaseKey(pending, tableReg) + "[" + std::string(key) + "]";
    }

    std::string tableSlotLabel(const PendingInstruction& pending, int tableReg, std::string_view key) const
    {
        std::ostringstream out;
        if (tableReg >= 0 && tableReg < static_cast<int>(pending.preIdentities.size()))
        {
            const ValueFingerprint& value = pending.preIdentities[tableReg];
            out << typeName(value.type) << "@0x" << std::hex << value.first << std::dec;
        }
        else
            out << "location@invalid";
        out << '[' << key << ']';
        return out.str();
    }

    bool definitiveOrigin(std::uint32_t location) const
    {
        if (location == 0 || location >= locations.size())
            return false;
        switch (locations[location].kind)
        {
        case LocationKind::TableSlot:
        case LocationKind::Global:
        case LocationKind::Constant:
        case LocationKind::Literal:
        case LocationKind::CallReturn:
        case LocationKind::Vararg:
        case LocationKind::Closure:
        case LocationKind::Upvalue:
            return true;
        default:
            return false;
        }
    }

    std::string provenancePathText(std::uint32_t argumentLocation, std::uint32_t argumentWriteNode,
        const std::vector<ProvenanceStep>& steps) const
    {
        std::ostringstream out;
        out << compactLocationText(argumentLocation, argumentLocation) << '[' << argumentWriteNode << ']';
        for (const ProvenanceStep& step : steps)
        {
            if (step.operationLocation != 0)
                out << "<-" << locationText(step.operationLocation) << '[' << step.writeNode << ']';
            out << "<-" << compactLocationText(step.source, step.destination) << '[' << step.writeNode << ']';
            if (step.sourceWriteNode != 0)
                out << '(' << step.sourceWriteNode << ')';
        }
        return out.str();
    }

    std::vector<OriginDiscovery> symbolizeArgumentOrigins(ThreadTrace& trace, FrameTrace& frame, int depth,
        int argumentIndex, int reg, const ValueFingerprint& currentIdentity, std::vector<Symbol>& beforeSymbols)
    {
        std::vector<OriginDiscovery> discoveries;
        if (reg < 0 || reg >= static_cast<int>(beforeSymbols.size()))
            return discoveries;

        const std::uint32_t argumentLocation = registerLocation(trace, frame, depth, reg);
        const std::uint32_t argumentWriteNode = registerWriteVersion(argumentLocation);
        if (argumentWriteNode == 0)
            return discoveries;

        struct SearchState
        {
            std::uint32_t nodeId = 0;
            std::size_t parent = std::numeric_limits<std::size_t>::max();
            ProvenanceStep step;
            bool hasStep = false;
        };

        const std::size_t noParent = std::numeric_limits<std::size_t>::max();
        std::vector<SearchState> states;
        states.push_back({argumentWriteNode, noParent, {}, false});
        std::vector<std::size_t> pendingStates{0};
        std::unordered_set<std::uint32_t> visitedNodes;
        std::unordered_set<std::string> discoveredSlots;
        std::unordered_set<std::uint32_t> discoveredTerminals;

        auto buildPath = [&](std::size_t stateIndex) {
            std::vector<ProvenanceStep> path;
            while (stateIndex != noParent && stateIndex < states.size())
            {
                const SearchState& state = states[stateIndex];
                if (state.hasStep)
                    path.push_back(state.step);
                stateIndex = state.parent;
            }
            std::reverse(path.begin(), path.end());
            return path;
        };

        auto addTableDiscovery = [&](const RegisterWriteSource& edge, const RegisterWriteNode& node,
            std::uint32_t nodeId, const std::vector<ProvenanceStep>& path) {
            if (edge.tableLoadIndex == 0)
                return;

            const StoredTableLoadSnapshot load = tableLoadSnapshots.get(edge.tableLoadIndex);
            const std::string slotKey(storedString(load.slotKeyId));
            if (!discoveredSlots.insert(slotKey).second)
                return;
            const std::string slotLabel(storedString(load.slotLabelId));
            const std::string value(storedString(load.valueId));
            const std::string nativePath(storedString(load.nativePathId));
            bool created = false;
            Symbol root;
            // Historical provenance lookup is analyzer bookkeeping rather than
            // another runtime table access, so it may expire but not reinforce
            // the table-entry lifetime.
            auto slot = accessTableVreg(slotKey, false);
            if (slot != tableSlots.end() && slot->second.originalIdentity == load.identity)
            {
                root = slot->second;
                root.lastRelevantUse = instructions;
                markAsRegisterVreg(root);
                slot->second.lastRelevantUse = instructions;
                slot->second.vregDerived = true;
                catalogSymbol(slot->second);
            }
            else
            {
                root = makeRoot("origin-table:" + slotLabel, value, load.identity,
                    (load.flags & (1u << 0)) != 0, true, (load.flags & (1u << 1)) != 0,
                    load.slotLocation, 0, nativePath, (load.flags & (1u << 2)) != 0);
                root.persistent = true;
                markAsRegisterVreg(root);
                root.lastRelevantUse = instructions;
                catalogSymbol(root);
                Symbol stored = root;
                markAsTableVreg(stored);
                tableSlots[slotKey] = std::move(stored);
                created = true;
                ++originTableSymbols;
            }

            (void)currentIdentity;
            (void)beforeSymbols;
            discoveries.push_back({argumentIndex, reg, node.instruction, root.id, nodeId,
                load.slotLocation, slotLabel, provenancePathText(argumentLocation, argumentWriteNode, path),
                created, false});
        };

        auto addTerminalDiscovery = [&](std::uint32_t terminal, const RegisterWriteNode& node,
            std::uint32_t nodeId, const std::vector<ProvenanceStep>& path) {
            if (!definitiveOrigin(terminal) || !discoveredTerminals.insert(terminal).second)
                return;
            discoveries.push_back({argumentIndex, reg, node.instruction, 0, nodeId,
                terminal, locationText(terminal), provenancePathText(argumentLocation, argumentWriteNode, path),
                false, false});
        };

        while (!pendingStates.empty())
        {
            const std::size_t stateIndex = pendingStates.back();
            pendingStates.pop_back();
            if (stateIndex >= states.size())
                continue;

            const std::uint32_t nodeId = states[stateIndex].nodeId;
            if (nodeId == 0 || nodeId >= registerWriteNodes.size() || !visitedNodes.insert(nodeId).second)
                continue;

            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            // Push oldest to newest so the most recently recorded operand is
            // visited first by the LIFO work list. Every branch remains reachable.
            forEachRegisterWriteSource(node, [&](const RegisterWriteSource& edge) {
                const ProvenanceStep step{nodeId, node.destination, edge.location,
                    edge.sourceWriteNode, node.operationLocation};
                states.push_back({edge.sourceWriteNode, stateIndex, step, true});
                const std::size_t edgeState = states.size() - 1;
                const std::vector<ProvenanceStep> path = buildPath(edgeState);

                if (edge.tableLoadIndex != 0)
                    addTableDiscovery(edge, node, nodeId, path);
                else if (definitiveOrigin(edge.location))
                    addTerminalDiscovery(edge.location, node, nodeId, path);

                if (isRegisterLocation(edge.location) && edge.sourceWriteNode != 0)
                    pendingStates.push_back(edgeState);
            });
        }

        return discoveries;
    }

    std::string closureUpvalueKey(const Closure* closure, int index) const
    {
        if (closure && !closure->isC && index >= 0 && index < closure->nupvalues)
        {
            const TValue* reference = &closure->l.uprefs[index];
            if (ttisupval(reference))
            {
                // LCT_REF and LCT_UPVAL closures share the same UpVal object.
                // Keying by the closure slot would split one mutable cell into
                // unrelated histories and make sibling closures observe stale
                // versions of the captured variable.
                return "cell:" + pointerText(static_cast<const void*>(upvalue(reference)));
            }
        }
        return pointerText(static_cast<const void*>(closure)) + ":U" + std::to_string(index);
    }

    std::string upvalueKey(const CallInfo* frame, int index) const
    {
        const Closure* closure = frame && frame->func && ttisfunction(frame->func)
            ? clvalue(frame->func)
            : nullptr;
        return closureUpvalueKey(closure, index);
    }

    std::string symbolDescription(const Symbol& symbol) const
    {
        if (symbol.empty())
            return "<none>";
        std::ostringstream out;
        out << symbol.text
            << " pure=" << (symbol.pure ? "true" : "false")
            << " original=\"" << escapeText(symbol.originalValue, 180) << "\""
            << " born=" << symbol.bornInstruction
            << " last_transfer=" << symbol.lastTransferInstruction
            << " last_relevant=" << symbol.lastRelevantUse
            << " vreg=" << (symbol.vregDerived ? "true" : "false")
            << " vreg_age=" << symbol.vregInvalidationAge
            << " creation_symbolized=" << (symbol.variableCreationSymbolized ? "true" : "false")
            << " creation_age=" << symbol.variableCreationAge
            << " output_lifetime=" << symbol.outputLifetime
            << " output_references=" << symbol.outputReferences
            << " instance=" << (symbol.instanceDerived ? "true" : "false");
        return out.str();
    }

    std::string shortSymbol(const Symbol& symbol) const
    {
        if (symbol.empty())
            return "<none>";
        std::ostringstream out;
        out << 'S' << symbol.id << '[' << symbol.text
            << ",pure=" << (symbol.pure ? "true" : "false")
            << ",vreg=" << (symbol.vregDerived ? "true" : "false")
            << ",instance=" << (symbol.instanceDerived ? "true" : "false") << ']';
        return out.str();
    }

    std::string valueBefore(const PendingInstruction& pending, int reg) const
    {
        if (reg >= 0 && reg < static_cast<int>(pending.preValues.size()) && !pending.preValues[reg].empty())
            return pending.preValues[reg];
        return "<not-captured>";
    }

    std::string valueAfter(lua_State* thread, const CallInfo* frame, int reg) const
    {
        Proto* proto = frameProto(frame);
        if (!thread || !frame || !proto || !frame->base || reg < 0 || reg >= proto->maxstacksize)
            return "<out-of-range>";
        const TValue* value = frame->base + reg;
        return readableStackSlot(thread, value) ? formatValue(value) : "<unavailable>";
    }

    const TValue* rawValueAfter(lua_State* thread, const CallInfo* frame, int reg) const
    {
        Proto* proto = frameProto(frame);
        if (!thread || !frame || !proto || !frame->base || reg < 0 || reg >= proto->maxstacksize)
            return nullptr;
        const TValue* value = frame->base + reg;
        return readableStackSlot(thread, value) ? value : nullptr;
    }

    ValueFingerprint identityAfter(lua_State* thread, const CallInfo* frame, int reg) const
    {
        Proto* proto = frameProto(frame);
        if (!thread || !frame || !proto || !frame->base || reg < 0 || reg >= proto->maxstacksize)
            return {};
        const TValue* value = frame->base + reg;
        return readableStackSlot(thread, value) ? fingerprintValue(value) : ValueFingerprint{};
    }

    void snapshotVmCapturedTableSlots(const TValue* value,
                                      const ValueFingerprint& closureIdentity,
                                      std::uint32_t frameSerial,
                                      std::uint16_t upvalueIndex)
    {
        if (!value || !ttistable(value))
            return;
        auto* capturedTable = hvalue(value);
        if (!capturedTable || capturedTable->sizearray > 64 ||
            capturedTable->lsizenode > 6)
        {
            return;
        }
        const ValueFingerprint rootIdentity = fingerprintValue(value);
        auto appendSnapshot = [&](const ValueFingerprint& tableIdentity,
                                  std::int64_t integerKey,
                                  const ValueFingerprint& capturedIdentity,
                                  std::uint8_t depth,
                                  std::uint32_t valueTextId = 0) {
            VmCapturedTableSlotRecord record;
            record.instruction = instructions;
            record.frameSerial = frameSerial;
            record.closureIdentity = closureIdentity;
            record.tableIdentity = tableIdentity;
            record.valueIdentity = capturedIdentity;
            record.integerKey = integerKey;
            record.upvalueIndex = upvalueIndex;
            record.depth = depth;
            record.valueTextId = valueTextId;
            vmCapturedTableSlots.push_back(record);
        };

        // Inspect only a small root table and publish records only after its
        // child proves to have Luraph's by-reference capture shape.  This does
        // not snapshot decoded opcode/operand arrays and cannot replace their
        // later, fully populated trace state.
        constexpr int maximumDescriptorIndex = 255;
        for (int captureIndex = 0;
             captureIndex <= maximumDescriptorIndex;
             ++captureIndex)
        {
            const TValue* child = luaH_getnum(capturedTable, captureIndex);
            if (!child || !ttistable(child))
                continue;
            auto* descriptor = hvalue(child);
            const TValue* parentSlotValue = luaH_getnum(descriptor, 1);
            const TValue* parentBankValue = luaH_getnum(descriptor, 2);
            const ValueFingerprint parentSlot =
                fingerprintValue(parentSlotValue);
            const ValueFingerprint parentBank =
                fingerprintValue(parentBankValue);
            if (!fingerprintInteger(parentSlot) ||
                parentBank.type != LUA_TTABLE)
            {
                continue;
            }
            const ValueFingerprint childIdentity = fingerprintValue(child);
            appendSnapshot(rootIdentity, captureIndex, childIdentity, 0);
            appendSnapshot(childIdentity, 1, parentSlot, 1);
            appendSnapshot(childIdentity, 2, parentBank, 1);
            if (const std::optional<std::int64_t> parentRegister =
                    fingerprintInteger(parentSlot);
                parentRegister &&
                *parentRegister >= std::numeric_limits<int>::min() &&
                *parentRegister <= std::numeric_limits<int>::max())
            {
                const TValue* currentValue = luaH_getnum(
                    hvalue(parentBankValue),
                    static_cast<int>(*parentRegister));
                appendSnapshot(parentBank, *parentRegister,
                    fingerprintValue(currentValue), 2,
                    (ttisstring(currentValue) || ttisfunction(currentValue) ||
                        ttisvector(currentValue))
                        ? internString(formatValue(currentValue))
                        : 0);
            }
        }
    }

    void recordVmClosureCaptures(const TValue* value,
                                 const ValueFingerprint& closureIdentity,
                                 std::uint32_t frameSerial)
    {
        if (!config.virtualMachineAnalysisOnly || !value || !ttisfunction(value))
            return;
        const Closure* closure = clvalue(value);
        if (!closure || closure->isC)
            return;
        for (int index = 0; index < closure->nupvalues; ++index)
        {
            const TValue* reference = &closure->l.uprefs[index];
            const TValue* captured = ttisupval(reference) ? upvalue(reference)->v : reference;
            if (!captured)
                continue;
            VmClosureCaptureRecord record;
            record.instruction = instructions;
            record.frameSerial = frameSerial;
            record.closureIdentity = closureIdentity;
            record.capturedIdentity = fingerprintValue(captured);
            if (closure->l.p && closure->l.p->upvalues &&
                index < closure->l.p->sizeupvalues &&
                closure->l.p->upvalues[index])
            {
                record.upvalueNameId = internString(
                    stringFromTString(closure->l.p->upvalues[index]));
            }
            record.upvalueIndex = static_cast<std::uint16_t>(index);
            vmClosureCaptures.push_back(record);
            if (captured->tt == LUA_TTABLE)
            {
                snapshotVmCapturedTableSlots(captured,
                    closureIdentity, frameSerial, record.upvalueIndex);
            }
        }
    }

    struct DynamicResultObservation
    {
        int count = 0;
        bool reliable = false;
    };

    DynamicResultObservation dynamicResultCount(const PendingInstruction& pending,
        const std::vector<ValueFingerprint>& postIdentities, int baseRegister,
        int registerCount, int postActiveSlots) const
    {
        const int available = std::max(0, registerCount - baseRegister);
        const int candidate = std::clamp(postActiveSlots - baseRegister, 0, available);

        // In the real VM a dynamic CALL updates top to one-past the final
        // result.  A changed top is therefore authoritative, including the
        // zero-result case.  This is the strongest evidence we can publish to
        // the decompiler.
        if (postActiveSlots != pending.preActiveSlots)
            return {candidate, true};

        // A trap-based tracer can start mid-execution, and a few host/test
        // integrations retain a conservative top that still spans the old
        // argument area.  Use changed destinations for the local trace, but do
        // not claim a stable width unless the final candidate register was
        // demonstrably overwritten.  In particular, an unchanged value can be
        // a legitimate return, so "no changed register" must remain unknown
        // rather than being published as a false zero-return fact.
        int lastChanged = -1;
        for (int index = 0; index < candidate; ++index)
        {
            const int reg = baseRegister + index;
            if (reg >= static_cast<int>(pending.preIdentities.size()) ||
                reg >= static_cast<int>(postIdentities.size()) ||
                pending.preIdentities[reg] != postIdentities[reg])
                lastChanged = index;
        }

        const int inferred = lastChanged + 1;
        const bool coveredFinalCandidate = candidate > 0 && lastChanged == candidate - 1;
        return {inferred, coveredFinalCandidate};
    }

    std::uint32_t recordTransfer(std::vector<TransferRecord>& transfers, std::uint32_t destination, std::uint32_t source,
        std::uint32_t valuePath, std::uint8_t kind, const TableLoadSnapshot* tableLoad = nullptr,
        std::uint32_t operationLocation = 0, std::uint32_t sourceWriteNode = 0,
        bool structuralOperand = false)
    {
        if (config.autonomousBranchDepth > 0 && sourceWriteNode == 0)
            sourceWriteNode = registerWriteVersion(source);
        const std::uint32_t history = appendHistory(destination, source);
        const std::uint32_t writeNode = recordRegisterWrite(destination, source, sourceWriteNode,
            tableLoad, operationLocation, kind, false, structuralOperand);
        if (config.writeBacktrace)
            transfers.push_back({destination, source, history, valuePath, writeNode, sourceWriteNode, kind});
        return writeNode;
    }

    void seedParameters(lua_State* thread, ThreadTrace& trace, int depth, FrameTrace& frame,
        const std::vector<ValueFingerprint>& current, int pc)
    {
        if (!frame.proto || frame.parametersSeeded)
            return;
        frame.parametersSeeded = true;

        const int count = std::min<int>(frame.proto->numparams, static_cast<int>(frame.symbols.size()));

        FrameTrace* parent = nullptr;
        int parentDepth = -1;
        for (int candidateDepth = depth - 1; candidateDepth >= 0; --candidateDepth)
        {
            if (candidateDepth >= static_cast<int>(trace.frames.size()))
                continue;
            FrameTrace& candidate = trace.frames[static_cast<std::size_t>(candidateDepth)];
            if (candidate.pending.valid)
            {
                parent = &candidate;
                parentDepth = candidateDepth;
                break;
            }
        }

        int callBase = -1;
        int argumentCount = 0;
        int callPc = -1;
        if (parent)
        {
            const int parentOpcode = LUAU_INSN_OP(parent->pending.instruction);
            std::uint32_t callInstruction = 0;
            if (parentOpcode == LOP_CALL || parentOpcode == LOP_CALLFB)
            {
                callPc = parent->pending.pc;
                callInstruction = parent->pending.instruction;
            }
            else if (parentOpcode == LOP_NAMECALL || parentOpcode == LOP_NAMECALLUDATA)
            {
                const int candidate = parent->pending.pc + Luau::getOpLength(
                    static_cast<LuauOpcode>(parentOpcode)
                );
                if (parent->proto && candidate >= 0 && candidate < parent->proto->sizecode)
                {
                    const std::uint32_t candidateInstruction = parent->proto->code[candidate];
                    const int candidateOpcode = LUAU_INSN_OP(candidateInstruction);
                    if (candidateOpcode == LOP_CALL || candidateOpcode == LOP_CALLFB)
                    {
                        callPc = candidate;
                        callInstruction = candidateInstruction;
                    }
                }
            }
            if (callPc >= 0)
            {
                callBase = LUAU_INSN_A(callInstruction);
                const int declaredArguments = LUAU_INSN_B(callInstruction);
                argumentCount = declaredArguments == 0
                    ? std::max(0, parent->pending.preActiveSlots - callBase - 1)
                    : declaredArguments - 1;
            }
        }

        if (config.autonomousBranchDepth > 0 && parent &&
            !parent->pending.calleeIsCClosure && callBase >= 0 &&
            callPc >= 0 && frame.proto->bytecodeid >= 0 && parent->proto &&
            parent->proto->bytecodeid >= 0 && callBase < parent->proto->maxstacksize)
        {
            parent->pending.luaCalleeFunctionIndex =
                static_cast<std::uint32_t>(frame.proto->bytecodeid);
            parent->pending.luaCalleeFrameSerial = frame.serial;
            const std::uint64_t parentCallLocation =
                (static_cast<std::uint64_t>(
                    static_cast<std::uint32_t>(parent->proto->bytecodeid)) << 32u) |
                static_cast<std::uint32_t>(callPc);
            const std::uint32_t calleeLocation = registerLocation(
                trace, *parent, parentDepth, callBase);
            const std::uint32_t calleeWriteNode = registerWriteVersion(calleeLocation);
            AutonomousLuaCallSite& site = autonomousLuaCallSites[
                static_cast<std::uint32_t>(frame.proto->bytecodeid)][parentCallLocation];
            if (site.firstCalleeWriteNode == 0)
                site.firstCalleeWriteNode = calleeWriteNode;
            site.latestCalleeWriteNode = calleeWriteNode;

            const int parentOpcode = LUAU_INSN_OP(parent->pending.instruction);
            if (parentOpcode == LOP_NAMECALL || parentOpcode == LOP_NAMECALLUDATA)
            {
                const int receiverReg = LUAU_INSN_B(parent->pending.instruction);
                const std::string method = constantString(
                    parent->proto,
                    static_cast<int>(parent->pending.auxiliary & 0xffffu)
                );
                const std::uint32_t methodSlot = textLocation(
                    LocationKind::TableSlot,
                    tableSlotLabel(parent->pending, receiverReg, method)
                );
                const std::uint32_t setupWriteNode = registerWriteVersion(methodSlot);
                if (site.firstSetupWriteNode == 0)
                    site.firstSetupWriteNode = setupWriteNode;
                site.latestSetupWriteNode = setupWriteNode;
            }
        }

        for (int reg = 0; reg < count && reg < static_cast<int>(current.size()); ++reg)
        {
            int sourceReg = -1;

            // Luau CALL arguments are laid out contiguously after the function
            // register. Use that immutable calling-convention mapping first so
            // equal-valued arguments cannot be confused with each other.
            if (parent && !parent->pending.calleeIsCClosure &&
                callBase >= 0 && reg < argumentCount)
                sourceReg = callBase + 1 + reg;

            // Fallback for unusual frames where the parent pending instruction
            // does not expose a normal CALL descriptor.
            if (parent && (sourceReg < 0 || sourceReg >= static_cast<int>(parent->pending.preIdentities.size())))
            {
                sourceReg = -1;
                for (int candidate : parent->pending.usage.reads)
                {
                    if (candidate < 0 || candidate >= static_cast<int>(parent->pending.preIdentities.size()))
                        continue;
                    if (parent->pending.preIdentities[candidate] == current[reg])
                    {
                        sourceReg = candidate;
                        break;
                    }
                }
            }

            const std::uint32_t destinationLoc = registerLocation(trace, frame, depth, reg);
            const TValue* parameter = rawValueAfter(thread, thread ? thread->ci : nullptr, reg);
            if (parent && sourceReg >= 0)
            {
                const std::uint32_t sourceLoc = registerLocation(trace, *parent, parentDepth, sourceReg);
                const std::uint32_t sourceWriteNode = registerWriteVersion(sourceLoc);
                appendHistory(destinationLoc, sourceLoc);
                std::uint32_t primaryLocation = sourceLoc;
                std::uint32_t primaryWriteNode = sourceWriteNode;
                const std::uint32_t tableStateNode = autonomousTableState(current[reg]);
                if (tableStateNode != 0 && tableStateNode < registerWriteNodes.size())
                {
                    const RegisterWriteNode tableState = registerWriteNodes.get(tableStateNode);
                    primaryLocation = tableState.destination;
                    primaryWriteNode = tableStateNode;
                }
                const std::uint32_t nodeId = recordRegisterWrite(
                    destinationLoc,
                    primaryLocation,
                    primaryWriteNode,
                    nullptr,
                    0,
                    3,
                    false,
                    primaryLocation == sourceLoc && primaryWriteNode == sourceWriteNode
                );
                if (primaryLocation != sourceLoc || primaryWriteNode != sourceWriteNode)
                {
                    recordRegisterWrite(
                        destinationLoc,
                        sourceLoc,
                        sourceWriteNode,
                        nullptr,
                        0,
                        3,
                        false,
                        true
                    );
                }
                rememberAutonomousNodeName(nodeId, frame.proto, pc, reg, frame.serial);
                if (parameter)
                    rememberAutonomousNodeValue(
                        nodeId, formatValue(parameter), fingerprintValue(parameter));
            }
            else if (config.autonomousBranchDepth > 0 && parameter)
            {
                // Host callbacks and coroutine entry frames do not always
                // have a Lua CALL frame in the same ThreadTrace. Preserve the
                // concrete boundary value as a terminal parameter version so
                // callback arguments do not degrade to nil in reconstruction.
                const std::string parameterValue = formatValue(parameter);
                const std::uint32_t parameterLoc = textLocation(
                    LocationKind::Literal,
                    parameterValue
                );
                rememberAutonomousTerminalValue(parameterLoc, parameterValue);
                const std::uint32_t nodeId = recordRegisterWrite(
                    destinationLoc,
                    parameterLoc,
                    0,
                    nullptr,
                    0,
                    3,
                    true
                );
                rememberAutonomousNodeName(nodeId, frame.proto, pc, reg, frame.serial);
                rememberAutonomousNodeValue(
                    nodeId, parameterValue, fingerprintValue(parameter));
            }

            // Parameters normally remain history-only so ordinary caller
            // symbols do not taint a callee. Roblox Instances are the exact
            // exception: every parameter register containing an Instance is a
            // persistent symbolic root, even when the caller is a coroutine,
            // host callback, or otherwise lacks a reconstructable CALL frame.
            if (!isRobloxInstanceValue(parameter))
            {
                frame.symbols[reg] = {};
                continue;
            }

            const Symbol* callerSymbol = parent && sourceReg >= 0 &&
                    sourceReg < static_cast<int>(parent->symbols.size())
                ? &parent->symbols[sourceReg]
                : nullptr;
            const std::string parameterLabel = "INSTANCE_PARAMETER@F" + std::to_string(frame.serial) +
                ":R" + std::to_string(reg);
            const std::uint32_t parameterLoc = textLocation(LocationKind::Operation, parameterLabel);
            const std::string parameterPath = callerSymbol && callerSymbol->instanceDerived &&
                    !callerSymbol->nativePath.empty()
                ? callerSymbol->nativePath
                : parameterLabel;
            Symbol instance = makeRoot("instance-parameter", formatValue(parameter), fingerprintValue(parameter),
                callerSymbol && callerSymbol->instanceDerived ? callerSymbol->suppressed : false,
                true, false, parameterLoc, destinationLoc, parameterPath, true);
            if (callerSymbol && callerSymbol->instanceDerived && callerSymbol->valuePath != 0)
                instance.valuePath = appendPath(callerSymbol->valuePath, destinationLoc);
            instance.persistent = true;
            catalogSymbol(instance);
            frame.symbols[reg] = std::move(instance);
        }
    }

    void refreshRelevantForInstruction(FrameTrace& frame, std::uint32_t instruction, const Usage& usage)
    {
        const int opcode = LUAU_INSN_OP(instruction);
        const int a = LUAU_INSN_A(instruction);
        auto refresh = [&](int reg) {
            if (reg >= 0 && reg < static_cast<int>(frame.symbols.size()) && !frame.symbols[reg].empty())
            {
                frame.symbols[reg].lastRelevantUse = instructions;
                reinforceRegisterVreg(frame.symbols[reg]);
            }
        };

        bool qualifying = false;
        if (opcode == LOP_SETGLOBAL || opcode == LOP_FASTCALL || opcode == LOP_FASTCALL1 ||
            opcode == LOP_FASTCALL2 || opcode == LOP_FASTCALL2K || opcode == LOP_FASTCALL3)
            qualifying = true;
        else if (opcode == LOP_CALL || opcode == LOP_CALLFB)
            qualifying = a >= 0 && a < static_cast<int>(frame.symbols.size()) && frame.symbols[a].globalFunction;
        else if (opcode == LOP_GETTABLE || opcode == LOP_SETTABLE || opcode == LOP_GETTABLEKS ||
            opcode == LOP_SETTABLEKS || opcode == LOP_GETTABLEN || opcode == LOP_SETTABLEN ||
            opcode == LOP_GETUDATAKS || opcode == LOP_SETUDATAKS || opcode == LOP_NAMECALL ||
            opcode == LOP_NAMECALLUDATA)
            qualifying = std::any_of(usage.reads.begin(), usage.reads.end(), [&](int reg) {
                return reg >= 0 && reg < static_cast<int>(frame.symbols.size()) && frame.symbols[reg].globalDerived;
            });

        if (qualifying)
            for (int reg : usage.reads)
                refresh(reg);
    }

    void preparePending(lua_State* thread, ThreadTrace& trace, int depth, FrameTrace& frame,
        int pc, int line, std::string source,
        std::vector<ValueFingerprint> preIdentities)
    {
        if (!frame.proto || !frame.proto->code || pc < 0 || pc >= frame.proto->sizecode)
            return;

        PendingInstruction pending;
        pending.valid = true;
        pending.pc = pc;
        pending.line = line;
        pending.source = std::move(source);
        pending.instruction = frame.proto->code[pc];
        pending.auxiliary = pc + 1 < frame.proto->sizecode ? frame.proto->code[pc + 1] : 0;
        // processStep already captured this exact pre-instruction VM state to
        // finalize the preceding instruction. Reuse it instead of walking the
        // complete register frame a second time on every debug callback.
        pending.preIdentities = std::move(preIdentities);
        pending.preActiveSlots = activeFrameSlots(thread, thread->ci);
        pending.usage = std::move(frame.usageScratch);
        decodeUsage(
            pending.usage,
            pending.instruction,
            pending.auxiliary,
            frame.proto->maxstacksize,
            pending.preActiveSlots
        );

        if (!config.autonomousAnalysisOnly)
        {
            refreshRelevantForInstruction(frame, pending.instruction, pending.usage);
            expireLocals(frame);
        }
        const bool captureLiveDecompilation =
            config.captureFullDecompilation || config.captureSegmentedDecompilation;
        const int capturedSlotCount = captureLiveDecompilation
            ? std::max(static_cast<int>(frame.proto->maxstacksize), pending.preActiveSlots)
            : static_cast<int>(frame.proto->maxstacksize);
        pending.preValues = std::move(frame.valueScratch);
        pending.preValues.resize(static_cast<std::size_t>(std::max(0, capturedSlotCount)));
        for (std::string& value : pending.preValues)
            value.clear();

        std::vector<int> captures;
        if (config.writeBacktrace)
        {
            captures.reserve(frame.proto->maxstacksize);
            for (int reg = 0; reg < frame.proto->maxstacksize; ++reg)
                captures.push_back(reg);
        }
        else
        {
            const int opcode = LUAU_INSN_OP(pending.instruction);
            // Only dynamic table keys need their actual pre-instruction value in
            // compact mode. Segmented decompilation also publishes resolved
            // native-call arguments, so capture call operands before the VM
            // overwrites their registers.
            if (opcode == LOP_GETTABLE || opcode == LOP_SETTABLE)
                addUnique(captures, LUAU_INSN_C(pending.instruction), frame.proto->maxstacksize);
            if (config.virtualMachineAnalysisOnly ||
                (!config.autonomousAnalysisOnly && config.autonomousBranchDepth > 0) ||
                config.pairSymbolize ||
                (!config.autonomousAnalysisOnly && opcode == LOP_CONCAT) ||
                (config.mathSymbolization && isMathSymbolizationOpcode(opcode)) ||
                config.symbolizeVariableCreation != 0)
                for (int reg : pending.usage.reads)
                    addUnique(captures, reg, frame.proto->maxstacksize);
        }

        const int opcode = LUAU_INSN_OP(pending.instruction);
        if ((opcode == LOP_CALL || opcode == LOP_CALLFB) && thread->ci->base)
        {
            const int callBase = LUAU_INSN_A(pending.instruction);
            if (callBase >= 0 && callBase < frame.proto->maxstacksize &&
                readableStackSlot(thread, thread->ci->base + callBase))
            {
                const TValue* callee = thread->ci->base + callBase;
                pending.calleeIsCClosure = ttisfunction(callee) && clvalue(callee)->isC;
            }
        }
        if (config.autonomousBranchDepth > 0 &&
            (opcode == LOP_NAMECALL || opcode == LOP_NAMECALLUDATA))
        {
            const int callPc = pc + Luau::getOpLength(static_cast<LuauOpcode>(opcode));
            if (callPc >= 0 && callPc < frame.proto->sizecode)
            {
                const std::uint32_t callInstruction = frame.proto->code[callPc];
                const int callOpcode = LUAU_INSN_OP(callInstruction);
                if (callOpcode == LOP_CALL || callOpcode == LOP_CALLFB)
                {
                    const int callBase = LUAU_INSN_A(callInstruction);
                    const int encodedArguments = LUAU_INSN_B(callInstruction);
                    const int argumentCount = encodedArguments == 0
                        ? std::max(0, pending.preActiveSlots - callBase - 1)
                        : std::max(0, encodedArguments - 1);
                    for (int index = 1; index < argumentCount; ++index)
                        addUnique(captures, callBase + 1 + index, capturedSlotCount);
                }
            }
        }
        if ((captureLiveDecompilation || config.mathSymbolization || config.autonomousBranchDepth > 0) &&
            (opcode == LOP_CALL || opcode == LOP_CALLFB ||
             opcode == LOP_FASTCALL || opcode == LOP_FASTCALL1 ||
             opcode == LOP_FASTCALL2 || opcode == LOP_FASTCALL2K ||
             opcode == LOP_FASTCALL3))
        {
            const int captureLimit = static_cast<int>(pending.preValues.size());
            for (int reg : pending.usage.reads)
                addUnique(captures, reg, captureLimit);

            if ((opcode == LOP_CALL || opcode == LOP_CALLFB) &&
                LUAU_INSN_B(pending.instruction) == 0)
            {
                const int firstCallSlot = LUAU_INSN_A(pending.instruction);
                for (int reg = firstCallSlot; reg < pending.preActiveSlots; ++reg)
                    addUnique(captures, reg, captureLimit);
            }

            // Generic FASTCALL derives its argument range from the skipped
            // fallback CALL, so decodeUsage has no explicit operands for it.
            // Capturing every active slot preserves overflow varargs as well as
            // ordinary registers when finalizeInstruction resolves that CALL.
            if (opcode == LOP_FASTCALL)
            {
                for (int reg = 0; reg < pending.preActiveSlots; ++reg)
                    addUnique(captures, reg, captureLimit);
            }
        }
        for (int reg : captures)
        {
            if (thread->ci->base && reg >= 0 && reg < static_cast<int>(pending.preValues.size()) &&
                readableStackSlot(thread, thread->ci->base + reg))
                pending.preValues[reg] = formatValue(thread->ci->base + reg);
        }

        frame.pending = std::move(pending);
        (void)trace;
        (void)depth;
    }

    bool shouldWriteEvent(bool semanticInteresting, const std::vector<int>& reads, const std::vector<int>& writes,
        const std::vector<Symbol>& beforeSymbols, const std::vector<Symbol>& afterSymbols) const
    {
        if (config.logAllInstructions)
            return true;
        if (semanticInteresting)
            return true;
        for (int reg : reads)
            if (reg >= 0 && reg < static_cast<int>(beforeSymbols.size()) && symbolUnsuppressed(beforeSymbols[reg]))
                return true;
        for (int reg : writes)
        {
            if (reg >= 0 && reg < static_cast<int>(beforeSymbols.size()) && symbolUnsuppressed(beforeSymbols[reg]))
                return true;
            if (reg >= 0 && reg < static_cast<int>(afterSymbols.size()) && symbolUnsuppressed(afterSymbols[reg]))
                return true;
        }
        return false;
    }

    void appendFullContext(std::ostringstream& out, lua_State* thread, ThreadTrace& trace,
        int eventDepth, int eventPc)
    {
        const std::optional<std::ptrdiff_t> stackSlots = stackSlotIndex(thread, thread ? thread->top : nullptr, true);
        const std::optional<std::ptrdiff_t> activeBase = stackSlotIndex(thread, thread ? thread->base : nullptr, false);
        const int liveDepth = thread && thread->ci && thread->base_ci
            ? static_cast<int>(thread->ci - thread->base_ci)
            : -1;
        const int visibleDepth = std::max(-1, std::min(eventDepth, liveDepth));

        out << "context:\n"
            << "  thread: T" << trace.id << " ptr=" << pointerText(thread)
            << " status=" << (thread ? int(thread->status) : -1)
            << " stack_slots=" << (stackSlots ? std::to_string(*stackSlots) : "<invalid>")
            << " active_base=" << (activeBase ? std::to_string(*activeBase) : "<invalid>")
            << " event_depth=" << eventDepth
            << " live_call_depth=" << liveDepth << '\n'
            << "  globals_table: " << pointerText(thread ? thread->gt : nullptr) << '\n';

        if (eventDepth > liveDepth)
            out << "  event_frame_state: <frame already returned; showing remaining live frames and stack>\n";
        if (thread && thread->namecall)
            out << "  pending_namecall: \"" << escapeText(stringFromTString(thread->namecall), 160) << "\"\n";

        out << "  frames:\n";
        if (!thread || !thread->base_ci || visibleDepth < 0)
        {
            out << "    <no readable VM frames>\n";
        }
        else
        {
            for (int depth = 0; depth <= visibleDepth; ++depth)
            {
                const CallInfo* call = thread->base_ci + depth;
                Proto* callProto = frameProto(call);
                if (!callProto)
                {
                    out << "    frame[" << depth << "]: C/host frame\n";
                    continue;
                }

                int pc = 0;
                if (depth == eventDepth)
                    pc = eventPc;
                else if (call->savedpc && callProto->code)
                    pc = static_cast<int>(call->savedpc - callProto->code);
                pc = std::clamp(pc, 0, std::max(0, callProto->sizecode));

                out << "    frame[" << depth << "]: " << escapeText(protoName(callProto), 160)
                    << " proto=" << pointerText(callProto)
                    << " pc=" << pc
                    << " registers=" << int(callProto->maxstacksize)
                    << " params=" << int(callProto->numparams)
                    << " vararg=" << int(callProto->is_vararg) << '\n';

                const FrameTrace* symbolFrame = depth < static_cast<int>(trace.frames.size()) &&
                    trace.frames[depth].proto == callProto ? &trace.frames[depth] : nullptr;

                for (int reg = 0; reg < callProto->maxstacksize; ++reg)
                {
                    const TValue* value = call->base ? call->base + reg : nullptr;
                    out << "      R" << reg;
                    const std::string local = localName(callProto, pc, reg);
                    if (!local.empty())
                        out << " (" << escapeText(local, 80) << ')';
                    if (readableStackSlot(thread, value))
                        out << " = " << formatValue(value);
                    else
                        out << " = <unavailable: outside active VM stack>";

                    if (symbolFrame && reg < static_cast<int>(symbolFrame->symbols.size()))
                    {
                        const Symbol& symbol = symbolFrame->symbols[reg];
                        if (!symbol.empty())
                        {
                            out << "  symbol={S" << symbol.id
                                << " label=\"" << escapeText(symbol.text, 160) << "\""
                                << " original=\"" << escapeText(symbol.originalValue, 220) << "\""
                                << " pure=" << (symbol.pure ? "true" : "false")
                                << " persistent=" << (symbol.persistent ? "true" : "false")
                                << " global_derived=" << (symbol.globalDerived ? "true" : "false")
                                << " global_function=" << (symbol.globalFunction ? "true" : "false")
                                << " instance=" << (symbol.instanceDerived ? "true" : "false")
                                << " vreg=" << (symbol.vregDerived ? "true" : "false")
                                << " vreg_access=" << symbol.vregAccessInstruction
                                << " vreg_age=" << symbol.vregInvalidationAge
                                << " output_lifetime=" << symbol.outputLifetime
                                << " output_references=" << symbol.outputReferences
                                << " suppressed=" << (symbol.suppressed ? "true" : "false")
                                << " born=" << symbol.bornInstruction
                                << " last_transfer=" << symbol.lastTransferInstruction
                                << " last_relevant_use=" << symbol.lastRelevantUse;
                            if (config.writeBacktrace && symbol.valuePath != 0)
                                out << " value_path=\"" << escapeText(pathText(symbol.valuePath), 500) << "\"";
                            out << '}';
                        }
                    }
                    out << '\n';
                }
            }
        }

        out << "  raw_stack:\n";
        if (thread && thread->stack && stackSlots && *stackSlots >= 0)
        {
            for (std::ptrdiff_t index = 0; index < *stackSlots; ++index)
            {
                const TValue* slot = thread->stack + index;
                out << "    S" << index << " = " << formatValue(slot);
                if (slot == thread->base)
                    out << "  <active-base>";
                out << '\n';
            }
        }
        else
        {
            out << "    <unavailable>\n";
        }

        out << "  recent_instructions:\n";
        if (trace.recentInstructions.empty())
            out << "    none\n";
        for (const RecentInstruction& recent : trace.recentInstructions)
            out << "    #" << recent.number << " depth=" << recent.depth
                << " pc=" << recent.pc << ' ' << opcodeText(recent.raw) << '\n';
    }

    void emitCompact(lua_State* thread, ThreadTrace& trace, const FrameTrace& frame, int depth,
        const PendingInstruction& pending, const std::vector<Symbol>& beforeSymbols,
        const std::vector<std::uint64_t>& supplementalDefinitionIds,
        std::string_view semantic, bool semanticInteresting, bool confirmed,
        bool outputReinforced, std::uint64_t minimumOutputReferences)
    {
        if (!active)
            return;
        if (!shouldWriteEvent(semanticInteresting, pending.usage.reads, pending.usage.writes, beforeSymbols, frame.symbols))
            return;

        if (config.maxEvents != 0 && events >= config.maxEvents)
        {
            if (!wasTruncated)
            {
                wasTruncated = true;
                publishFlags();
                appendOutput("\n=== TRACE LIMIT REACHED ===\nEvent writing stopped, but symbol state, execution guards, and --backtrace collection continue.\n");
            }
            return;
        }

        ++events;
        if (outputReinforced)
            recordReassemblyInstruction(trace, frame, depth, pending, confirmed);
        if (!config.writeTextTrace)
            return;

        std::ostringstream out;
        out << "\n=== event " << events << " / instruction " << instructions << " ===\n"
            << "context: T" << trace.id << " frame=" << frame.serial << " depth="
            << depth << " pc=" << pending.pc;
        if (pending.line >= 0)
            out << " line=" << pending.line;
        if (!pending.source.empty())
            out << " source=\"" << escapeText(pending.source, 200) << "\"";
        out << " confirmed=" << (confirmed ? "true" : "false") << '\n'
            << "instruction: " << opcodeText(pending.instruction) << '\n';
        if (config.vregOutputReinforcement != 0)
        {
            out << "output_reinforcement: "
                << (outputReinforced ? "reinforced" : "non reinforced")
                << " references=" << minimumOutputReferences
                << " required=" << config.vregOutputReinforcement << '\n';
        }

        std::unordered_set<std::uint64_t> definitionsThisEvent;
        auto defineSymbol = [&](const Symbol& symbol) {
            if (symbol.empty() || emittedSymbolDefinitions.count(symbol.id) || !definitionsThisEvent.insert(symbol.id).second)
                return;
            emittedSymbolDefinitions.insert(symbol.id);
            out << "symbol_definition: S" << symbol.id
                << " label=\"" << escapeText(symbol.text, 180) << "\""
                << " original=\"" << escapeText(symbol.originalValue, 240) << "\""
                << " pure=" << (symbol.pure ? "true" : "false")
                << " persistent=" << (symbol.persistent ? "true" : "false")
                << " vreg=" << (symbol.vregDerived ? "true" : "false")
                << " vreg_age=" << symbol.vregInvalidationAge
                << " creation_symbolized=" << (symbol.variableCreationSymbolized ? "true" : "false")
                << " creation_only=" << (symbol.variableCreationOnly ? "true" : "false")
                << " creation_age=" << symbol.variableCreationAge
                << " output_lifetime=" << symbol.outputLifetime
                << " output_references=" << symbol.outputReferences << '\n';
        };
        for (std::uint64_t id : supplementalDefinitionIds)
        {
            const auto found = symbolCatalog.find(id);
            if (found != symbolCatalog.end())
                defineSymbol(found->second);
        }
        for (int reg : pending.usage.reads)
            if (reg >= 0 && reg < static_cast<int>(beforeSymbols.size())) defineSymbol(beforeSymbols[reg]);
        for (int reg : pending.usage.writes)
        {
            if (reg >= 0 && reg < static_cast<int>(beforeSymbols.size())) defineSymbol(beforeSymbols[reg]);
            if (reg >= 0 && reg < static_cast<int>(frame.symbols.size())) defineSymbol(frame.symbols[reg]);
        }

        bool first = true;
        out << "reads:";
        for (int reg : pending.usage.reads)
        {
            if (reg < 0 || reg >= static_cast<int>(beforeSymbols.size()) || beforeSymbols[reg].empty())
                continue;
            out << (first ? " " : ", ") << 'R' << reg << '=' << shortSymbol(beforeSymbols[reg]);
            first = false;
            ++accessesLogged;
        }
        if (first) out << " none";
        out << '\n';

        first = true;
        out << "writes:";
        for (int reg : pending.usage.writes)
        {
            const bool before = reg >= 0 && reg < static_cast<int>(beforeSymbols.size()) && !beforeSymbols[reg].empty();
            const bool after = reg >= 0 && reg < static_cast<int>(frame.symbols.size()) && !frame.symbols[reg].empty();
            if (!before && !after)
                continue;
            out << (first ? " " : ", ") << 'R' << reg << "=";
            if (before) out << "old=" << shortSymbol(beforeSymbols[reg]);
            if (before && after) out << " -> ";
            if (after) out << "new=" << shortSymbol(frame.symbols[reg]);
            first = false;
            ++accessesLogged;
        }
        if (first) out << " none";
        out << '\n';

        bool wroteHistory = false;
        for (int reg : pending.usage.writes)
        {
            if (reg < 0 || !frame.proto || reg >= frame.proto->maxstacksize)
                continue;
            const std::uint32_t location = registerLocation(trace, frame, depth, reg);
            const std::uint32_t writeNode = registerWriteVersion(location);
            if (writeNode == 0)
                continue;
            if (!wroteHistory)
            {
                out << "register_history:\n";
                wroteHistory = true;
            }
            const RegisterWriteNode node = registerWriteNodes.get(writeNode);
            out << "  R" << reg << " [current_write_index=" << node.destinationWriteIndex
                << ", current_write_node=" << writeNode
                << ", tree_length=" << (registerWriteNodes.size() - 1)
                << ", previous_write_node=" << node.previousDestinationWrite << "]: "
                << registerWriteEntryText(writeNode) << '\n';
        }

        if (!semantic.empty())
            out << "event: " << semantic << '\n';
        if (config.includeFullContext)
            appendFullContext(out, thread, trace, depth, pending.pc);
        appendOutput(out.str());
    }

    std::string locationText(std::uint32_t id) const
    {
        if (id == 0 || id >= locations.size())
            return "<none>";
        const LocationKey& location = locations[id];
        const std::string text = location.textId < strings.size() ? strings[location.textId] : std::string{};
        switch (location.kind)
        {
        case LocationKind::Register:
            return "T" + std::to_string(location.thread) + "/F" + std::to_string(location.frame) +
                "/D" + std::to_string(location.depth) + "/R" + std::to_string(location.index);
        case LocationKind::TableSlot: return text;
        case LocationKind::Global: return "global:" + text;
        case LocationKind::Upvalue: return "upvalue:" + text;
        case LocationKind::Constant: return text;
        case LocationKind::Literal: return text;
        case LocationKind::CallArgument: return "callarg:" + text;
        case LocationKind::CallReturn: return "callret:" + text;
        case LocationKind::Vararg: return "vararg:" + text;
        case LocationKind::Closure: return "closure:" + text;
        case LocationKind::Operation: return "op:" + text;
        case LocationKind::Method: return "method:" + text;
        case LocationKind::Pair: return "pair:" + text;
        case LocationKind::Unknown: return "unknown:" + text;
        default: return "<none>";
        }
    }

    std::string compactLocationText(std::uint32_t id, std::uint32_t contextRegister = 0) const
    {
        if (id != 0 && id < locations.size() && locations[id].kind == LocationKind::Register)
        {
            const LocationKey& value = locations[id];
            if (contextRegister != 0 && contextRegister < locations.size() &&
                locations[contextRegister].kind == LocationKind::Register)
            {
                const LocationKey& context = locations[contextRegister];
                if (value.thread == context.thread && value.frame == context.frame && value.depth == context.depth)
                    return "R" + std::to_string(value.index);
            }
        }
        return locationText(id);
    }

    std::string pathText(std::uint32_t id) const
    {
        if (id == 0)
            return "<untracked>";
        std::vector<std::uint32_t> chain;
        while (id != 0 && id < paths.size())
        {
            chain.push_back(paths[id].location);
            id = paths[id].parent;
        }
        std::reverse(chain.begin(), chain.end());
        std::ostringstream out;
        for (std::size_t i = 0; i < chain.size(); ++i)
        {
            if (i) out << "->";
            out << locationText(chain[i]);
        }
        return out.str();
    }

    std::string historyText(std::uint32_t id) const
    {
        if (id == 0)
            return "<empty>";
        std::vector<std::uint32_t> chain;
        while (id != 0 && id < histories.size())
        {
            chain.push_back(histories[id].sourceLocation);
            id = histories[id].parent;
        }
        std::reverse(chain.begin(), chain.end());
        std::ostringstream out;
        for (std::size_t i = 0; i < chain.size(); ++i)
        {
            if (i) out << "->";
            out << locationText(chain[i]);
        }
        return out.str();
    }


    std::string registerWriteEntryText(std::uint32_t nodeId) const
    {
        if (nodeId == 0 || nodeId >= registerWriteNodes.size())
            return "<unwritten>";
        const RegisterWriteNode node = registerWriteNodes.get(nodeId);
        std::ostringstream out;
        if (node.sourceCount == 0)
        {
            out << "unknown[" << node.destinationWriteIndex << "]{" << node.instruction << '}';
            return out.str();
        }

        if (node.sourceCount > 1)
            out << '{';
        std::size_t sourceIndex = 0;
        forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
            const std::size_t index = sourceIndex++;
            if (index) out << ',';
            out << compactLocationText(source.location, node.destination);
            if (source.sourceWriteNode != 0)
                out << '(' << source.sourceWriteIndex << ')';
        });
        if (node.sourceCount > 1)
            out << '}';
        out << '[' << node.destinationWriteIndex << "]{" << node.instruction << '}';
        if (node.operationLocation != 0)
            out << "->" << locationText(node.operationLocation);
        return out.str();
    }

    std::string registerVersionHistoryText(std::uint32_t registerLocationId,
        std::uint32_t nodeId = std::numeric_limits<std::uint32_t>::max()) const
    {
        if (nodeId == std::numeric_limits<std::uint32_t>::max())
            nodeId = registerWriteVersion(registerLocationId);
        if (nodeId == 0)
            return "<empty>";

        std::vector<std::uint32_t> chain;
        std::unordered_set<std::uint32_t> visited;
        while (nodeId != 0 && nodeId < registerWriteNodes.size() && visited.insert(nodeId).second)
        {
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            if (node.destination != registerLocationId)
                break;
            chain.push_back(nodeId);
            nodeId = node.previousDestinationWrite;
        }
        std::reverse(chain.begin(), chain.end());
        std::ostringstream out;
        for (std::size_t index = 0; index < chain.size(); ++index)
        {
            if (index) out << "->";
            out << registerWriteEntryText(chain[index]);
        }
        return out.str();
    }

    std::string resolvedOriginText(std::uint32_t writeNode) const
    {
        if (writeNode == 0 || writeNode >= registerWriteNodes.size())
            return "<unresolved>";

        struct SearchState
        {
            std::uint32_t nodeId = 0;
            std::size_t parent = std::numeric_limits<std::size_t>::max();
            ProvenanceStep step;
            bool hasStep = false;
            bool terminal = false;
        };

        const std::size_t noParent = std::numeric_limits<std::size_t>::max();
        std::vector<SearchState> states;
        states.push_back({writeNode, noParent, {}, false, false});
        std::vector<std::size_t> pendingStates{0};
        std::unordered_set<std::uint32_t> visitedNodes;

        auto buildPath = [&](std::size_t stateIndex) {
            std::vector<ProvenanceStep> path;
            while (stateIndex != noParent && stateIndex < states.size())
            {
                const SearchState& state = states[stateIndex];
                if (state.hasStep)
                    path.push_back(state.step);
                stateIndex = state.parent;
            }
            std::reverse(path.begin(), path.end());
            return path;
        };

        while (!pendingStates.empty())
        {
            const std::size_t stateIndex = pendingStates.back();
            pendingStates.pop_back();
            if (stateIndex >= states.size())
                continue;

            const SearchState& state = states[stateIndex];
            if (state.terminal)
            {
                const std::vector<ProvenanceStep> path = buildPath(stateIndex);
                if (path.empty())
                    return "<unresolved>";

                std::ostringstream out;
                const ProvenanceStep& terminal = path.back();
                out << compactLocationText(terminal.source, terminal.destination);
                for (auto iterator = path.rbegin(); iterator != path.rend(); ++iterator)
                {
                    const ProvenanceStep& step = *iterator;
                    if (step.operationLocation != 0)
                        out << "->" << locationText(step.operationLocation) << '[' << step.writeNode << ']';
                    out << "->" << compactLocationText(step.destination, step.destination) << '[' << step.writeNode << ']';
                }
                return out.str();
            }

            const std::uint32_t nodeId = state.nodeId;
            if (nodeId == 0 || nodeId >= registerWriteNodes.size() || !visitedNodes.insert(nodeId).second)
                continue;

            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                const ProvenanceStep step{nodeId, node.destination, source.location,
                    source.sourceWriteNode, node.operationLocation};
                if (definitiveOrigin(source.location))
                {
                    states.push_back({0, stateIndex, step, true, true});
                    pendingStates.push_back(states.size() - 1);
                }
                else if (isRegisterLocation(source.location) && source.sourceWriteNode != 0)
                {
                    states.push_back({source.sourceWriteNode, stateIndex, step, true, false});
                    pendingStates.push_back(states.size() - 1);
                }
            });
        }

        return "<unresolved>";
    }

    void recordSegmentedInstruction(ThreadTrace& trace, const FrameTrace& frame, int depth,
        const PendingInstruction& pending, bool confirmed)
    {
        if (!config.captureSegmentedDecompilation || !frame.proto || frame.proto->bytecodeid < 0 || pending.pc < 0)
            return;

        const std::uint64_t key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(frame.proto->bytecodeid)) << 32u) |
            static_cast<std::uint32_t>(pending.pc);
        if (!segmentedInstructionKeys.insert(key).second)
            return;

        SegmentedInstructionRecord record;
        record.executionInstruction = instructions;
        record.threadId = static_cast<std::uint32_t>(trace.id);
        record.frameSerial = frame.serial;
        record.functionIndex = frame.proto->bytecodeid;
        record.depth = depth;
        record.pc = pending.pc;
        record.line = pending.line;
        record.rawInstruction = pending.instruction;
        record.auxiliary = pending.auxiliary;
        record.confirmed = confirmed;

        std::lock_guard lock(segmentedDecompileMutex);
        record.discoverySequence = segmentedInstructions.size();
        segmentedInstructions.push_back(std::move(record));
    }

    struct CapturedRuntimeRegisterValue
    {
        std::uint32_t registerIndex = 0;
        medal::RuntimeValueKind kind = medal::RuntimeValueKind::Nil;
        std::uint64_t payload = 0;
        std::string text;
    };

    void recordFullDecompileInstruction(lua_State* thread, const FrameTrace& frame,
        const PendingInstruction& pending, bool confirmed, bool postStateAvailable,
        std::vector<std::string> symbolizationAnnotations)
    {
        if (!config.captureFullDecompilation || !frame.proto ||
            frame.proto->bytecodeid < 0 || pending.pc < 0)
            return;

        std::vector<CapturedRuntimeRegisterValue> capturedValues;
        if (config.captureFullDecompileValues && confirmed && postStateAvailable &&
            capturesOpaqueRuntimeResult(LUAU_INSN_OP(pending.instruction)))
        {
            const bool captureAllKinds =
                capturesAllRuntimeResultKinds(LUAU_INSN_OP(pending.instruction));
            capturedValues.reserve(pending.usage.writes.size());
            for (int reg : pending.usage.writes)
            {
                const TValue* value = rawValueAfter(thread, thread ? thread->ci : nullptr, reg);
                if (!value)
                    continue;

                CapturedRuntimeRegisterValue captured;
                captured.registerIndex = static_cast<std::uint32_t>(reg);
                switch (value->tt)
                {
                case LUA_TNIL:
                    captured.kind = medal::RuntimeValueKind::Nil;
                    break;
                case LUA_TBOOLEAN:
                    captured.kind = medal::RuntimeValueKind::Boolean;
                    captured.payload = value->value.b ? 1u : 0u;
                    break;
                case LUA_TNUMBER:
                    captured.kind = medal::RuntimeValueKind::Number;
                    static_assert(sizeof(captured.payload) == sizeof(value->value.n));
                    std::memcpy(&captured.payload, &value->value.n, sizeof(captured.payload));
                    break;
                case LUA_TINTEGER:
                    captured.kind = medal::RuntimeValueKind::Integer;
                    captured.payload = static_cast<std::uint64_t>(value->value.l);
                    break;
                case LUA_TSTRING:
                    captured.kind = medal::RuntimeValueKind::String;
                    captured.text.assign(svalue(value), tsvalue(value)->len);
                    break;
                case LUA_TTABLE:
                    if (!hvalue(value))
                        continue;
                    captured.kind = medal::RuntimeValueKind::Table;
                    captured.payload = static_cast<std::uint64_t>(
                        reinterpret_cast<std::uintptr_t>(hvalue(value))
                    );
                    break;
                default:
                    // Closures, userdata, threads, buffers, vectors and host
                    // objects cannot be reconstructed safely as Lua literals.
                    continue;
                }
                if (!captureAllKinds &&
                    captured.kind != medal::RuntimeValueKind::String &&
                    captured.kind != medal::RuntimeValueKind::Table)
                    continue;
                capturedValues.push_back(std::move(captured));
            }
        }

        FullDecompileInstructionRecord record;
        record.frame_serial = frame.serial;
        record.function_index = static_cast<std::uint32_t>(frame.proto->bytecodeid);
        record.program_counter = static_cast<std::uint32_t>(pending.pc);

        std::lock_guard lock(segmentedDecompileMutex);
        const std::uint64_t streamIndex = fullDecompileInstructions.size();
        for (CapturedRuntimeRegisterValue& captured : capturedValues)
        {
            const RuntimeValueSiteKey site{
                record.function_index,
                record.program_counter,
                captured.registerIndex,
                captured.kind,
            };
            auto [siteIterator, siteInserted] =
                fullDecompileRuntimeValueSiteCounts.try_emplace(site, 0);
            (void)siteInserted;
            if (siteIterator->second >= runtimeValueEvidenceLimit(captured.kind))
            {
                ++runtimeValueObservationsCapped;
                continue;
            }
            if (captured.kind == medal::RuntimeValueKind::String)
            {
                auto [iterator, inserted] = fullDecompileValueStringIds.emplace(
                    captured.text,
                    fullDecompileValueStrings.size()
                );
                if (inserted)
                    fullDecompileValueStrings.push_back(std::move(captured.text));
                captured.payload = iterator->second;
            }
            if (!fullDecompileRuntimeValueEvidence.insert({site, captured.payload}).second)
            {
                ++runtimeValueObservationsDeduplicated;
                continue;
            }
            ++siteIterator->second;
            fullDecompileRegisterValues.push_back({
                streamIndex,
                captured.payload,
                captured.registerIndex,
                captured.kind,
            });
        }
        for (std::string& annotation : symbolizationAnnotations)
        {
            if (config.includeDecompilerComments && !annotation.empty())
            {
                fullDecompileSymbolizationAnnotations.push_back({
                    streamIndex,
                    std::move(annotation),
                });
            }
        }
        fullDecompileInstructions.push_back(record);
    }

    void recordRuntimeCallHint(const FrameTrace& frame, const PendingInstruction& pending,
        int argumentCount, int returnCount)
    {
        if ((!config.captureReassembly && !config.captureFullDecompilation &&
             !config.captureSegmentedDecompilation) ||
            !frame.proto || frame.proto->bytecodeid < 0 || pending.pc < 0)
            return;

        const std::uint64_t key =
            (static_cast<std::uint64_t>(static_cast<std::uint32_t>(frame.proto->bytecodeid)) << 32u) |
            static_cast<std::uint32_t>(pending.pc);
        std::lock_guard lock(segmentedDecompileMutex);
        auto [iterator, inserted] = runtimeCallHints.emplace(key, RuntimeCallHintRecord{
            frame.proto->bytecodeid,
            pending.pc,
            argumentCount,
            returnCount,
            1,
        });
        if (!inserted)
        {
            RuntimeCallHintRecord& hint = iterator->second;
            auto mergeObservedWidth = [](std::int32_t& current, std::int32_t observed) {
                // -1 means no reliable observation yet; -2 is an internal
                // permanent conflict marker.  Unknown observations must not
                // erase a width established by a later/earlier reliable one.
                if (observed < 0 || current == -2)
                    return;
                if (current == -1)
                    current = observed;
                else if (current != observed)
                    current = -2;
            };
            mergeObservedWidth(hint.argumentCount, argumentCount);
            mergeObservedWidth(hint.returnCount, returnCount);
            ++hint.observations;
        }
    }

    std::vector<std::string> captureCallArguments(const PendingInstruction& pending,
        int firstArgument, int argumentCount) const
    {
        const int availableArgumentRegisters = std::max(
            0,
            static_cast<int>(pending.preValues.size()) - std::max(0, firstArgument)
        );
        const int boundedArgumentCount = std::clamp(argumentCount, 0, availableArgumentRegisters);
        std::vector<std::string> arguments;
        arguments.reserve(static_cast<std::size_t>(boundedArgumentCount));
        for (int index = 0; index < boundedArgumentCount; ++index)
            arguments.push_back(traceValueToLuauExpression(valueBefore(pending, firstArgument + index)));
        return arguments;
    }

    void recordSegmentedCall(ThreadTrace& trace, const FrameTrace& frame, int depth,
        const PendingInstruction& pending, std::string functionExpression, int firstArgument,
        int argumentCount, int returnCount, bool instanceCall)
    {
        if (!config.captureSegmentedDecompilation || functionExpression.empty())
            return;

        SegmentedCallRecord call;
        call.executionInstruction = instructions;
        call.threadId = static_cast<std::uint32_t>(trace.id);
        call.frameSerial = frame.serial;
        call.functionIndex = frame.proto ? frame.proto->bytecodeid : -1;
        call.depth = depth;
        call.pc = pending.pc;
        call.functionExpression = std::move(functionExpression);
        call.instanceCall = instanceCall;
        call.argumentExpressions = captureCallArguments(pending, firstArgument, argumentCount);
        call.argumentCount = static_cast<std::int32_t>(call.argumentExpressions.size());
        call.returnCount = returnCount;

        std::lock_guard lock(segmentedDecompileMutex);
        segmentedCalls.push_back(std::move(call));
    }

    [[nodiscard]] RuntimeDecompileSnapshot makeRuntimeDecompileSnapshot() const
    {
        RuntimeDecompileSnapshot snapshot;
        snapshot.luauVersion = CUSTOM_LUAU_SOURCE_VERSION;
        snapshot.flags = publishedFlags.load(std::memory_order_acquire);
        snapshot.status = publishedStatus.load(std::memory_order_acquire);
        snapshot.totalExecutedInstructions = publishedInstructionCount.load(std::memory_order_acquire);
        snapshot.runtimeValueObservationsDeduplicated = runtimeValueObservationsDeduplicated;
        snapshot.runtimeValueObservationsCapped = runtimeValueObservationsCapped;
        snapshot.includeComments = config.includeDecompilerComments;
        {
            std::lock_guard lock(decompileSnapshotMutex);
            snapshot.compiledBytecode.assign(compiledBytecode.begin(), compiledBytecode.end());
            snapshot.chunkName = chunk;
            snapshot.executionError = finalError;
        }
        {
            std::lock_guard lock(segmentedDecompileMutex);
            snapshot.instructions = fullDecompileInstructions;
            snapshot.registerValues = fullDecompileRegisterValues;
            snapshot.runtimeValueStrings = fullDecompileValueStrings;
            if (config.includeDecompilerComments)
                snapshot.symbolizationAnnotations = fullDecompileSymbolizationAnnotations;
            snapshot.callHints.reserve(runtimeCallHints.size());
            for (const auto& [key, hint] : runtimeCallHints)
            {
                (void)key;
                RuntimeCallHintRecord published = hint;
                if (published.argumentCount < 0)
                    published.argumentCount = -1;
                if (published.returnCount < 0)
                    published.returnCount = -1;
                snapshot.callHints.push_back(std::move(published));
            }
        }
        std::sort(snapshot.callHints.begin(), snapshot.callHints.end(),
            [](const RuntimeCallHintRecord& left, const RuntimeCallHintRecord& right) {
                if (left.functionIndex != right.functionIndex)
                    return left.functionIndex < right.functionIndex;
                return left.pc < right.pc;
            });
        return snapshot;
    }

    [[nodiscard]] RuntimeDecompileSnapshot takeRuntimeDecompileSnapshot()
    {
        RuntimeDecompileSnapshot snapshot;
        snapshot.luauVersion = CUSTOM_LUAU_SOURCE_VERSION;
        snapshot.flags = publishedFlags.load(std::memory_order_acquire);
        snapshot.status = publishedStatus.load(std::memory_order_acquire);
        snapshot.totalExecutedInstructions = publishedInstructionCount.load(std::memory_order_acquire);
        snapshot.runtimeValueObservationsDeduplicated = runtimeValueObservationsDeduplicated;
        snapshot.runtimeValueObservationsCapped = runtimeValueObservationsCapped;
        snapshot.includeComments = config.includeDecompilerComments;
        {
            std::lock_guard lock(decompileSnapshotMutex);
            snapshot.compiledBytecode.assign(compiledBytecode.begin(), compiledBytecode.end());
            snapshot.chunkName = chunk;
            snapshot.executionError = finalError;
        }
        {
            std::lock_guard lock(segmentedDecompileMutex);
            snapshot.instructions = std::move(fullDecompileInstructions);
            snapshot.registerValues = std::move(fullDecompileRegisterValues);
            snapshot.runtimeValueStrings = std::move(fullDecompileValueStrings);
            if (config.includeDecompilerComments)
                snapshot.symbolizationAnnotations = std::move(fullDecompileSymbolizationAnnotations);
            snapshot.callHints.reserve(runtimeCallHints.size());
            for (const auto& [key, hint] : runtimeCallHints)
            {
                (void)key;
                RuntimeCallHintRecord published = hint;
                if (published.argumentCount < 0)
                    published.argumentCount = -1;
                if (published.returnCount < 0)
                    published.returnCount = -1;
                snapshot.callHints.push_back(std::move(published));
            }
            fullDecompileValueStringIds.clear();
            fullDecompileValueStringIds.rehash(0);
            fullDecompileRuntimeValueSiteCounts.clear();
            fullDecompileRuntimeValueSiteCounts.rehash(0);
            fullDecompileRuntimeValueEvidence.clear();
            fullDecompileRuntimeValueEvidence.rehash(0);
        }
        std::sort(snapshot.callHints.begin(), snapshot.callHints.end(),
            [](const RuntimeCallHintRecord& left, const RuntimeCallHintRecord& right) {
                if (left.functionIndex != right.functionIndex)
                    return left.functionIndex < right.functionIndex;
                return left.pc < right.pc;
            });
        return snapshot;
    }

    struct ScalarDispatcherDetection
    {
        bool detected = false;
        std::uint32_t destination = 0;
        std::uint32_t frameSerial = 0;
        std::uint32_t registerIndex = 0;
        std::uint64_t branchReads = 0;
        std::uint64_t numericWrites = 0;
        std::uint64_t totalWrites = 0;
        std::uint32_t distinctBranchSites = 0;
        std::uint32_t distinctWriterSites = 0;
        std::uint32_t distinctNumericStates = 0;
        std::uint32_t maximumVersionFanout = 0;
        std::uint64_t score = 0;
        std::vector<std::uint32_t> dispatcherDestinations;
    };

    [[nodiscard]] ScalarDispatcherDetection detectScalarVmDispatcher() const
    {
        struct Candidate
        {
            std::uint32_t frameSerial = 0;
            std::uint64_t branchReads = 0;
            std::uint64_t totalWrites = 0;
            std::uint64_t numericWrites = 0;
            std::uint64_t branchSiteMask = 0;
            std::uint64_t writerSiteMask = 0;
            std::uint64_t numericStateMask = 0;
            std::uint32_t branchVersions = 0;
            std::uint32_t maximumVersionFanout = 0;
        };

        auto mix = [](std::uint64_t value) {
            value ^= value >> 30u;
            value *= 0xbf58476d1ce4e5b9ull;
            value ^= value >> 27u;
            value *= 0x94d049bb133111ebull;
            value ^= value >> 31u;
            return value;
        };
        auto maskBit = [&](std::uint64_t value) {
            return 1ull << (mix(value) & 63u);
        };

        std::unordered_map<std::uint32_t, Candidate> candidates;
        std::unordered_map<std::uint32_t, std::uint32_t> branchUsesByNode;
        candidates.reserve(static_cast<std::size_t>(
            std::min<std::uint64_t>(vmBranches.size() / 2u + 16u, 65'536u)));
        branchUsesByNode.reserve(static_cast<std::size_t>(
            std::min<std::uint64_t>(vmBranches.size() + 16u, 262'144u)));

        for (std::uint64_t rawIndex = 0; rawIndex < vmBranches.size(); ++rawIndex)
        {
            const VmBranchRecord branch = vmBranches.get(
                static_cast<std::uint32_t>(rawIndex));
            const std::uint64_t branchSite =
                (static_cast<std::uint64_t>(branch.functionIndex) << 32u) |
                branch.programCounter;

            auto observeOperand = [&](std::uint32_t rootNode) {
                struct Pending
                {
                    std::uint32_t node = 0;
                    std::uint8_t depth = 0;
                };
                std::array<Pending, 24> pending{};
                std::array<std::uint32_t, 24> seen{};
                std::size_t pendingCount = 0;
                std::size_t seenCount = 0;
                if (rootNode != 0 && rootNode < registerWriteNodes.size())
                    pending[pendingCount++] = {rootNode, 0};

                while (pendingCount != 0)
                {
                    const Pending current = pending[--pendingCount];
                    if (std::find(seen.begin(), seen.begin() + seenCount,
                            current.node) != seen.begin() + seenCount)
                    {
                        continue;
                    }
                    seen[seenCount++] = current.node;

                    const RegisterWriteNode node = registerWriteNodes.get(current.node);
                    if ((node.destination & 0x80000000u) != 0)
                    {
                        Candidate& candidate = candidates[node.destination];
                        candidate.frameSerial = node.frameSerial != 0
                            ? node.frameSerial
                            : encodedVmRegisterFrame(node.destination);
                        ++candidate.branchReads;
                        candidate.branchSiteMask |= maskBit(branchSite);
                        ++branchUsesByNode[current.node];
                    }

                    if (current.depth >= 3 || pendingCount >= pending.size())
                        continue;
                    forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                        if (source.sourceWriteNode == 0 ||
                            source.sourceWriteNode >= registerWriteNodes.size() ||
                            pendingCount >= pending.size())
                        {
                            return;
                        }
                        pending[pendingCount++] = {
                            source.sourceWriteNode,
                            static_cast<std::uint8_t>(current.depth + 1u),
                        };
                    });
                }
            };

            observeOperand(branch.firstWriteNode);
            observeOperand(branch.secondWriteNode);
        }

        for (const auto& [nodeId, uses] : branchUsesByNode)
        {
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            auto candidate = candidates.find(node.destination);
            if (candidate == candidates.end())
                continue;
            ++candidate->second.branchVersions;
            candidate->second.maximumVersionFanout = std::max(
                candidate->second.maximumVersionFanout, uses);
        }

        for (std::uint64_t rawNode = 1; rawNode < registerWriteNodes.size(); ++rawNode)
        {
            const std::uint32_t nodeId = static_cast<std::uint32_t>(rawNode);
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            auto candidate = candidates.find(node.destination);
            if (candidate == candidates.end())
                continue;
            Candidate& stats = candidate->second;
            ++stats.totalWrites;
            const std::uint64_t writerSite =
                (static_cast<std::uint64_t>(node.functionIndex) << 32u) |
                node.programCounter;
            stats.writerSiteMask |= maskBit(writerSite);
            const ValueFingerprint identity = autonomousNodeIdentity(nodeId);
            if (const std::optional<std::int64_t> state = fingerprintInteger(identity))
            {
                ++stats.numericWrites;
                stats.numericStateMask |= maskBit(static_cast<std::uint64_t>(*state));
            }
        }

        ScalarDispatcherDetection best;
        for (const auto& [destination, stats] : candidates)
        {
            const std::uint32_t branchSites = std::popcount(stats.branchSiteMask);
            const std::uint32_t writerSites = std::popcount(stats.writerSiteMask);
            const std::uint32_t numericStates = std::popcount(stats.numericStateMask);
            const std::uint64_t reusedReads = stats.branchReads > stats.branchVersions
                ? stats.branchReads - stats.branchVersions
                : 0;
            const std::uint64_t score = stats.branchReads * 16u +
                reusedReads * 32u + stats.numericWrites * 2u +
                static_cast<std::uint64_t>(branchSites) * 64u +
                static_cast<std::uint64_t>(numericStates) * 32u +
                static_cast<std::uint64_t>(stats.maximumVersionFanout) * 128u;
            const bool fullDispatcher = stats.branchReads >= 6 && branchSites >= 3 &&
                stats.numericWrites >= 3 && numericStates >= 3 && writerSites >= 2 &&
                stats.maximumVersionFanout >= 2 && reusedReads >= 2 &&
                stats.numericWrites * 4u >= stats.totalWrites;
            // Very small Prometheus payloads can compile to only two virtual
            // states.  They still expose the characteristic invariant that a
            // single version of the scalar PC is consumed by both the loop
            // guard and a separate dispatch comparison.  Requiring repeated
            // use of the exact immutable version rejects ordinary one-branch
            // numeric loops without imposing an arbitrary minimum VM size.
            const bool compactDispatcher = stats.branchReads >= 3 &&
                branchSites >= 2 && stats.numericWrites >= 1 &&
                numericStates >= 1 && writerSites >= 1 &&
                stats.maximumVersionFanout >= 2 && reusedReads >= 1 &&
                stats.numericWrites * 8u >= stats.totalWrites;
            // A one-block Vmify container has no binary dispatch tree at all:
            // its virtual PC is only the while guard.  In that degenerate
            // case, require the surrounding Prometheus closure/upvalue and
            // table-management footprint before accepting the weaker scalar
            // signal; a normal standalone countdown loop does not satisfy it.
            const bool oneBlockDispatcher = stats.branchReads >= 1 &&
                branchSites >= 1 && stats.numericWrites >= 1 &&
                numericStates >= 1 && writerSites >= 2 && stats.totalWrites >= 2 &&
                stats.numericWrites * 8u >= stats.totalWrites &&
                vmTableAccesses.size() >= 2 && autonomousExecutedFunctions.size() >= 4;
            const bool detected = fullDispatcher || compactDispatcher ||
                oneBlockDispatcher;
            if (detected)
                best.dispatcherDestinations.push_back(destination);
            if ((best.detected && (!detected || score <= best.score)) ||
                (!best.detected && !detected && score <= best.score))
                continue;

            best.detected = detected;
            best.destination = destination;
            best.frameSerial = stats.frameSerial != 0
                ? stats.frameSerial
                : encodedVmRegisterFrame(destination);
            best.registerIndex = encodedVmRegisterIndex(destination);
            best.branchReads = stats.branchReads;
            best.numericWrites = stats.numericWrites;
            best.totalWrites = stats.totalWrites;
            best.distinctBranchSites = branchSites;
            best.distinctWriterSites = writerSites;
            best.distinctNumericStates = numericStates;
            best.maximumVersionFanout = stats.maximumVersionFanout;
            best.score = score;
        }
        std::sort(best.dispatcherDestinations.begin(),
            best.dispatcherDestinations.end());
        best.dispatcherDestinations.erase(std::unique(
            best.dispatcherDestinations.begin(),
            best.dispatcherDestinations.end()),
            best.dispatcherDestinations.end());
        return best;
    }

    [[nodiscard]] LuaVmDevirtualizationResult makeConcreteVmEffectSlice(
        LuaVmDevirtualizationResult result,
        LuaVmProfile detectedProfile,
        std::string_view detectionReason,
        const ScalarDispatcherDetection* scalarDispatcher = nullptr
    ) const
    {
        result.detectedProfile = detectedProfile;

        auto observableRoot = [](const AutonomousTrigger& trigger) {
            if (trigger.kind != AutonomousTriggerKind::NativeCall)
                return true;
            static constexpr std::array<std::string_view, 2> roots{
                "print", "warn",
            };
            return std::find(roots.begin(), roots.end(), trigger.calleeExpression) != roots.end();
        };
        std::vector<const AutonomousTrigger*> roots;
        for (const AutonomousTrigger& trigger : autonomousTriggers)
        {
            if (observableRoot(trigger))
                roots.push_back(&trigger);
        }
        if (roots.empty())
        {
            result.error =
                "no observable native effects survived the VM trace; the script may "
                "have terminated before its virtual payload was entered";
            return result;
        }

        const std::uint64_t nodeCount = registerWriteNodes.size();
        std::vector<std::uint64_t> selected(
            static_cast<std::size_t>((nodeCount + 63u) / 64u), 0);
        std::vector<std::uint32_t> pendingNodes;
        pendingNodes.reserve(roots.size() * 4u + 64u);
        auto enqueue = [&](std::uint32_t nodeId) {
            if (nodeId != 0 && nodeId < nodeCount)
                pendingNodes.push_back(nodeId);
        };
        std::unordered_map<std::uint32_t, const AutonomousTrigger*> resultOwners;
        for (const AutonomousTrigger& trigger : autonomousTriggers)
        {
            for (std::uint32_t nodeId : trigger.resultWriteNodes)
            {
                if (nodeId != 0)
                    resultOwners[nodeId] = &trigger;
            }
        }
        for (const AutonomousTrigger* trigger : roots)
        {
            enqueue(trigger->calleeWriteNode);
            enqueue(trigger->receiverWriteNode);
            enqueue(trigger->keyWriteNode);
            for (const AutonomousOperand& argument : trigger->arguments)
                enqueue(argument.writeNode);
        }

        std::uint64_t selectedNodeCount = 0;
        std::uint64_t scalarVregReads = 0;
        std::uint64_t scalarVregWrites = 0;
        std::unordered_set<std::uint32_t> selectedScalarRegisters;
        std::unordered_set<std::uint32_t> scalarDispatcherFrames;
        std::unordered_set<std::uint32_t> scalarDispatcherDestinations;
        if (scalarDispatcher)
        {
            for (std::uint32_t destination : scalarDispatcher->dispatcherDestinations)
            {
                scalarDispatcherDestinations.insert(destination);
                scalarDispatcherFrames.insert(encodedVmRegisterFrame(destination));
            }
            if (scalarDispatcher->destination != 0)
            {
                scalarDispatcherDestinations.insert(scalarDispatcher->destination);
                scalarDispatcherFrames.insert(scalarDispatcher->frameSerial);
            }
        }
        while (!pendingNodes.empty())
        {
            const std::uint32_t nodeId = pendingNodes.back();
            pendingNodes.pop_back();
            const std::size_t word = nodeId / 64u;
            const std::uint64_t mask = 1ull << (nodeId % 64u);
            if ((selected[word] & mask) != 0)
                continue;
            selected[word] |= mask;
            ++selectedNodeCount;

            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            const std::uint32_t nodeFrame = (node.destination & 0x80000000u) != 0
                ? encodedVmRegisterFrame(node.destination)
                : node.frameSerial;
            if (scalarDispatcher && scalarDispatcherFrames.contains(nodeFrame) &&
                (node.destination & 0x80000000u) != 0)
            {
                ++scalarVregWrites;
                selectedScalarRegisters.insert(node.destination);
            }
            forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                if (scalarDispatcher && source.sourceWriteNode != 0 &&
                    source.sourceWriteNode < registerWriteNodes.size())
                {
                    const RegisterWriteNode sourceNode =
                        registerWriteNodes.get(source.sourceWriteNode);
                    if ((sourceNode.destination & 0x80000000u) != 0 &&
                        scalarDispatcherFrames.contains(
                            encodedVmRegisterFrame(sourceNode.destination)))
                    {
                        ++scalarVregReads;
                    }
                }
                enqueue(source.sourceWriteNode);
            });
            if (const auto producer = resultOwners.find(nodeId);
                producer != resultOwners.end())
            {
                enqueue(producer->second->calleeWriteNode);
                enqueue(producer->second->receiverWriteNode);
                for (const AutonomousOperand& argument : producer->second->arguments)
                enqueue(argument.writeNode);
            }
        }
        if (scalarDispatcher)
        {
            for (std::uint32_t destination : scalarDispatcherDestinations)
                selectedScalarRegisters.erase(destination);
            result.virtualRegisterReads += scalarVregReads;
            result.virtualRegisterWrites += scalarVregWrites;
        }
        auto selectedNode = [&](std::uint32_t nodeId) {
            if (nodeId == 0 || nodeId >= nodeCount)
                return false;
            return (selected[nodeId / 64u] & (1ull << (nodeId % 64u))) != 0;
        };

        struct SelectedTableStats
        {
            std::uint64_t reads = 0;
            std::uint64_t writes = 0;
            std::uint32_t firstFrame = 0;
            bool crossFrame = false;
        };
        std::unordered_map<ValueFingerprint, SelectedTableStats, ValueFingerprintHash>
            selectedTables;
        for (std::uint64_t rawIndex = 0; rawIndex < vmTableAccesses.size(); ++rawIndex)
        {
            const VmTableAccess access = vmTableAccesses.get(
                static_cast<std::uint32_t>(rawIndex));
            if (!selectedNode(access.valueWriteNode) &&
                !selectedNode(access.exactSourceWriteNode) &&
                !selectedNode(access.receiverWriteNode))
            {
                continue;
            }
            SelectedTableStats& stats = selectedTables[access.tableIdentity];
            if (stats.firstFrame == 0)
                stats.firstFrame = access.frameSerial;
            else if (stats.firstFrame != access.frameSerial)
                stats.crossFrame = true;
            if (access.kind == static_cast<std::uint8_t>(VmTableAccessKind::Read))
            {
                ++stats.reads;
                ++result.virtualRegisterReads;
            }
            else
            {
                ++stats.writes;
                ++result.virtualRegisterWrites;
            }
        }
        std::uint64_t vregTables = 0;
        for (const auto& [identity, stats] : selectedTables)
        {
            (void)identity;
            if (stats.reads != 0 && stats.writes != 0 && stats.crossFrame)
                ++vregTables;
        }
        for (std::uint64_t rawIndex = 0; rawIndex < vmBranches.size(); ++rawIndex)
        {
            const VmBranchRecord branch = vmBranches.get(
                static_cast<std::uint32_t>(rawIndex));
            if (selectedNode(branch.firstWriteNode) || selectedNode(branch.secondWriteNode))
                ++result.retainedBranches;
        }

        auto join = [](const std::vector<std::string>& values,
                       std::string_view separator = ", ") {
            std::ostringstream out;
            for (std::size_t index = 0; index < values.size(); ++index)
            {
                if (index != 0)
                    out << separator;
                out << values[index];
            }
            return out.str();
        };
        auto callable = [](std::string expression) {
            bool simple = !expression.empty();
            std::size_t start = 0;
            while (simple && start < expression.size())
            {
                const std::size_t separator = expression.find('.', start);
                const std::string_view part(
                    expression.data() + start,
                    (separator == std::string::npos ? expression.size() : separator) - start);
                simple = autonomousIdentifier(part);
                if (separator == std::string::npos)
                    break;
                start = separator + 1;
            }
            return simple ? expression : "(" + expression + ")";
        };
        auto valueExpression = [&](std::string_view value) {
            if (const auto native = autonomousNativeValuePaths.find(std::string(value));
                native != autonomousNativeValuePaths.end())
            {
                return native->second;
            }
            return autonomousValueExpression(value);
        };
        auto leafExpression = [&](std::uint32_t nodeId) {
            if (nodeId == 0 || nodeId >= registerWriteNodes.size())
                return std::string{"nil"};
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            if (node.valueId != 0 && node.valueId < strings.size())
                return valueExpression(strings[node.valueId]);
            if (const std::optional<std::string> scalar =
                    vmScalarLiteral(autonomousNodeIdentity(nodeId)))
            {
                return *scalar;
            }
            const ValueFingerprint identity = autonomousNodeIdentity(nodeId);
            if (identity.type == LUA_TTABLE)
                return std::string{"{}"};
            return std::string{"nil"};
        };
        auto operationName = [&](std::uint32_t location) {
            if (location == 0 || location >= locations.size())
                return std::string{};
            const LocationKey& key = locations[location];
            std::string text = key.textId < strings.size()
                ? strings[key.textId]
                : std::string{};
            if (const std::size_t marker = text.find("@I"); marker != std::string::npos)
                text.resize(marker);
            return text;
        };
        auto locationExpression = [&](std::uint32_t location) {
            if (location == 0 || location >= locations.size())
                return std::string{"nil"};
            const LocationKey& key = locations[location];
            const std::string_view text = storedString(key.textId);
            if (key.kind == LocationKind::Global && !text.empty())
                return std::string{text};
            if (const auto terminal = autonomousTerminalValues.find(location);
                terminal != autonomousTerminalValues.end())
            {
                return valueExpression(terminal->second);
            }
            if (key.kind == LocationKind::Constant)
            {
                if (const std::size_t separator = text.find('=');
                    separator != std::string_view::npos)
                {
                    return valueExpression(text.substr(separator + 1));
                }
            }
            if (key.kind == LocationKind::Literal || key.kind == LocationKind::Closure)
                return valueExpression(text);
            return std::string{"nil"};
        };

        std::unordered_map<std::uint32_t, std::string> expressionCache;
        std::function<std::string(std::uint32_t, std::unordered_set<std::uint32_t>&)>
            renderNode;
        std::function<std::string(const AutonomousTrigger&,
            std::unordered_set<std::uint32_t>&)> renderCall;
        auto contradictsObservedType = [](std::string_view expression,
                                          std::string_view observed) {
            const std::size_t separator = observed.find(':');
            if (separator == std::string_view::npos)
                return false;
            const std::string_view observedType = observed.substr(0, separator);

            while (!expression.empty() &&
                   std::isspace(static_cast<unsigned char>(expression.front())))
            {
                expression.remove_prefix(1);
            }
            while (!expression.empty() &&
                   std::isspace(static_cast<unsigned char>(expression.back())))
            {
                expression.remove_suffix(1);
            }

            std::string_view expressionType;
            if (expression == "nil")
                expressionType = "nil";
            else if (expression == "true" || expression == "false")
                expressionType = "boolean";
            else if (!expression.empty() &&
                     (expression.front() == '\"' || expression.front() == '\''))
                expressionType = "string";
            else if (expression == "{}")
                expressionType = "table";
            else if (expression.starts_with("function("))
                expressionType = "function";
            else if (expression.starts_with("string.format(") ||
                     expression.starts_with("table.concat(") ||
                     expression.starts_with("tostring(") ||
                     expression.starts_with("type(") ||
                     expression.starts_with("typeof(") ||
                     expression.find(" .. ") != std::string_view::npos)
                expressionType = "string";

            return !expressionType.empty() && expressionType != observedType;
        };
        auto renderOperand = [&](const AutonomousOperand& operand,
                                 std::unordered_set<std::uint32_t>& active) {
            std::string expression = renderNode(operand.writeNode, active);
            if ((expression.empty() || expression == "nil" ||
                 contradictsObservedType(expression, operand.observedValue)) &&
                !operand.observedValue.empty())
            {
                expression = valueExpression(operand.observedValue);
            }
            return expression;
        };
        auto renderablePureCall = [](const AutonomousTrigger& trigger) {
            if (trigger.kind != AutonomousTriggerKind::NativeCall ||
                trigger.resultWriteNodes.size() != 1)
            {
                return false;
            }
            static constexpr std::array<std::string_view, 17> calls{
                "string.format", "table.concat", "tostring", "tonumber",
                "type", "typeof", "math.abs", "math.ceil", "math.floor",
                "math.max", "math.min", "math.sqrt", "math.log", "math.exp",
                "math.sin", "math.cos", "math.tan",
            };
            return std::find(calls.begin(), calls.end(), trigger.calleeExpression) !=
                calls.end();
        };
        renderCall = [&](const AutonomousTrigger& trigger,
                         std::unordered_set<std::uint32_t>& active) {
            if (trigger.kind == AutonomousTriggerKind::InstanceNamecall)
            {
                std::string receiver = renderNode(trigger.receiverWriteNode, active);
                if ((receiver.empty() || receiver == "nil") &&
                    !trigger.receiverExpression.empty())
                {
                    receiver = trigger.receiverExpression;
                }
                std::vector<std::string> arguments;
                for (const AutonomousOperand& operand : trigger.arguments)
                    arguments.push_back(renderOperand(operand, active));
                if (autonomousIdentifier(trigger.member))
                    return callable(std::move(receiver)) + ":" + trigger.member +
                        "(" + join(arguments) + ")";
                arguments.insert(arguments.begin(), receiver);
                return callable(std::move(receiver)) + "[\"" +
                    escapeText(trigger.member) + "\"](" + join(arguments) + ")";
            }

            std::string callee = trigger.calleeExpression;
            if (callee.empty())
                callee = renderNode(trigger.calleeWriteNode, active);
            if (callee.empty() || callee == "nil")
                return std::string{};
            std::vector<std::string> arguments;
            arguments.reserve(trigger.arguments.size());
            for (const AutonomousOperand& operand : trigger.arguments)
                arguments.push_back(renderOperand(operand, active));
            return callable(std::move(callee)) + "(" + join(arguments) + ")";
        };
        renderNode = [&](std::uint32_t nodeId,
                         std::unordered_set<std::uint32_t>& active) -> std::string {
            if (nodeId == 0 || nodeId >= registerWriteNodes.size())
                return "nil";
            if (const auto cached = expressionCache.find(nodeId);
                cached != expressionCache.end())
            {
                return cached->second;
            }
            if (active.size() >= 128 || !active.insert(nodeId).second)
                return leafExpression(nodeId);

            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            std::string expression;
            if (const auto producer = resultOwners.find(nodeId);
                producer != resultOwners.end() && renderablePureCall(*producer->second))
            {
                expression = renderCall(*producer->second, active);
            }
            else
            {
                std::vector<std::string> sources;
                std::vector<ValueFingerprint> sourceIdentities;
                sources.reserve(std::min<std::uint32_t>(node.sourceCount, 8u));
                sourceIdentities.reserve(std::min<std::uint32_t>(node.sourceCount, 8u));
                forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                    if (sources.size() >= 8)
                        return;
                    if (source.sourceWriteNode != 0)
                    {
                        sources.push_back(renderNode(source.sourceWriteNode, active));
                        sourceIdentities.push_back(
                            autonomousNodeIdentity(source.sourceWriteNode));
                    }
                    else if (source.tableLoadIndex != 0 &&
                        source.tableLoadIndex < tableLoadSnapshots.size())
                    {
                        const StoredTableLoadSnapshot load =
                            tableLoadSnapshots.get(source.tableLoadIndex);
                        const std::string_view nativePath = storedString(load.nativePathId);
                        sources.push_back(nativePath.empty()
                            ? valueExpression(storedString(load.valueId))
                            : std::string{nativePath});
                        sourceIdentities.push_back(load.identity);
                    }
                    else
                    {
                        sources.push_back(locationExpression(source.location));
                        sourceIdentities.push_back(ValueFingerprint{});
                    }
                });

                const std::string operation = operationName(node.operationLocation);
                auto knownSourcesAre = [&](auto&& predicate) {
                    return std::all_of(sourceIdentities.begin(), sourceIdentities.end(),
                        [&](const ValueFingerprint& identity) {
                            return identity.type < 0 || predicate(identity.type);
                        });
                };
                const bool numericSources = knownSourcesAre([](int type) {
                    return type == LUA_TNUMBER || type == LUA_TINTEGER;
                });
                const bool concatenableSources = knownSourcesAre([](int type) {
                    return type == LUA_TSTRING || type == LUA_TNUMBER ||
                        type == LUA_TINTEGER;
                });
                auto obviouslyInvalidScalar = [](std::string_view expression) {
                    return expression == "nil" || expression == "true" ||
                        expression == "false" || expression == "{}" ||
                        expression.starts_with("function(");
                };
                const bool renderedScalarSources = std::none_of(
                    sources.begin(), sources.end(), obviouslyInvalidScalar);
                const bool validNumericSources = numericSources && renderedScalarSources;
                auto binary = [&](std::string_view symbol, bool reverse = false) {
                    if (sources.size() < 2)
                        return sources.empty() ? std::string{"nil"} : sources.front();
                    return "(" + (reverse ? sources[1] : sources[0]) + " " +
                        std::string(symbol) + " " +
                        (reverse ? sources[0] : sources[1]) + ")";
                };
                if ((operation == "ADD" || operation == "ADDK" ||
                    operation == "FORNLOOP_ADD") && validNumericSources) expression = binary("+");
                else if ((operation == "SUB" || operation == "SUBK") && validNumericSources) expression = binary("-");
                else if (operation == "SUBRK" && validNumericSources) expression = binary("-", true);
                else if ((operation == "MUL" || operation == "MULK") && validNumericSources) expression = binary("*");
                else if ((operation == "DIV" || operation == "DIVK") && validNumericSources) expression = binary("/");
                else if (operation == "DIVRK" && validNumericSources) expression = binary("/", true);
                else if ((operation == "MOD" || operation == "MODK") && validNumericSources) expression = binary("%");
                else if ((operation == "POW" || operation == "POWK") && validNumericSources) expression = binary("^");
                else if ((operation == "IDIV" || operation == "IDIVK") && validNumericSources) expression = binary("//");
                else if (operation == "AND" || operation == "ANDK") expression = binary("and");
                else if (operation == "OR" || operation == "ORK") expression = binary("or");
                else if (operation == "CONCAT" && !sources.empty() &&
                    concatenableSources && renderedScalarSources)
                    expression = "(" + join(sources, " .. ") + ")";
                else if (operation == "NOT" && !sources.empty())
                    expression = "not (" + sources.front() + ")";
                else if (operation == "MINUS" && !sources.empty() && validNumericSources)
                    expression = "-(" + sources.front() + ")";
                else if (operation == "LENGTH" && !sources.empty())
                    expression = "#(" + sources.front() + ")";
                else if (operation == "TABLE_GET" && !sources.empty())
                    expression = sources.front();
                else if (operation.starts_with("NATIVE_CALL:") && !sources.empty())
                {
                    std::vector<std::string> arguments(sources.begin() + 1, sources.end());
                    expression = callable(operation.substr(12)) + "(" + join(arguments) + ")";
                }
                else if (operation == "ADD" || operation == "ADDK" ||
                    operation == "FORNLOOP_ADD" || operation == "SUB" ||
                    operation == "SUBK" || operation == "SUBRK" ||
                    operation == "MUL" || operation == "MULK" ||
                    operation == "DIV" || operation == "DIVK" ||
                    operation == "DIVRK" || operation == "MOD" ||
                    operation == "MODK" || operation == "POW" ||
                    operation == "POWK" || operation == "IDIV" ||
                    operation == "IDIVK" || operation == "CONCAT" ||
                    operation == "MINUS")
                {
                    expression = leafExpression(nodeId);
                }
                else if (!sources.empty())
                    expression = sources.front();
                else
                    expression = leafExpression(nodeId);
            }

            const std::string fallback = leafExpression(nodeId);
            if (expression.empty() || expression == "nil" || expression.size() > 768)
                expression = fallback;
            active.erase(nodeId);
            expressionCache[nodeId] = expression;
            return expression;
        };

        std::ostringstream source;
        std::ostringstream ir;
        source << "local function devirtualized_main(...)\n";
        ir << "Custom Luau concrete vreg effect IR\n"
           << "profile: " << luaVmProfileName(detectedProfile) << '\n'
           << "selection: native-effect backward slice\n"
           << "selected_write_nodes: " << selectedNodeCount << '\n'
           << "cross_frame_vreg_tables: " << vregTables << "\n\n";
        if (scalarDispatcher)
        {
            ir << "scalar_dispatchers: "
               << scalarDispatcher->dispatcherDestinations.size() << '\n'
               << "scalar_dispatch_frame: " << scalarDispatcher->frameSerial << '\n'
               << "scalar_dispatch_register: r" << scalarDispatcher->registerIndex << '\n'
               << "scalar_dispatch_branch_reads: " << scalarDispatcher->branchReads << '\n'
               << "selected_scalar_vregs: " << selectedScalarRegisters.size()
               << "\n\n";
        }
        std::uint64_t rootIndex = 0;
        for (const AutonomousTrigger* trigger : roots)
        {
            std::unordered_set<std::uint32_t> activeNodes;
            const std::string call = renderCall(*trigger, activeNodes);
            if (call.empty())
                continue;
            source << call << '\n';
            ir << "effect " << rootIndex++ << ": " << call << '\n';
            ++result.retainedCalls;
        }
        source << "end\nreturn devirtualized_main(...)\n";

        result.virtualFunctions = 1;
        result.virtualInstructions = std::max<std::uint64_t>(1, rootIndex);
        result.source = source.str();
        result.semanticIr = ir.str();

        Luau::CompileOptions compileOptions;
        compileOptions.optimizationLevel = 1;
        compileOptions.debugLevel = 2;
        const std::string compiled = Luau::compile(result.source, compileOptions);
        if (compiled.empty() || compiled.front() == '\0')
        {
            result.error = "concrete vreg effect slice did not compile";
            return result;
        }
        result.bytecode.assign(compiled.begin(), compiled.end());

        bool llvmOptimized = false;
        std::string llvmDiagnostic;
        const LlvmLuauBytecodeOptimizationResult optimized =
            optimizeLuauBytecodeWithLlvm(result.bytecode);
        if (optimized.ok && !optimized.bytecode.empty())
        {
            result.bytecode = optimized.bytecode;
            llvmOptimized = true;
            llvmDiagnostic = optimized.llvmLibrary;
        }
        else
            llvmDiagnostic = optimized.error;

        std::ostringstream report;
        report << "Custom Luau VM devirtualization report\n"
               << "requested_profile: " << luaVmProfileName(result.requestedProfile) << '\n'
               << "detected_profile: " << luaVmProfileName(detectedProfile) << '\n'
               << "detection_reason: " << detectionReason << '\n'
               << "traced_instructions: " << result.tracedInstructions << '\n'
               << "table_accesses: " << result.tableAccesses << '\n'
               << "selected_write_nodes: " << selectedNodeCount << '\n'
               << "selected_tables: " << selectedTables.size() << '\n'
               << "cross_frame_vreg_tables: " << vregTables << '\n'
               << "effect_roots: " << result.retainedCalls << '\n'
               << "retained_branches: " << result.retainedBranches << '\n'
               << "llvm_optimized: " << (llvmOptimized ? "true" : "false") << '\n';
        if (scalarDispatcher)
        {
            report << "scalar_dispatchers: "
                   << scalarDispatcher->dispatcherDestinations.size() << '\n'
                   << "scalar_dispatch_frame: " << scalarDispatcher->frameSerial << '\n'
                   << "scalar_dispatch_register: r" << scalarDispatcher->registerIndex << '\n'
                   << "scalar_dispatch_branch_reads: " << scalarDispatcher->branchReads << '\n'
                   << "scalar_dispatch_numeric_writes: " << scalarDispatcher->numericWrites << '\n'
                   << "scalar_dispatch_states: " << scalarDispatcher->distinctNumericStates << '\n'
                   << "scalar_dispatch_branch_sites: " << scalarDispatcher->distinctBranchSites << '\n'
                   << "scalar_dispatch_max_version_fanout: "
                   << scalarDispatcher->maximumVersionFanout << '\n'
                   << "selected_scalar_vregs: " << selectedScalarRegisters.size() << '\n'
                   << "selected_scalar_vreg_reads: " << scalarVregReads << '\n'
                   << "selected_scalar_vreg_writes: " << scalarVregWrites << '\n';
        }
        report << "llvm_backend: " << llvmDiagnostic << '\n'
               << "file_spill_used: " << (result.usedFileSpill ? "true" : "false") << '\n'
               << "coverage: concrete executed paths only; unexecuted virtual branches are not invented\n";
        result.report = report.str();
        result.ok = true;
        return result;
    }

    [[nodiscard]] LuaVmDevirtualizationResult makeVmDevirtualization(
        LuaVmProfile requestedProfile
    ) const
    {
        LuaVmDevirtualizationResult result;
        result.requestedProfile = requestedProfile;
        result.tracedInstructions = instructions;
        result.tableAccesses = vmTableAccesses.size();
        result.spillUsedBytes = registerWriteNodes.spillUsedBytes() +
            registerWriteSources.spillUsedBytes() + tableLoadSnapshots.spillUsedBytes() +
            vmNodeValueIdentities.spillUsedBytes() + vmTableAccesses.spillUsedBytes() +
            vmBranches.spillUsedBytes() +
            vmReturns.spillUsedBytes() + vmReturnSources.spillUsedBytes() +
            vmClosureCaptures.spillUsedBytes() +
            vmCapturedTableSlots.spillUsedBytes() + vmNativeCalls.spillUsedBytes() +
            vmNativeCallOperands.spillUsedBytes() + vmNativeCallResults.spillUsedBytes();
        result.spillMappedBytes = registerWriteNodes.spillMappedBytes() +
            registerWriteSources.spillMappedBytes() + tableLoadSnapshots.spillMappedBytes() +
            vmNodeValueIdentities.spillMappedBytes() + vmTableAccesses.spillMappedBytes() +
            vmBranches.spillMappedBytes() +
            vmReturns.spillMappedBytes() + vmReturnSources.spillMappedBytes() +
            vmClosureCaptures.spillMappedBytes() +
            vmCapturedTableSlots.spillMappedBytes() + vmNativeCalls.spillMappedBytes() +
            vmNativeCallOperands.spillMappedBytes() + vmNativeCallResults.spillMappedBytes();
        result.usedFileSpill = registerWriteNodes.spilled() || registerWriteSources.spilled() ||
            tableLoadSnapshots.spilled() || vmNodeValueIdentities.spilled() ||
            vmTableAccesses.spilled() || vmBranches.spilled() || vmReturns.spilled() ||
            vmReturnSources.spilled() || vmClosureCaptures.spilled() ||
            vmCapturedTableSlots.spilled() ||
            vmNativeCalls.spilled() || vmNativeCallOperands.spilled() ||
            vmNativeCallResults.spilled();

        if (!config.virtualMachineAnalysisOnly)
        {
            result.error = "VM-aware tracing was not enabled";
            return result;
        }

        struct FrameTableKey
        {
            std::uint32_t frame = 0;
            ValueFingerprint table;
            bool operator==(const FrameTableKey&) const = default;
        };
        struct FrameTableKeyHash
        {
            std::size_t operator()(const FrameTableKey& value) const noexcept
            {
                std::size_t seed = ValueFingerprintHash{}(value.table);
                seed ^= static_cast<std::size_t>(value.frame) + 0x9e3779b9u +
                    (seed << 6u) + (seed >> 2u);
                return seed;
            }
        };
        struct TableStats
        {
            std::uint64_t reads = 0;
            std::uint64_t writes = 0;
            std::uint64_t numericReads = 0;
            std::uint64_t numericWrites = 0;
            std::uint64_t numericValueReads = 0;
            std::uint64_t tableValuedReads = 0;
            std::uint64_t branchUses = 0;
            std::uint64_t firstInstruction = std::numeric_limits<std::uint64_t>::max();
            std::uint64_t lastInstruction = 0;
            std::array<std::int64_t, 4> integerKeys{};
            std::uint8_t integerKeyCount = 0;

            void observeIntegerKey(std::int64_t key)
            {
                for (std::uint8_t index = 0; index < integerKeyCount; ++index)
                {
                    if (integerKeys[index] == key)
                        return;
                }
                if (integerKeyCount < integerKeys.size())
                    integerKeys[integerKeyCount++] = key;
            }
        };

        // IronBrew-style wrappers fetch a table-valued instruction from a
        // numeric instruction stream, decode fields from that record, and
        // execute against a separate numeric Stk table. Detect that behavior
        // from concrete identities instead of matching randomized names or
        // opcode numbers.
        std::unordered_map<FrameTableKey, TableStats, FrameTableKeyHash> tableStats;
        std::unordered_map<std::uint32_t, ValueFingerprint> vmReadTableByWriteNode;
        tableStats.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(
            vmTableAccesses.size() / 8u + 16u, 1'000'000u)));
        vmReadTableByWriteNode.reserve(static_cast<std::size_t>(
            std::min<std::uint64_t>(vmTableAccesses.size() / 2u + 16u, 1'000'000u)));
        for (std::uint64_t rawIndex = 0; rawIndex < vmTableAccesses.size(); ++rawIndex)
        {
            const std::uint32_t index = static_cast<std::uint32_t>(rawIndex);
            const VmTableAccess access = vmTableAccesses.get(index);
            TableStats& stats = tableStats[{access.frameSerial, access.tableIdentity}];
            stats.firstInstruction = std::min(stats.firstInstruction, access.instruction);
            stats.lastInstruction = std::max(stats.lastInstruction, access.instruction);
            if (access.kind == static_cast<std::uint8_t>(VmTableAccessKind::Read))
            {
                ++stats.reads;
                if (access.keyIsInteger)
                    ++stats.numericReads;
                if (access.valueIdentity.type == LUA_TNUMBER ||
                    access.valueIdentity.type == LUA_TINTEGER)
                {
                    ++stats.numericValueReads;
                }
                if (access.valueIdentity.type == LUA_TTABLE)
                    ++stats.tableValuedReads;
                if (access.valueWriteNode != 0)
                    vmReadTableByWriteNode[access.valueWriteNode] = access.tableIdentity;
            }
            else
            {
                ++stats.writes;
                if (access.keyIsInteger)
                    ++stats.numericWrites;
            }
            if (access.keyIsInteger)
                stats.observeIntegerKey(access.integerKey);
        }

        auto creditBranchTable = [&](const VmBranchRecord& branch,
                                     std::uint32_t rootNode) {
            std::array<std::uint32_t, 32> pending{};
            std::size_t pendingCount = 0;
            if (rootNode != 0)
                pending[pendingCount++] = rootNode;
            std::size_t walked = 0;
            while (pendingCount != 0 && walked++ < pending.size())
            {
                const std::uint32_t nodeId = pending[--pendingCount];
                if (const auto read = vmReadTableByWriteNode.find(nodeId);
                    read != vmReadTableByWriteNode.end())
                {
                    if (auto stats = tableStats.find({branch.frameSerial, read->second});
                        stats != tableStats.end())
                    {
                        ++stats->second.branchUses;
                    }
                    continue;
                }
                if (nodeId == 0 || nodeId >= registerWriteNodes.size())
                    continue;
                const RegisterWriteNode node = registerWriteNodes.get(nodeId);
                forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                    if (source.sourceWriteNode != 0 && pendingCount < pending.size())
                        pending[pendingCount++] = source.sourceWriteNode;
                });
            }
        };
        for (std::uint64_t rawIndex = 0; rawIndex < vmBranches.size(); ++rawIndex)
        {
            const VmBranchRecord branch = vmBranches.get(
                static_cast<std::uint32_t>(rawIndex));
            creditBranchTable(branch, branch.firstWriteNode);
            creditBranchTable(branch, branch.secondWriteNode);
        }

        struct InterpreterFrame
        {
            std::uint32_t frameSerial = 0;
            ValueFingerprint instructionStream;
            ValueFingerprint registerBank;
            std::uint64_t firstInstruction = 0;
            std::uint64_t lastInstruction = 0;
            std::uint64_t fetchCount = 0;
            std::uint64_t registerAccessCount = 0;
            std::uint64_t score = 0;
            bool columnar = false;
        };
        std::unordered_map<std::uint32_t, std::vector<std::pair<ValueFingerprint, TableStats>>>
            statsByFrame;
        for (const auto& [key, stats] : tableStats)
            statsByFrame[key.frame].push_back({key.table, stats});

        std::unordered_set<std::uint32_t> semanticFrames;
        std::unordered_set<std::uint32_t> observableFrames;
        for (const AutonomousTrigger& trigger : autonomousTriggers)
        {
            semanticFrames.insert(trigger.frameSerial);
            if (trigger.kind != AutonomousTriggerKind::NativeCall ||
                trigger.calleeExpression == "print" ||
                trigger.calleeExpression == "warn")
            {
                observableFrames.insert(trigger.frameSerial);
            }
        }
        // Lua-call edges expand from a concrete semantic root below.  A
        // decoder contains many ordinary Lua helper calls, so treating every
        // call endpoint as a root would select the deserializer even when it
        // never contributes to the payload.

        std::vector<InterpreterFrame> interpreterFrames;
        for (const auto& [frameSerial, tables] : statsByFrame)
        {
            const std::pair<ValueFingerprint, TableStats>* bestStream = nullptr;
            const std::pair<ValueFingerprint, TableStats>* bestBank = nullptr;
            std::uint64_t bestStreamScore = 0;
            std::uint64_t bestBankScore = 0;
            for (const auto& table : tables)
            {
                const TableStats& stats = table.second;
                if (stats.reads >= 2 && stats.tableValuedReads >= 2 &&
                    stats.numericReads * 4 >= stats.reads * 3)
                {
                    const std::uint64_t score = stats.tableValuedReads * 64 +
                        stats.numericReads * 2 + stats.integerKeyCount * 4 -
                        std::min<std::uint64_t>(stats.writes * 8, stats.tableValuedReads * 32);
                    if (score > bestStreamScore)
                    {
                        bestStream = &table;
                        bestStreamScore = score;
                    }
                }
            }
            if (!bestStream)
                continue;
            for (const auto& table : tables)
            {
                const TableStats& stats = table.second;
                if (table.first == bestStream->first || stats.reads < 2 || stats.writes < 1)
                    continue;
                const std::uint64_t numeric = stats.numericReads + stats.numericWrites;
                const std::uint64_t total = stats.reads + stats.writes;
                if (numeric * 4 < total * 3)
                    continue;
                const std::uint64_t score = total +
                    std::min(stats.reads, stats.writes) * 8 +
                    stats.integerKeyCount * 2;
                if (score > bestBankScore)
                {
                    bestBank = &table;
                    bestBankScore = score;
                }
            }
            if (!bestBank)
                continue;

            InterpreterFrame frame;
            frame.frameSerial = frameSerial;
            frame.instructionStream = bestStream->first;
            frame.registerBank = bestBank->first;
            frame.firstInstruction = std::min(
                bestStream->second.firstInstruction,
                bestBank->second.firstInstruction);
            frame.lastInstruction = std::max(
                bestStream->second.lastInstruction,
                bestBank->second.lastInstruction);
            frame.fetchCount = bestStream->second.tableValuedReads;
            frame.registerAccessCount = bestBank->second.reads + bestBank->second.writes;
            frame.score = bestStreamScore + bestBankScore;
            interpreterFrames.push_back(frame);
        }

        const std::size_t observedInterpreterCandidates = interpreterFrames.size();
        std::vector<InterpreterFrame> columnarFrames;
        for (const auto& [frameSerial, tables] : statsByFrame)
        {
            const std::pair<ValueFingerprint, TableStats>* bestStream = nullptr;
            const std::pair<ValueFingerprint, TableStats>* bestBank = nullptr;
            std::uint64_t bestStreamScore = 0;
            std::uint64_t bestBankScore = 0;
            for (const auto& table : tables)
            {
                const TableStats& stats = table.second;
                const std::uint64_t permittedSetupWrites = std::max<std::uint64_t>(
                    8, stats.reads / 4);
                if (stats.reads < 2 || stats.writes > permittedSetupWrites ||
                    stats.numericValueReads < 2 ||
                    stats.numericReads * 4 < stats.reads * 3 ||
                    stats.numericValueReads * 2 < stats.reads)
                {
                    continue;
                }
                std::uint64_t score = stats.numericValueReads * 64 +
                    stats.numericReads * 4 + stats.integerKeyCount * 8 +
                    stats.branchUses * 256 -
                    std::min<std::uint64_t>(stats.writes * 32, stats.reads * 16);
                if (semanticFrames.contains(frameSerial))
                    score += 1'000'000'000ull;
                if (score > bestStreamScore)
                {
                    bestStream = &table;
                    bestStreamScore = score;
                }
            }
            if (!bestStream)
                continue;
            for (const auto& table : tables)
            {
                const TableStats& stats = table.second;
                if (table.first == bestStream->first || stats.reads < 2 || stats.writes < 1)
                    continue;
                const std::uint64_t numeric = stats.numericReads + stats.numericWrites;
                const std::uint64_t total = stats.reads + stats.writes;
                if (numeric * 4 < total * 3)
                    continue;
                const std::uint64_t score = total +
                    std::min(stats.reads, stats.writes) * 16 +
                    stats.integerKeyCount * 4;
                if (score > bestBankScore)
                {
                    bestBank = &table;
                    bestBankScore = score;
                }
            }
            if (!bestBank)
                continue;

            InterpreterFrame frame;
            frame.frameSerial = frameSerial;
            frame.instructionStream = bestStream->first;
            frame.registerBank = bestBank->first;
            frame.firstInstruction = std::min(
                bestStream->second.firstInstruction,
                bestBank->second.firstInstruction);
            frame.lastInstruction = std::max(
                bestStream->second.lastInstruction,
                bestBank->second.lastInstruction);
            frame.fetchCount = bestStream->second.numericValueReads;
            frame.registerAccessCount = bestBank->second.reads + bestBank->second.writes;
            frame.score = bestStreamScore + bestBankScore;
            frame.columnar = true;
            columnarFrames.push_back(frame);
        }

        // Columnar VMs deserialize their payload before entering the virtual
        // program.  The decoder can itself satisfy the table-shape heuristic,
        // but a long run of non-candidate helper frames separates that setup
        // phase from the first observable payload operation.  Use the dominant
        // post-bootstrap frame-serial gap before the first observable candidate as the
        // phase boundary; this retains computation frames immediately before
        // the first print while excluding the deserializer state machines.
        std::uint32_t payloadBoundaryFrame = 0;
        std::uint64_t payloadBoundaryInstruction = 0;
        std::uint32_t payloadBoundaryGap = 0;
        std::size_t shortPayloadFrames = 0;
        if (!columnarFrames.empty() && !observableFrames.empty())
        {
            std::vector<const InterpreterFrame*> orderedFrames;
            orderedFrames.reserve(columnarFrames.size());
            for (const InterpreterFrame& frame : columnarFrames)
                orderedFrames.push_back(&frame);
            std::sort(orderedFrames.begin(), orderedFrames.end(),
                [](const InterpreterFrame* left, const InterpreterFrame* right) {
                    return left->firstInstruction < right->firstInstruction;
                });
            const auto firstObservable = std::find_if(
                orderedFrames.begin(), orderedFrames.end(),
                [&](const InterpreterFrame* frame) {
                    return observableFrames.contains(frame->frameSerial);
                });
            if (firstObservable != orderedFrames.end())
            {
                for (auto current = orderedFrames.begin() + 1;
                     current <= firstObservable;
                     ++current)
                {
                    const InterpreterFrame* previous = *(current - 1);
                    const InterpreterFrame* next = *current;
                    if (next->frameSerial <= previous->frameSerial)
                        continue;
                    const std::uint32_t gap = next->frameSerial - previous->frameSerial;
                    // The first enormous gap is the transition from the tiny
                    // bootstrap into the decoder itself.  Once frame serials
                    // are established, the dominant later gap is the decoder
                    // to payload boundary (2K frames in compact samples and
                    // over 100K in larger payloads).
                    if (previous->frameSerial >= 4096 && gap >= 128 &&
                        gap > payloadBoundaryGap)
                    {
                        payloadBoundaryGap = gap;
                        payloadBoundaryFrame = next->frameSerial;
                        payloadBoundaryInstruction = next->firstInstruction;
                    }
                }
                if (payloadBoundaryGap != 0)
                {
                    std::erase_if(columnarFrames, [&](const InterpreterFrame& frame) {
                        return frame.firstInstruction < payloadBoundaryInstruction;
                    });
                }
                else
                {
                    payloadBoundaryFrame = 0;
                    payloadBoundaryInstruction = 0;
                    payloadBoundaryGap = 0;
                }
            }
        }

        // The strong shape test above deliberately needs at least two reads
        // from both the opcode stream and register bank so it can locate the
        // decoder/payload boundary without mistaking decoder scratch tables
        // for virtual machines.  That threshold is not a valid coverage rule:
        // a tiny executed closure such as `function() return upvalue end` can
        // touch its opcode column and bank only once.  Once the phase boundary
        // is established, admit those short payload frames with a conservative
        // read-only numeric stream plus a distinct numeric bank.  This keeps
        // boundary detection strict while preserving every executed helper.
        if (payloadBoundaryGap != 0)
        {
            std::unordered_set<std::uint32_t> selectedFrameSerials;
            selectedFrameSerials.reserve(columnarFrames.size());
            for (const InterpreterFrame& frame : columnarFrames)
                selectedFrameSerials.insert(frame.frameSerial);

            for (const auto& [frameSerial, tables] : statsByFrame)
            {
                if (frameSerial < payloadBoundaryFrame ||
                    selectedFrameSerials.contains(frameSerial))
                {
                    continue;
                }
                const std::pair<ValueFingerprint, TableStats>* bestStream = nullptr;
                const std::pair<ValueFingerprint, TableStats>* bestBank = nullptr;
                std::uint64_t bestStreamScore = 0;
                std::uint64_t bestBankScore = 0;
                for (const auto& table : tables)
                {
                    const TableStats& stats = table.second;
                    if (stats.reads < 1 || stats.writes != 0 ||
                        stats.numericValueReads < 1 ||
                        stats.numericReads * 4 < stats.reads * 3 ||
                        stats.numericValueReads * 2 < stats.reads)
                    {
                        continue;
                    }
                    const std::uint64_t score = stats.numericValueReads * 64 +
                        stats.numericReads * 4 + stats.integerKeyCount * 8 +
                        stats.branchUses * 256;
                    if (score > bestStreamScore)
                    {
                        bestStream = &table;
                        bestStreamScore = score;
                    }
                }
                if (!bestStream)
                    continue;
                for (const auto& table : tables)
                {
                    const TableStats& stats = table.second;
                    if (table.first == bestStream->first || stats.writes < 1)
                        continue;
                    const std::uint64_t numeric = stats.numericReads + stats.numericWrites;
                    const std::uint64_t total = stats.reads + stats.writes;
                    if (numeric * 4 < total * 3)
                        continue;
                    const std::uint64_t score = total +
                        std::min(stats.reads, stats.writes) * 16 +
                        stats.integerKeyCount * 4;
                    if (score > bestBankScore)
                    {
                        bestBank = &table;
                        bestBankScore = score;
                    }
                }
                if (!bestBank)
                    continue;

                InterpreterFrame frame;
                frame.frameSerial = frameSerial;
                frame.instructionStream = bestStream->first;
                frame.registerBank = bestBank->first;
                frame.firstInstruction = std::min(
                    bestStream->second.firstInstruction,
                    bestBank->second.firstInstruction);
                if (frame.firstInstruction < payloadBoundaryInstruction)
                    continue;
                frame.lastInstruction = std::max(
                    bestStream->second.lastInstruction,
                    bestBank->second.lastInstruction);
                frame.fetchCount = bestStream->second.numericValueReads;
                frame.registerAccessCount = bestBank->second.reads + bestBank->second.writes;
                frame.score = bestStreamScore + bestBankScore;
                frame.columnar = true;
                columnarFrames.push_back(frame);
                selectedFrameSerials.insert(frameSerial);
                ++shortPayloadFrames;
            }
        }

        // Once the decoder/payload boundary is known, retain every columnar
        // interpreter frame in the payload.  Pruning this set to native-effect
        // roots discards precisely the virtual operations a devirtualizer must
        // recover: queue mutations, arithmetic helpers, closure state, and
        // return-only functions can all execute without directly calling a C
        // closure.  Decoder exclusion belongs to the phase boundary above;
        // semantic roots are not a safe function-coverage filter.

        bool selectedLuraph = requestedProfile == LuaVmProfile::Luraph ||
            (requestedProfile == LuaVmProfile::Auto &&
                observedInterpreterCandidates > 64 && !columnarFrames.empty());
        if (selectedLuraph)
            interpreterFrames = std::move(columnarFrames);

        std::optional<ScalarDispatcherDetection> scalarDispatcher;
        if (!selectedLuraph && (requestedProfile == LuaVmProfile::Prometheus ||
            requestedProfile == LuaVmProfile::Auto)
        )
        {
            scalarDispatcher = detectScalarVmDispatcher();
        }
        if (requestedProfile == LuaVmProfile::Prometheus)
        {
            return makeConcreteVmEffectSlice(
                std::move(result),
                LuaVmProfile::Prometheus,
                scalarDispatcher->detected
                    ? "persistent scalar virtual PC fans out across a flattened branch dispatcher"
                    : "scalar-register recovery selected explicitly; no high-confidence dispatcher fingerprint was required",
                &*scalarDispatcher
            );
        }
        if (!selectedLuraph && requestedProfile == LuaVmProfile::Auto &&
            scalarDispatcher->detected)
        {
            return makeConcreteVmEffectSlice(
                std::move(result),
                LuaVmProfile::Prometheus,
                "persistent scalar virtual PC fans out across a flattened branch dispatcher",
                &*scalarDispatcher
            );
        }
        if (!selectedLuraph && requestedProfile == LuaVmProfile::Auto &&
            !columnarFrames.empty())
        {
            interpreterFrames = std::move(columnarFrames);
            selectedLuraph = true;
        }

        if (interpreterFrames.empty())
        {
            // Some call-threaded Luraph-style wrappers communicate entirely
            // through a shared bank and have no persistent instruction-stream
            // table in any one frame.  There is no bytecode CFG to decode in
            // that shape, but the concrete cross-frame vreg slice is still a
            // sound devirtualization of every observable effect.
            if (requestedProfile == LuaVmProfile::Luraph)
            {
                return makeConcreteVmEffectSlice(
                    std::move(result),
                    LuaVmProfile::Luraph,
                    "call-threaded handlers share a numeric vreg bank across frames");
            }
            result.detectedProfile = requestedProfile == LuaVmProfile::Auto
                ? LuaVmProfile::Auto
                : requestedProfile;
            result.error = "no interpreter frame contained both a numeric instruction stream "
                "and a distinct numeric read/write virtual-register bank";
            return result;
        }
        result.detectedProfile = selectedLuraph
            ? LuaVmProfile::Luraph
            : LuaVmProfile::IronBrew2;

        std::sort(interpreterFrames.begin(), interpreterFrames.end(),
            [](const InterpreterFrame& left, const InterpreterFrame& right) {
                return left.firstInstruction < right.firstInstruction;
            });

        struct VmFunction
        {
            ValueFingerprint instructionStream;
            std::vector<InterpreterFrame> frames;
            std::unordered_set<ValueFingerprint, ValueFingerprintHash> registerBanks;
            std::unordered_set<ValueFingerprint, ValueFingerprintHash> instructionRecords;
            std::uint64_t firstInstruction = std::numeric_limits<std::uint64_t>::max();
            std::string name;
            bool columnar = false;
            std::optional<std::int64_t> entryVpc;
        };
        std::vector<VmFunction> functions;
        std::unordered_map<ValueFingerprint, std::size_t, ValueFingerprintHash> functionByStream;
        std::unordered_map<std::uint32_t, std::size_t> functionByFrame;
        for (const InterpreterFrame& frame : interpreterFrames)
        {
            auto [found, inserted] = functionByStream.try_emplace(
                frame.instructionStream, functions.size());
            const std::size_t functionIndex = found->second;
            if (inserted)
            {
                VmFunction function;
                function.instructionStream = frame.instructionStream;
                functions.push_back(std::move(function));
            }
            VmFunction& function = functions[functionIndex];
            function.frames.push_back(frame);
            function.registerBanks.insert(frame.registerBank);
            function.columnar = function.columnar || frame.columnar;
            function.firstInstruction = std::min(function.firstInstruction, frame.firstInstruction);
            functionByFrame[frame.frameSerial] = functionIndex;
        }
        std::sort(functions.begin(), functions.end(), [](const VmFunction& left, const VmFunction& right) {
            return left.firstInstruction < right.firstInstruction;
        });
        // Sorting invalidated indices; rebuild both lookup maps.
        functionByStream.clear();
        functionByFrame.clear();
        for (std::size_t index = 0; index < functions.size(); ++index)
        {
            functions[index].name = index == 0
                ? "devirtualized_main"
                : "devirtualized_function_" + std::to_string(index + 1);
            functionByStream[functions[index].instructionStream] = index;
            for (const InterpreterFrame& frame : functions[index].frames)
                functionByFrame[frame.frameSerial] = index;
        }

        std::vector<AutonomousTrigger> selectedDeferredNativeCalls;
        for (std::uint64_t rawIndex = 0; rawIndex < vmNativeCalls.size(); ++rawIndex)
        {
            const VmNativeCallRecord record = vmNativeCalls.get(
                static_cast<std::uint32_t>(rawIndex));
            if (!functionByFrame.contains(record.frameSerial) ||
                static_cast<std::uint64_t>(record.argumentOffset) +
                        record.argumentCount > vmNativeCallOperands.size() ||
                static_cast<std::uint64_t>(record.resultOffset) +
                        record.resultCount > vmNativeCallResults.size())
            {
                continue;
            }
            AutonomousTrigger trigger;
            trigger.kind = AutonomousTriggerKind::NativeCall;
            trigger.instruction = record.instruction;
            trigger.functionIndex = record.functionIndex;
            trigger.programCounter = record.programCounter;
            trigger.frameSerial = record.frameSerial;
            trigger.calleeWriteNode = record.calleeWriteNode;
            trigger.calleeExpression = std::string(
                storedString(record.calleeExpressionId));
            trigger.calleeObservedValue = std::string(
                storedString(record.calleeObservedValueId));
            trigger.arguments.reserve(record.argumentCount);
            for (std::uint32_t index = 0; index < record.argumentCount; ++index)
            {
                const VmNativeCallOperandRecord operand = vmNativeCallOperands.get(
                    record.argumentOffset + index);
                trigger.arguments.push_back(AutonomousOperand{
                    operand.writeNode,
                    std::string(storedString(operand.fallbackExpressionId)),
                    std::string(storedString(operand.observedValueId)),
                });
            }
            trigger.resultWriteNodes.reserve(record.resultCount);
            for (std::uint32_t index = 0; index < record.resultCount; ++index)
            {
                trigger.resultWriteNodes.push_back(vmNativeCallResults.get(
                    record.resultOffset + index));
            }
            selectedDeferredNativeCalls.push_back(std::move(trigger));
        }

        // Luraph stores the decoded instruction as parallel numeric arrays
        // (opcode[pc], A[pc], B[pc], constants[pc], ...), rather than as the
        // table-valued records used by IronBrew.  Treat every read-only numeric
        // column observed in the selected interpreter frame as immutable
        // instruction data, while keeping the read/write bank as vregs.
        for (std::size_t functionIndex = 0; functionIndex < functions.size(); ++functionIndex)
        {
            VmFunction& function = functions[functionIndex];
            if (!function.columnar)
                continue;
            for (const InterpreterFrame& frame : function.frames)
            {
                const auto found = statsByFrame.find(frame.frameSerial);
                if (found == statsByFrame.end())
                    continue;
                for (const auto& [identity, stats] : found->second)
                {
                    if (identity != frame.registerBank && stats.writes == 0 &&
                        stats.numericReads >= 2 &&
                        stats.numericReads * 4 >= stats.reads * 3)
                    {
                        function.instructionRecords.insert(identity);
                    }
                }
            }
        }

        // Host wrappers created by Luraph frequently sit between a virtual
        // closure value and the selected interpreter frame.  Follow the
        // concrete Lua-call graph to the nearest selected descendant so a
        // virtual closure can be named even when its immediate child frame is
        // only the wrapper that enters the interpreter.
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> luaChildrenByFrame;
        for (const AutonomousLuaCallEvent& call : autonomousLuaCalls)
            luaChildrenByFrame[call.frameSerial].push_back(call.childFrameSerial);

        std::unordered_map<std::uint32_t, std::optional<std::size_t>>
            recoveredFunctionByWrapperFrame;
        auto nearestRecoveredFunction = [&](std::uint32_t rootFrame)
            -> std::optional<std::size_t> {
            if (const auto direct = functionByFrame.find(rootFrame);
                direct != functionByFrame.end())
            {
                return direct->second;
            }
            if (const auto cached = recoveredFunctionByWrapperFrame.find(rootFrame);
                cached != recoveredFunctionByWrapperFrame.end())
            {
                return cached->second;
            }

            std::vector<std::pair<std::uint32_t, std::size_t>> pendingFrames{{rootFrame, 0}};
            std::unordered_set<std::uint32_t> visited;
            std::optional<std::size_t> resolved;
            std::optional<std::size_t> resolvedDepth;
            bool ambiguous = false;
            for (std::size_t cursor = 0; cursor < pendingFrames.size(); ++cursor)
            {
                const auto [frameSerial, depth] = pendingFrames[cursor];
                if (!visited.insert(frameSerial).second ||
                    (resolvedDepth && depth > *resolvedDepth))
                {
                    continue;
                }
                if (const auto selected = functionByFrame.find(frameSerial);
                    selected != functionByFrame.end())
                {
                    if (!resolved)
                    {
                        resolved = selected->second;
                        resolvedDepth = depth;
                    }
                    else if (functions[*resolved].instructionStream !=
                        functions[selected->second].instructionStream)
                    {
                        ambiguous = true;
                    }
                    continue;
                }
                if (const auto children = luaChildrenByFrame.find(frameSerial);
                    children != luaChildrenByFrame.end())
                {
                    for (std::uint32_t child : children->second)
                        pendingFrames.emplace_back(child, depth + 1);
                }
            }
            const std::optional<std::size_t> result = ambiguous
                ? std::nullopt
                : resolved;
            recoveredFunctionByWrapperFrame[rootFrame] = result;
            return result;
        };

        std::unordered_map<ValueFingerprint, std::size_t, ValueFingerprintHash>
            recoveredFunctionByClosure;
        std::uint64_t matchedClosureCaptures = 0;
        for (std::uint64_t rawIndex = 0; rawIndex < vmClosureCaptures.size(); ++rawIndex)
        {
            const VmClosureCaptureRecord capture = vmClosureCaptures.get(
                static_cast<std::uint32_t>(rawIndex));
            for (std::size_t functionIndex = 0;
                 functionIndex < functions.size();
                 ++functionIndex)
            {
                if (capture.capturedIdentity != functions[functionIndex].instructionStream)
                    continue;
                recoveredFunctionByClosure.try_emplace(
                    capture.closureIdentity, functionIndex);
                ++matchedClosureCaptures;
                break;
            }
        }
        std::uint64_t matchedWrapperCalls = 0;
        for (const AutonomousLuaCallEvent& call : autonomousLuaCalls)
        {
            if (!functionByFrame.contains(call.frameSerial) ||
                call.calleeWriteNode == 0)
            {
                continue;
            }
            std::optional<std::size_t> recovered =
                nearestRecoveredFunction(call.childFrameSerial);
            if (!recovered)
            {
                // A protected-call C frame breaks the explicit Lua->Lua edge,
                // but the selected virtual child still completes before the
                // parent's host CALL observation is published.  Frame serials
                // and instruction intervals provide an exact temporal join:
                // choose the most recently completed selected descendant born
                // no earlier than the immediate wrapper frame.
                std::uint64_t bestLastInstruction = 0;
                for (const InterpreterFrame& candidate : interpreterFrames)
                {
                    if (candidate.frameSerial == call.frameSerial ||
                        candidate.frameSerial < call.childFrameSerial ||
                        candidate.lastInstruction > call.instruction ||
                        candidate.lastInstruction < bestLastInstruction)
                    {
                        continue;
                    }
                    const auto owner = functionByFrame.find(candidate.frameSerial);
                    if (owner == functionByFrame.end())
                        continue;
                    recovered = owner->second;
                    bestLastInstruction = candidate.lastInstruction;
                }
            }
            if (!recovered)
                continue;
            const ValueFingerprint calleeIdentity =
                autonomousNodeIdentity(call.calleeWriteNode);
            if (calleeIdentity.type != LUA_TFUNCTION)
                continue;
            // A closure's captured instruction stream is an exact function
            // identity.  Wrapper-call correlation is only a fallback for
            // closures whose captures were unavailable; replacing an exact
            // match with the nearest internal handler maps payload calls to
            // Luraph's transport functions instead of their virtual body.
            recoveredFunctionByClosure.try_emplace(
                calleeIdentity, *recovered);
            ++matchedWrapperCalls;
        }

        struct VmSlotKey
        {
            std::uint32_t frame = 0;
            ValueFingerprint table;
            std::int64_t integerKey = 0;
            std::uint32_t textKey = 0;
            bool integer = false;
            bool operator==(const VmSlotKey&) const = default;
        };
        struct VmSlotKeyHash
        {
            std::size_t operator()(const VmSlotKey& value) const noexcept
            {
                std::size_t seed = ValueFingerprintHash{}(value.table);
                auto mix = [&](std::uint64_t part) {
                    seed ^= static_cast<std::size_t>(part + 0x9e3779b97f4a7c15ull +
                        (seed << 6u) + (seed >> 2u));
                };
                mix(value.frame);
                mix(static_cast<std::uint64_t>(value.integerKey));
                mix(value.textKey);
                mix(value.integer ? 1u : 0u);
                return seed;
            }
        };
        std::unordered_map<std::uint32_t, VmTableAccess> tableReadByWriteNode;
        std::unordered_map<std::uint32_t, std::uint32_t> exactTableReadSource;
        std::unordered_map<VmSlotKey, std::uint32_t, VmSlotKeyHash> latestTableSlotWrite;
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> accessIndicesByFrame;
        std::unordered_map<ValueFingerprint, std::vector<std::uint32_t>,
            ValueFingerprintHash> payloadTableReadsByValue;
        for (std::uint64_t rawIndex = 0; rawIndex < vmTableAccesses.size(); ++rawIndex)
        {
            const std::uint32_t index = static_cast<std::uint32_t>(rawIndex);
            const VmTableAccess access = vmTableAccesses.get(index);
            if (access.instruction >= payloadBoundaryInstruction &&
                access.kind == static_cast<std::uint8_t>(VmTableAccessKind::Read))
            {
                payloadTableReadsByValue[access.valueIdentity].push_back(index);
            }
            const auto owner = functionByFrame.find(access.frameSerial);
            if (owner == functionByFrame.end())
                continue;
            accessIndicesByFrame[access.frameSerial].push_back(index);
            const VmSlotKey slot{
                access.frameSerial,
                access.tableIdentity,
                access.integerKey,
                access.keyIsInteger ? 0u : access.keyTextId,
                access.keyIsInteger != 0,
            };
            if (access.kind == static_cast<std::uint8_t>(VmTableAccessKind::Write) &&
                access.valueWriteNode != 0)
            {
                latestTableSlotWrite[slot] = access.valueWriteNode;
            }
            if (access.kind == static_cast<std::uint8_t>(VmTableAccessKind::Read) &&
                access.valueWriteNode != 0)
            {
                tableReadByWriteNode[access.valueWriteNode] = access;
                if (access.exactSourceWriteNode != 0)
                    exactTableReadSource[access.valueWriteNode] = access.exactSourceWriteNode;
                else if (const auto written = latestTableSlotWrite.find(slot);
                    written != latestTableSlotWrite.end())
                {
                    exactTableReadSource[access.valueWriteNode] = written->second;
                }
            }
            if (access.tableIdentity == functions[owner->second].instructionStream &&
                access.kind == static_cast<std::uint8_t>(VmTableAccessKind::Read) &&
                access.valueIdentity.type == LUA_TTABLE)
            {
                functions[owner->second].instructionRecords.insert(access.valueIdentity);
            }
        }

        auto nodeHasVregOrigin = [&](std::size_t functionIndex,
                                     std::uint32_t rootNode) {
            std::vector<std::uint32_t> pendingNodes{rootNode};
            std::unordered_set<std::uint32_t> visited;
            while (!pendingNodes.empty() && visited.size() < 256)
            {
                const std::uint32_t nodeId = pendingNodes.back();
                pendingNodes.pop_back();
                if (nodeId == 0 || nodeId >= registerWriteNodes.size() ||
                    !visited.insert(nodeId).second)
                {
                    continue;
                }
                const ValueFingerprint identity = autonomousNodeIdentity(nodeId);
                if (identity.type == LUA_TTABLE &&
                    functions[functionIndex].registerBanks.contains(identity))
                {
                    return true;
                }
                if (const auto read = tableReadByWriteNode.find(nodeId);
                    read != tableReadByWriteNode.end() &&
                    functions[functionIndex].registerBanks.contains(
                        read->second.tableIdentity))
                {
                    return true;
                }
                const RegisterWriteNode node = registerWriteNodes.get(nodeId);
                forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                    if (source.sourceWriteNode != 0)
                        pendingNodes.push_back(source.sourceWriteNode);
                });
            }
            return false;
        };

        struct CallResultRef
        {
            const AutonomousTrigger* trigger = nullptr;
            const AutonomousLuaCallEvent* luaCall = nullptr;
            std::size_t index = 0;

            [[nodiscard]] bool fromLuaCall() const { return luaCall != nullptr; }

            [[nodiscard]] const std::vector<std::uint32_t>& resultWriteNodes() const
            {
                return luaCall ? luaCall->resultWriteNodes : trigger->resultWriteNodes;
            }

            [[nodiscard]] const void* groupKey() const
            {
                return luaCall
                    ? static_cast<const void*>(luaCall)
                    : static_cast<const void*>(trigger);
            }
        };
        std::unordered_map<std::uint32_t, CallResultRef> callResults;
        std::unordered_map<std::uint32_t, std::vector<const AutonomousTrigger*>>
            triggersByFrame;
        auto indexTrigger = [&](const AutonomousTrigger& trigger) {
            if (functionByFrame.contains(trigger.frameSerial))
                triggersByFrame[trigger.frameSerial].push_back(&trigger);
            for (std::size_t index = 0;
                 index < trigger.resultWriteNodes.size();
                 ++index)
            {
                if (trigger.resultWriteNodes[index] != 0)
                {
                    callResults[trigger.resultWriteNodes[index]] = {
                        &trigger, nullptr, index};
                }
            }
        };
        for (const AutonomousTrigger& trigger : autonomousTriggers)
            indexTrigger(trigger);
        for (const AutonomousTrigger& trigger : selectedDeferredNativeCalls)
            indexTrigger(trigger);
        for (auto& [frameSerial, triggers] : triggersByFrame)
        {
            (void)frameSerial;
            std::sort(triggers.begin(), triggers.end(),
                [](const AutonomousTrigger* left,
                   const AutonomousTrigger* right) {
                    return left->instruction < right->instruction;
                });
        }
        std::unordered_map<std::uint32_t, std::vector<const AutonomousLuaCallEvent*>>
            luaCallsByFrame;
        for (const AutonomousLuaCallEvent& call : autonomousLuaCalls)
        {
            const auto owner = functionByFrame.find(call.frameSerial);
            if (owner == functionByFrame.end())
                continue;
            luaCallsByFrame[call.frameSerial].push_back(&call);
            if (!nodeHasVregOrigin(owner->second, call.calleeWriteNode))
                continue;
            for (std::size_t index = 0;
                 index < call.resultWriteNodes.size();
                 ++index)
            {
                if (call.resultWriteNodes[index] != 0)
                {
                    // The Lua invocation is the virtual CALL.  If an internal
                    // C helper happens to publish the same version, prefer the
                    // virtual call over the interpreter implementation detail.
                    callResults[call.resultWriteNodes[index]] = {
                        nullptr, &call, index};
                }
            }
        }
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> returnsByFrame;
        for (std::uint64_t rawIndex = 0; rawIndex < vmReturns.size(); ++rawIndex)
        {
            const std::uint32_t index = static_cast<std::uint32_t>(rawIndex);
            const VmReturnRecord returned = vmReturns.get(index);
            if (functionByFrame.contains(returned.frameSerial))
                returnsByFrame[returned.frameSerial].push_back(index);
        }
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> branchesByFrame;
        for (std::uint64_t rawIndex = 0; rawIndex < vmBranches.size(); ++rawIndex)
        {
            const std::uint32_t index = static_cast<std::uint32_t>(rawIndex);
            const VmBranchRecord branch = vmBranches.get(index);
            if (functionByFrame.contains(branch.frameSerial))
                branchesByFrame[branch.frameSerial].push_back(index);
        }
        auto operationName = [&](std::uint32_t location) {
            if (location == 0 || location >= locations.size())
                return std::string{};
            const LocationKey& key = locations[location];
            std::string text = key.textId < strings.size() ? strings[key.textId] : std::string{};
            if (const std::size_t marker = text.find("@I"); marker != std::string::npos)
                text.resize(marker);
            return text;
        };
        auto functionValueExpression = [&](std::string_view value) {
            const auto native = autonomousNativeValuePaths.find(std::string(value));
            return native == autonomousNativeValuePaths.end()
                ? std::string{}
                : native->second;
        };
        auto literalFromValue = [&](std::string_view value) {
            if (const std::string function = functionValueExpression(value); !function.empty())
                return function;
            return autonomousValueExpression(value);
        };
        auto literalFromIdentity = [&](const ValueFingerprint& identity,
                                       std::string_view stored = {}) {
            if (const auto recovered = recoveredFunctionByClosure.find(identity);
                recovered != recoveredFunctionByClosure.end())
            {
                return functions[recovered->second].name;
            }
            if (const std::string native = nativePathForIdentity(identity);
                !native.empty())
            {
                return native;
            }
            if (!stored.empty())
                return literalFromValue(stored);
            if (const std::optional<std::string> scalar = vmScalarLiteral(identity))
                return *scalar;
            if (identity.type == LUA_TTABLE)
                return std::string{"{}"};
            return std::string{"nil"};
        };
        auto locationValue = [&](std::uint32_t location) {
            if (location == 0 || location >= locations.size())
                return std::string{"nil"};
            const LocationKey& key = locations[location];
            const std::string text = key.textId < strings.size() ? strings[key.textId] : std::string{};
            if (const std::string function = functionValueExpression(text); !function.empty())
                return function;
            if (key.kind == LocationKind::Global && !text.empty())
                return text;
            if (const auto terminal = autonomousTerminalValues.find(location);
                terminal != autonomousTerminalValues.end())
            {
                return literalFromValue(terminal->second);
            }
            if (key.kind == LocationKind::Constant)
            {
                if (const std::size_t separator = text.find('='); separator != std::string::npos)
                    return literalFromValue(std::string_view(text).substr(separator + 1));
            }
            if (key.kind == LocationKind::Literal || key.kind == LocationKind::Closure)
                return literalFromValue(text);
            return std::string{"nil"};
        };
        auto accessKeyExpression = [&](const VmTableAccess& access) {
            if (access.keyIsInteger)
                return std::to_string(access.integerKey);
            const std::string_view text = storedString(access.keyTextId);
            return literalFromIdentity(access.keyIdentity, text);
        };
        auto descendantFrameForFunction = [&](std::uint32_t rootFrame,
                                              std::size_t functionIndex)
            -> std::optional<std::uint32_t> {
            std::vector<std::pair<std::uint32_t, std::size_t>> pending{{rootFrame, 0}};
            std::unordered_set<std::uint32_t> visited;
            std::optional<std::uint32_t> resultFrame;
            std::optional<std::size_t> resultDepth;
            for (std::size_t cursor = 0; cursor < pending.size(); ++cursor)
            {
                const auto [frameSerial, depth] = pending[cursor];
                if (!visited.insert(frameSerial).second ||
                    (resultDepth && depth > *resultDepth))
                {
                    continue;
                }
                if (const auto selected = functionByFrame.find(frameSerial);
                    selected != functionByFrame.end() &&
                    selected->second == functionIndex)
                {
                    if (resultFrame && *resultFrame != frameSerial)
                        return std::nullopt;
                    resultFrame = frameSerial;
                    resultDepth = depth;
                    continue;
                }
                if (const auto children = luaChildrenByFrame.find(frameSerial);
                    children != luaChildrenByFrame.end())
                {
                    for (std::uint32_t child : children->second)
                        pending.emplace_back(child, depth + 1);
                }
            }
            return resultFrame;
        };
        std::unordered_map<std::uint32_t, const AutonomousLuaCallEvent*>
            virtualCallByFrame;
        std::size_t selectedParentLuaCalls = 0;
        std::size_t vregOriginLuaCalls = 0;
        std::size_t mappedClosureLuaCalls = 0;
        for (const AutonomousLuaCallEvent& call : autonomousLuaCalls)
        {
            const auto parent = functionByFrame.find(call.frameSerial);
            if (parent == functionByFrame.end() || call.calleeWriteNode == 0)
                continue;
            ++selectedParentLuaCalls;
            if (!nodeHasVregOrigin(parent->second, call.calleeWriteNode))
                continue;
            ++vregOriginLuaCalls;
            const ValueFingerprint calleeIdentity = autonomousNodeIdentity(
                call.calleeWriteNode);
            const auto recovered = recoveredFunctionByClosure.find(calleeIdentity);
            if (recovered == recoveredFunctionByClosure.end())
                continue;
            ++mappedClosureLuaCalls;
            std::optional<std::uint32_t> targetFrame =
                descendantFrameForFunction(call.childFrameSerial, recovered->second);
            if (!targetFrame)
            {
                // pcall/coroutine and Luraph's C dispatch barrier can sever
                // the explicit Lua child edge.  The virtual invocation still
                // completes before its parent CALL observation is published,
                // so correlate the latest completed frame of the exact
                // captured function within that temporal interval.
                std::uint64_t bestLastInstruction = 0;
                for (const InterpreterFrame& candidate :
                     functions[recovered->second].frames)
                {
                    if (candidate.frameSerial < call.childFrameSerial ||
                        candidate.lastInstruction > call.instruction ||
                        candidate.lastInstruction < bestLastInstruction)
                    {
                        continue;
                    }
                    targetFrame = candidate.frameSerial;
                    bestLastInstruction = candidate.lastInstruction;
                }
            }
            if (targetFrame)
                virtualCallByFrame.try_emplace(*targetFrame, &call);
        }
        std::vector<std::size_t> maximumArgumentsByFunction(functions.size(), 0);
        for (const auto& [frameSerial, call] : virtualCallByFrame)
        {
            if (const auto owner = functionByFrame.find(frameSerial);
                owner != functionByFrame.end())
            {
                maximumArgumentsByFunction[owner->second] = std::max(
                    maximumArgumentsByFunction[owner->second],
                    call->arguments.size());
            }
        }
        std::vector<std::vector<std::pair<std::string, std::string>>>
            initialRegistersByFunction(functions.size());
        for (std::size_t functionIndex = 0; functionIndex < functions.size(); ++functionIndex)
        {
            for (const InterpreterFrame& frame : functions[functionIndex].frames)
            {
                const auto accesses = accessIndicesByFrame.find(frame.frameSerial);
                if (accesses == accessIndicesByFrame.end())
                    continue;
                std::uint64_t entryInstruction = std::numeric_limits<std::uint64_t>::max();
                for (std::uint32_t accessIndex : accesses->second)
                {
                    const VmTableAccess access = vmTableAccesses.get(accessIndex);
                    if (access.tableIdentity == frame.instructionStream &&
                        access.kind == static_cast<std::uint8_t>(VmTableAccessKind::Read) &&
                        access.keyIsInteger &&
                        (frame.columnar
                            ? (access.valueIdentity.type == LUA_TNUMBER ||
                                access.valueIdentity.type == LUA_TINTEGER)
                            : access.valueIdentity.type == LUA_TTABLE))
                    {
                        entryInstruction = access.instruction;
                        break;
                    }
                }

                std::unordered_map<std::string, VmTableAccess> entryState;
                std::vector<std::string> entryStateOrder;
                for (std::uint32_t accessIndex : accesses->second)
                {
                    const VmTableAccess access = vmTableAccesses.get(accessIndex);
                    if (access.instruction >= entryInstruction ||
                        access.tableIdentity != frame.registerBank)
                    {
                        continue;
                    }
                    const std::string key = accessKeyExpression(access);
                    if (!entryState.contains(key))
                        entryStateOrder.push_back(key);
                    entryState[key] = access;
                }

                const auto virtualCall = virtualCallByFrame.find(frame.frameSerial);
                const std::size_t parameterCount = virtualCall == virtualCallByFrame.end()
                    ? 0
                    : virtualCall->second->arguments.size();
                auto isParameter = [&](const VmTableAccess& access) {
                    if (!access.keyIsInteger || access.integerKey < 0)
                        return false;
                    const std::uint64_t key = static_cast<std::uint64_t>(access.integerKey);
                    return frame.columnar
                        ? key >= 1 && key <= parameterCount
                        : key < parameterCount;
                };
                std::unordered_set<std::string> observedSlots;
                for (const std::string& key : entryStateOrder)
                {
                    const VmTableAccess& access = entryState.at(key);
                    observedSlots.insert(key);
                    if (isParameter(access))
                        continue;
                    std::string value = literalFromIdentity(
                        access.valueIdentity, storedString(access.valueTextId));
                    if (value != "nil")
                    {
                        initialRegistersByFunction[functionIndex].push_back(
                            {key, std::move(value)});
                    }
                }

                for (std::uint32_t accessIndex : accesses->second)
                {
                    const VmTableAccess access = vmTableAccesses.get(accessIndex);
                    if (access.instruction < entryInstruction ||
                        access.tableIdentity != frame.registerBank)
                        continue;
                    const std::string key = accessKeyExpression(access);
                    if (!observedSlots.insert(key).second)
                        continue;
                    if (access.kind != static_cast<std::uint8_t>(VmTableAccessKind::Read))
                        continue;
                    if (isParameter(access))
                        continue;
                    std::string value = literalFromIdentity(
                        access.valueIdentity, storedString(access.valueTextId));
                    if (value != "nil")
                    {
                        initialRegistersByFunction[functionIndex].push_back(
                            {key, std::move(value)});
                    }
                }
            }
        }
        auto liveVregExpressionForIdentity = [&](std::size_t functionIndex,
                                                 std::uint32_t frameSerial,
                                                 std::uint64_t instruction,
                                                 const ValueFingerprint& target) {
            if (target.type == LUA_TNIL)
                return std::string{};
            const auto frameAccesses = accessIndicesByFrame.find(frameSerial);
            if (frameAccesses == accessIndicesByFrame.end())
                return std::string{};
            const auto frame = std::find_if(
                functions[functionIndex].frames.begin(),
                functions[functionIndex].frames.end(),
                [&](const InterpreterFrame& candidate) {
                    return candidate.frameSerial == frameSerial;
                });
            if (frame == functions[functionIndex].frames.end())
                return std::string{};

            struct LiveSlot
            {
                ValueFingerprint value;
                std::uint64_t sequence = 0;
            };
            std::unordered_map<std::string, LiveSlot> liveSlots;
            std::uint64_t sequence = 0;
            for (std::uint32_t accessIndex : frameAccesses->second)
            {
                const VmTableAccess access = vmTableAccesses.get(accessIndex);
                if (access.instruction > instruction)
                    break;
                if (access.tableIdentity != frame->registerBank)
                    continue;
                liveSlots[accessKeyExpression(access)] = {access.valueIdentity, ++sequence};
            }
            std::string best;
            std::uint64_t bestSequence = 0;
            for (const auto& [key, slot] : liveSlots)
            {
                if (slot.value == target && slot.sequence >= bestSequence)
                {
                    best = "registers[" + key + "]";
                    bestSequence = slot.sequence;
                }
            }
            return best;
        };
        auto liveVregExpression = [&](std::size_t functionIndex,
                                      std::uint32_t frameSerial,
                                      std::uint64_t instruction,
                                      std::uint32_t writeNode) {
            if (writeNode == 0 || writeNode >= registerWriteNodes.size())
                return std::string{};

            // A concrete read from the virtual register bank identifies the
            // guest slot exactly.  Do this before the identity lookup below:
            // two guest registers can legitimately contain the same scalar,
            // and choosing the most recently written equal value changes call
            // operands (for example, payload.step can become payload.result
            // when both happen to be 1).
            if (const auto read = tableReadByWriteNode.find(writeNode);
                read != tableReadByWriteNode.end() &&
                functions[functionIndex].registerBanks.contains(
                    read->second.tableIdentity))
            {
                return "registers[" + accessKeyExpression(read->second) + "]";
            }
            return liveVregExpressionForIdentity(
                functionIndex, frameSerial, instruction,
                autonomousNodeIdentity(writeNode));
        };
        struct RecoveredClosureSite
        {
            std::size_t parentFunctionIndex = 0;
            std::size_t targetFunctionIndex = 0;
            std::uint32_t parentFrameSerial = 0;
            std::uint64_t instruction = 0;
            ValueFingerprint closureIdentity;
        };
        std::unordered_map<ValueFingerprint, RecoveredClosureSite,
            ValueFingerprintHash> recoveredClosureSites;
        for (std::uint64_t rawIndex = 0; rawIndex < vmTableAccesses.size(); ++rawIndex)
        {
            const VmTableAccess access = vmTableAccesses.get(
                static_cast<std::uint32_t>(rawIndex));
            if (access.kind != static_cast<std::uint8_t>(VmTableAccessKind::Write))
                continue;
            const auto target = recoveredFunctionByClosure.find(access.valueIdentity);
            const auto parent = functionByFrame.find(access.frameSerial);
            if (target == recoveredFunctionByClosure.end() ||
                parent == functionByFrame.end() ||
                !functions[parent->second].registerBanks.contains(access.tableIdentity))
            {
                continue;
            }
            RecoveredClosureSite site{
                parent->second,
                target->second,
                access.frameSerial,
                access.instruction,
                access.valueIdentity,
            };
            auto [found, inserted] = recoveredClosureSites.try_emplace(
                access.valueIdentity, site);
            if (!inserted && access.instruction < found->second.instruction)
                found->second = site;
        }
        std::vector<std::optional<RecoveredClosureSite>>
            representativeClosureSiteByFunction(functions.size());
        for (const auto& [identity, site] : recoveredClosureSites)
        {
            (void)identity;
            std::optional<RecoveredClosureSite>& representative =
                representativeClosureSiteByFunction[site.targetFunctionIndex];
            if (!representative || site.instruction < representative->instruction)
                representative = site;
        }
        std::vector<std::size_t> closureCaptureEvidence(functions.size(), 0);
        for (std::size_t targetFunctionIndex = 0;
             targetFunctionIndex < functions.size();
             ++targetFunctionIndex)
        {
            const std::optional<RecoveredClosureSite>& site =
                representativeClosureSiteByFunction[targetFunctionIndex];
            if (!site)
                continue;
            std::unordered_set<std::string> matchedParentSlots;
            for (const InterpreterFrame& targetFrame :
                 functions[targetFunctionIndex].frames)
            {
                const auto accesses = accessIndicesByFrame.find(
                    targetFrame.frameSerial);
                if (accesses == accessIndicesByFrame.end())
                    continue;
                for (std::uint32_t accessIndex : accesses->second)
                {
                    const VmTableAccess access = vmTableAccesses.get(accessIndex);
                    if (access.kind != static_cast<std::uint8_t>(
                            VmTableAccessKind::Write) ||
                        access.tableIdentity != targetFrame.registerBank ||
                        access.valueIdentity.type == LUA_TNIL)
                    {
                        continue;
                    }
                    const std::string parentValue =
                        liveVregExpressionForIdentity(
                            site->parentFunctionIndex,
                            site->parentFrameSerial,
                            site->instruction,
                            access.valueIdentity);
                    if (parentValue.starts_with("registers["))
                        matchedParentSlots.insert(parentValue);
                }
            }
            closureCaptureEvidence[targetFunctionIndex] =
                matchedParentSlots.size();
        }
        struct CaptureSlotEvidence
        {
            std::string registerKey;
            std::uint16_t upvalueIndex = 0;
            bool mutableValue = false;
            bool directParentSeed = false;
        };
        std::unordered_map<ValueFingerprint, std::vector<VmClosureCaptureRecord>,
            ValueFingerprintHash> captureRecordsByClosure;
        for (std::uint64_t rawIndex = 0; rawIndex < vmClosureCaptures.size(); ++rawIndex)
        {
            const VmClosureCaptureRecord capture = vmClosureCaptures.get(
                static_cast<std::uint32_t>(rawIndex));
            captureRecordsByClosure[capture.closureIdentity].push_back(capture);
        }

        // A Luraph closure captures its already-decoded bytecode columns.  A
        // closure does not need to execute for those tables to be useful: the
        // decoder writes that populated them are part of the ordinary trace.
        // Reconstruct the last observed scalar value of every integer slot so
        // dormant prototypes can be lifted without speculatively invoking
        // user code after the script has completed.
        struct CapturedTableState
        {
            std::map<std::int64_t, VmTableAccess> slots;
            std::uint64_t reads = 0;
            std::uint64_t writes = 0;
            std::uint64_t snapshots = 0;
        };
        std::unordered_set<ValueFingerprint, ValueFingerprintHash>
            capturedTableIdentities;
        for (const auto& [closureIdentity, captures] : captureRecordsByClosure)
        {
            (void)closureIdentity;
            for (const VmClosureCaptureRecord& capture : captures)
            {
                if (capture.capturedIdentity.type == LUA_TTABLE)
                    capturedTableIdentities.insert(capture.capturedIdentity);
            }
        }
        std::unordered_map<ValueFingerprint, CapturedTableState,
            ValueFingerprintHash> capturedTableStates;
        capturedTableStates.reserve(capturedTableIdentities.size());
        for (std::uint64_t rawIndex = 0; rawIndex < vmTableAccesses.size(); ++rawIndex)
        {
            const VmTableAccess access = vmTableAccesses.get(
                static_cast<std::uint32_t>(rawIndex));
            if (!access.keyIsInteger ||
                !capturedTableIdentities.contains(access.tableIdentity))
            {
                continue;
            }
            CapturedTableState& state = capturedTableStates[access.tableIdentity];
            if (access.kind == static_cast<std::uint8_t>(VmTableAccessKind::Read))
                ++state.reads;
            else
                ++state.writes;
            // Reads are valuable when a host helper populated a table without
            // an observable Luau SETTABLE.  Since records are scanned in trace
            // order, either kind describes the exact value at this point.
            state.slots[access.integerKey] = access;
        }
        for (std::uint64_t rawIndex = 0;
             rawIndex < vmCapturedTableSlots.size();
             ++rawIndex)
        {
            const VmCapturedTableSlotRecord snapshot =
                vmCapturedTableSlots.get(static_cast<std::uint32_t>(rawIndex));
            capturedTableIdentities.insert(snapshot.tableIdentity);
            CapturedTableState& state =
                capturedTableStates[snapshot.tableIdentity];
            VmTableAccess access;
            access.instruction = snapshot.instruction;
            access.frameSerial = snapshot.frameSerial;
            access.tableIdentity = snapshot.tableIdentity;
            access.valueIdentity = snapshot.valueIdentity;
            access.integerKey = snapshot.integerKey;
            access.valueTextId = snapshot.valueTextId;
            access.kind = static_cast<std::uint8_t>(VmTableAccessKind::Read);
            access.keyIsInteger = 1;
            access.keyIdentity = {
                LUA_TINTEGER,
                static_cast<std::uint64_t>(snapshot.integerKey),
                0,
            };
            state.slots[snapshot.integerKey] = access;
            ++state.snapshots;
        }

        // Learn the closure layout from functions that did execute.  The
        // instruction-stream capture is an exact identity match, so this does
        // not depend on Luraph's randomized local names or opcode values.
        std::map<std::uint16_t, std::size_t> instructionStreamCaptureUpvalues;
        for (const auto& [closureIdentity, functionIndex] :
             recoveredFunctionByClosure)
        {
            const auto captures = captureRecordsByClosure.find(closureIdentity);
            if (captures == captureRecordsByClosure.end() ||
                functionIndex >= functions.size())
            {
                continue;
            }
            std::unordered_set<std::uint16_t> matchedUpvalues;
            for (const VmClosureCaptureRecord& capture : captures->second)
            {
                if (capture.capturedIdentity ==
                    functions[functionIndex].instructionStream)
                {
                    matchedUpvalues.insert(capture.upvalueIndex);
                }
            }
            for (std::uint16_t upvalueIndex : matchedUpvalues)
                ++instructionStreamCaptureUpvalues[upvalueIndex];
        }
        std::optional<std::uint16_t> instructionStreamCaptureUpvalue;
        std::size_t instructionStreamCaptureVotes = 0;
        bool instructionStreamCaptureAmbiguous = false;
        for (const auto& [upvalueIndex, count] :
             instructionStreamCaptureUpvalues)
        {
            if (count > instructionStreamCaptureVotes)
            {
                instructionStreamCaptureUpvalue = upvalueIndex;
                instructionStreamCaptureVotes = count;
                instructionStreamCaptureAmbiguous = false;
            }
            else if (count == instructionStreamCaptureVotes && count != 0)
                instructionStreamCaptureAmbiguous = true;
        }
        if (instructionStreamCaptureAmbiguous)
            instructionStreamCaptureUpvalue.reset();

        // Capture descriptors and table constants are one level below the
        // directly captured m/F tables.  Follow only those two roles instead
        // of indexing every transient VM table in the trace.  This keeps the
        // resident index bounded while recovering by-reference parent slots
        // and nested table constants needed by static prototype lowering.
        if (selectedLuraph && instructionStreamCaptureUpvalue)
        {
            const std::uint16_t streamUpvalue =
                *instructionStreamCaptureUpvalue;
            const std::array<std::uint16_t, 3> nestedRoots{
                static_cast<std::uint16_t>(streamUpvalue + 6), // m: captures
                static_cast<std::uint16_t>(streamUpvalue + 7), // z/environment
                static_cast<std::uint16_t>(streamUpvalue + 8), // F: constants
            };
            std::unordered_set<ValueFingerprint, ValueFingerprintHash> frontier;
            for (const auto& [closureIdentity, captures] :
                 captureRecordsByClosure)
            {
                (void)closureIdentity;
                for (const VmClosureCaptureRecord& capture : captures)
                {
                    if (capture.capturedIdentity.type != LUA_TTABLE ||
                        std::find(nestedRoots.begin(), nestedRoots.end(),
                            capture.upvalueIndex) == nestedRoots.end())
                    {
                        continue;
                    }
                    const auto root = capturedTableStates.find(
                        capture.capturedIdentity);
                    if (root == capturedTableStates.end())
                        continue;
                    for (const auto& [key, value] : root->second.slots)
                    {
                        (void)key;
                        if (value.valueIdentity.type == LUA_TTABLE &&
                            !capturedTableIdentities.contains(
                                value.valueIdentity))
                        {
                            frontier.insert(value.valueIdentity);
                        }
                    }
                }
            }
            for (std::size_t depth = 0; depth < 3 && !frontier.empty(); ++depth)
            {
                for (const ValueFingerprint& identity : frontier)
                    capturedTableIdentities.insert(identity);
                for (std::uint64_t rawIndex = 0;
                     rawIndex < vmTableAccesses.size();
                     ++rawIndex)
                {
                    const VmTableAccess access = vmTableAccesses.get(
                        static_cast<std::uint32_t>(rawIndex));
                    if (!access.keyIsInteger ||
                        !frontier.contains(access.tableIdentity))
                    {
                        continue;
                    }
                    CapturedTableState& state =
                        capturedTableStates[access.tableIdentity];
                    if (access.kind == static_cast<std::uint8_t>(
                            VmTableAccessKind::Read))
                    {
                        ++state.reads;
                    }
                    else
                        ++state.writes;
                    state.slots[access.integerKey] = access;
                }
                std::unordered_set<ValueFingerprint, ValueFingerprintHash>
                    nextFrontier;
                for (const ValueFingerprint& identity : frontier)
                {
                    const auto state = capturedTableStates.find(identity);
                    if (state == capturedTableStates.end())
                        continue;
                    for (const auto& [key, value] : state->second.slots)
                    {
                        (void)key;
                        if (value.valueIdentity.type == LUA_TTABLE &&
                            !capturedTableIdentities.contains(
                                value.valueIdentity))
                        {
                            nextFrontier.insert(value.valueIdentity);
                        }
                    }
                }
                frontier = std::move(nextFrontier);
            }
        }

        std::unordered_map<ValueFingerprint,
            std::map<std::int64_t, std::int64_t>, ValueFingerprintHash>
            luraphParentCaptureRegisters;
        std::unordered_map<ValueFingerprint, std::size_t,
            ValueFingerprintHash> luraphParentCaptureFunctions;
        std::unordered_map<ValueFingerprint, std::size_t,
            ValueFingerprintHash> uniqueRegisterBankOwners;
        std::unordered_set<ValueFingerprint, ValueFingerprintHash>
            ambiguousRegisterBankOwners;
        if (selectedLuraph && instructionStreamCaptureUpvalue)
        {
            for (std::size_t functionIndex = 0;
                 functionIndex < functions.size();
                 ++functionIndex)
            {
                for (const ValueFingerprint& registerBank :
                     functions[functionIndex].registerBanks)
                {
                    const auto [owner, inserted] =
                        uniqueRegisterBankOwners.try_emplace(
                            registerBank, functionIndex);
                    if (!inserted && owner->second != functionIndex)
                        ambiguousRegisterBankOwners.insert(registerBank);
                }
            }
            for (const auto& [closureIdentity, captures] :
                 captureRecordsByClosure)
            {
                std::map<std::uint16_t, ValueFingerprint> tablesByUpvalue;
                std::unordered_set<std::uint16_t> ambiguousUpvalues;
                for (const VmClosureCaptureRecord& capture : captures)
                {
                    if (capture.capturedIdentity.type != LUA_TTABLE)
                        continue;
                    auto [known, inserted] = tablesByUpvalue.try_emplace(
                        capture.upvalueIndex, capture.capturedIdentity);
                    if (!inserted && known->second != capture.capturedIdentity)
                        ambiguousUpvalues.insert(capture.upvalueIndex);
                }

                std::map<std::int64_t, std::int64_t> bestBindings;
                std::optional<std::size_t> bestParentFunction;
                bool ambiguousBest = false;
                for (const auto& [upvalueIndex, tableIdentity] :
                     tablesByUpvalue)
                {
                    if (ambiguousUpvalues.contains(upvalueIndex))
                        continue;
                    const auto tableState = capturedTableStates.find(
                        tableIdentity);
                    if (tableState == capturedTableStates.end())
                        continue;
                    std::map<std::int64_t, std::int64_t> candidateBindings;
                    std::optional<std::size_t> candidateParentFunction;
                    bool candidateParentAmbiguous = false;
                    for (const auto& [captureIndex, value] :
                         tableState->second.slots)
                    {
                        if (value.valueIdentity.type != LUA_TTABLE)
                            continue;
                        const auto descriptor = capturedTableStates.find(
                            value.valueIdentity);
                        if (descriptor == capturedTableStates.end())
                            continue;
                        const auto parentSlot = descriptor->second.slots.find(1);
                        const auto parentBank = descriptor->second.slots.find(2);
                        if (parentSlot == descriptor->second.slots.end() ||
                            parentBank == descriptor->second.slots.end() ||
                            parentBank->second.valueIdentity.type != LUA_TTABLE)
                        {
                            continue;
                        }
                        const ValueFingerprint& parentBankIdentity =
                            parentBank->second.valueIdentity;
                        const auto owner = uniqueRegisterBankOwners.find(
                            parentBankIdentity);
                        if (owner == uniqueRegisterBankOwners.end() ||
                            ambiguousRegisterBankOwners.contains(
                                parentBankIdentity))
                        {
                            continue;
                        }
                        // The helper frame that stores a Luraph closure is not
                        // necessarily the virtual function whose R table the
                        // closure captures.  The descriptor's o[2] identity is
                        // stronger evidence: require it to be a uniquely owned
                        // detected virtual register bank.  The reconstructed
                        // lexical parent is checked before source emission.
                        if (candidateParentFunction &&
                            *candidateParentFunction != owner->second)
                        {
                            candidateParentAmbiguous = true;
                            continue;
                        }
                        candidateParentFunction = owner->second;
                        if (const std::optional<std::int64_t> parentRegister =
                                fingerprintInteger(
                                    parentSlot->second.valueIdentity))
                        {
                            candidateBindings[captureIndex] = *parentRegister;
                        }
                    }
                    if (candidateParentAmbiguous ||
                        !candidateParentFunction)
                    {
                        continue;
                    }
                    if (candidateBindings.size() > bestBindings.size())
                    {
                        bestBindings = std::move(candidateBindings);
                        bestParentFunction = candidateParentFunction;
                        ambiguousBest = false;
                    }
                    else if (!candidateBindings.empty() &&
                        candidateBindings.size() == bestBindings.size() &&
                        (candidateBindings != bestBindings ||
                            candidateParentFunction != bestParentFunction))
                    {
                        ambiguousBest = true;
                    }
                }
                if (!bestBindings.empty() && !ambiguousBest &&
                    bestParentFunction)
                {
                    luraphParentCaptureRegisters[closureIdentity] =
                        std::move(bestBindings);
                    luraphParentCaptureFunctions[closureIdentity] =
                        *bestParentFunction;
                }
            }
        }

        struct LuraphCaptureCell
        {
            VmTableSlotKey key;
            std::optional<VmTableAccess> initialValue;
        };
        std::vector<LuraphCaptureCell> luraphCaptureCells(1);
        std::unordered_map<VmTableSlotKey, std::size_t, VmTableSlotKeyHash>
            luraphCaptureCellBySlot;
        std::unordered_map<ValueFingerprint,
            std::map<std::int64_t, std::size_t>, ValueFingerprintHash>
            luraphCaptureCellsByClosure;
        if (selectedLuraph && instructionStreamCaptureUpvalue)
        {
            const std::uint16_t captureTableUpvalue =
                static_cast<std::uint16_t>(
                    *instructionStreamCaptureUpvalue + 6);
            for (const auto& [closureIdentity, captures] :
                 captureRecordsByClosure)
            {
                std::optional<ValueFingerprint> captureTableIdentity;
                bool ambiguousCaptureTable = false;
                for (const VmClosureCaptureRecord& capture : captures)
                {
                    if (capture.upvalueIndex != captureTableUpvalue ||
                        capture.capturedIdentity.type != LUA_TTABLE)
                    {
                        continue;
                    }
                    if (captureTableIdentity &&
                        *captureTableIdentity != capture.capturedIdentity)
                    {
                        ambiguousCaptureTable = true;
                        break;
                    }
                    captureTableIdentity = capture.capturedIdentity;
                }
                if (!captureTableIdentity || ambiguousCaptureTable)
                    continue;
                const auto captureTable = capturedTableStates.find(
                    *captureTableIdentity);
                if (captureTable == capturedTableStates.end())
                    continue;
                for (const auto& [captureIndex, captured] :
                     captureTable->second.slots)
                {
                    if (captured.valueIdentity.type != LUA_TTABLE)
                        continue;
                    const auto descriptor = capturedTableStates.find(
                        captured.valueIdentity);
                    if (descriptor == capturedTableStates.end())
                        continue;
                    const auto parentSlot = descriptor->second.slots.find(1);
                    const auto parentBank = descriptor->second.slots.find(2);
                    if (parentSlot == descriptor->second.slots.end() ||
                        parentBank == descriptor->second.slots.end() ||
                        parentBank->second.valueIdentity.type != LUA_TTABLE)
                    {
                        continue;
                    }
                    const std::optional<std::int64_t> parentRegister =
                        fingerprintInteger(parentSlot->second.valueIdentity);
                    if (!parentRegister)
                        continue;
                    const VmTableSlotKey cellKey{
                        parentBank->second.valueIdentity,
                        canonicalVmTableKey({
                            LUA_TINTEGER,
                            static_cast<std::uint64_t>(*parentRegister),
                            0,
                        }),
                    };
                    auto [knownCell, inserted] =
                        luraphCaptureCellBySlot.try_emplace(
                            cellKey, luraphCaptureCells.size());
                    if (inserted)
                    {
                        LuraphCaptureCell cell;
                        cell.key = cellKey;
                        if (const auto bankState = capturedTableStates.find(
                                cellKey.table);
                            bankState != capturedTableStates.end())
                        {
                            if (const auto initial = bankState->second.slots.find(
                                    *parentRegister);
                                initial != bankState->second.slots.end())
                            {
                                cell.initialValue = initial->second;
                            }
                        }
                        luraphCaptureCells.push_back(std::move(cell));
                    }
                    luraphCaptureCellsByClosure[closureIdentity][captureIndex] =
                        knownCell->second;
                }
            }
        }

        auto luraphCaptureCellSources = [&](const ValueFingerprint& closureIdentity) {
            const auto cells = luraphCaptureCellsByClosure.find(closureIdentity);
            if (cells == luraphCaptureCellsByClosure.end())
                return std::string{"nil"};

            std::map<std::size_t, std::int64_t> parentRegisters;
            for (const auto& [captureIndex, cellIndex] : cells->second)
            {
                (void)captureIndex;
                if (cellIndex == 0 || cellIndex >= luraphCaptureCells.size())
                    continue;
                const std::optional<std::int64_t> parentRegister =
                    fingerprintInteger(luraphCaptureCells[cellIndex].key.key);
                if (parentRegister)
                    parentRegisters.try_emplace(cellIndex, *parentRegister);
            }
            if (parentRegisters.empty())
                return std::string{"nil"};

            std::ostringstream expression;
            expression << '{';
            bool first = true;
            for (const auto& [cellIndex, parentRegister] : parentRegisters)
            {
                if (!first)
                    expression << ", ";
                first = false;
                expression << '[' << cellIndex << "] = { register = " <<
                    parentRegister;
                const LuraphCaptureCell& cell = luraphCaptureCells[cellIndex];
                if (cell.initialValue)
                {
                    expression << ", has_initial = true, initial = " <<
                        literalFromIdentity(cell.initialValue->valueIdentity,
                            storedString(cell.initialValue->valueTextId));
                }
                expression << " }";
            }
            expression << '}';
            return expression.str();
        };

        struct EncodedLuraphInstruction
        {
            std::int64_t programCounter = 0;
            VmTableAccess opcode;
            // W, r, U, n, k, F, and source-line columns respectively.
            std::array<std::optional<VmTableAccess>, 7> columns;
        };
        struct EncodedLuraphPrototype
        {
            ValueFingerprint closureIdentity;
            ValueFingerprint instructionStream;
            std::vector<EncodedLuraphInstruction> instructions;
        };
        std::unordered_map<ValueFingerprint, EncodedLuraphPrototype,
            ValueFingerprintHash> encodedLuraphPrototypes;
        if (selectedLuraph && instructionStreamCaptureUpvalue)
        {
            const std::uint16_t streamUpvalue =
                *instructionStreamCaptureUpvalue;
            // The surrounding operand columns are established relative to the
            // stream capture by the executed wrappers.  Two intervening
            // captures hold the closure's mutable upvalues and environment,
            // not per-instruction operands.
            const std::array<std::uint16_t, 7> columnUpvalues{
                static_cast<std::uint16_t>(streamUpvalue + 1),
                static_cast<std::uint16_t>(streamUpvalue + 2),
                static_cast<std::uint16_t>(streamUpvalue + 3),
                static_cast<std::uint16_t>(streamUpvalue + 4),
                static_cast<std::uint16_t>(streamUpvalue + 5),
                static_cast<std::uint16_t>(streamUpvalue + 8),
                static_cast<std::uint16_t>(streamUpvalue + 9),
            };
            for (const auto& [closureIdentity, captures] :
                 captureRecordsByClosure)
            {
                std::map<std::uint16_t, ValueFingerprint> tableByUpvalue;
                std::unordered_set<std::uint16_t> ambiguousUpvalues;
                for (const VmClosureCaptureRecord& capture : captures)
                {
                    if (capture.capturedIdentity.type != LUA_TTABLE)
                        continue;
                    auto [known, inserted] = tableByUpvalue.try_emplace(
                        capture.upvalueIndex, capture.capturedIdentity);
                    if (!inserted && known->second != capture.capturedIdentity)
                        ambiguousUpvalues.insert(capture.upvalueIndex);
                }
                if (ambiguousUpvalues.contains(streamUpvalue) ||
                    !tableByUpvalue.contains(streamUpvalue))
                {
                    continue;
                }
                const ValueFingerprint streamIdentity =
                    tableByUpvalue.at(streamUpvalue);
                const auto streamState = capturedTableStates.find(streamIdentity);
                if (streamState == capturedTableStates.end())
                    continue;

                EncodedLuraphPrototype prototype;
                prototype.closureIdentity = closureIdentity;
                prototype.instructionStream = streamIdentity;
                for (const auto& [programCounter, opcode] :
                     streamState->second.slots)
                {
                    if (programCounter <= 0 || opcode.valueIdentity.type == LUA_TNIL ||
                        !fingerprintInteger(opcode.valueIdentity))
                    {
                        continue;
                    }
                    EncodedLuraphInstruction instruction;
                    instruction.programCounter = programCounter;
                    instruction.opcode = opcode;
                    for (std::size_t columnIndex = 0;
                         columnIndex < columnUpvalues.size();
                         ++columnIndex)
                    {
                        const std::uint16_t upvalueIndex =
                            columnUpvalues[columnIndex];
                        if (ambiguousUpvalues.contains(upvalueIndex))
                            continue;
                        const auto table = tableByUpvalue.find(upvalueIndex);
                        if (table == tableByUpvalue.end())
                            continue;
                        const auto state = capturedTableStates.find(table->second);
                        if (state == capturedTableStates.end())
                            continue;
                        if (const auto value = state->second.slots.find(programCounter);
                            value != state->second.slots.end() &&
                            value->second.valueIdentity.type != LUA_TNIL)
                        {
                            instruction.columns[columnIndex] = value->second;
                        }
                    }
                    prototype.instructions.push_back(std::move(instruction));
                }
                if (!prototype.instructions.empty())
                {
                    encodedLuraphPrototypes.emplace(
                        closureIdentity, std::move(prototype));
                }
            }
        }

        std::vector<const EncodedLuraphPrototype*>
            encodedLuraphPrototypeByFunction(functions.size(), nullptr);
        for (const auto& [closureIdentity, functionIndex] :
             recoveredFunctionByClosure)
        {
            if (functionIndex >= functions.size())
                continue;
            const auto encoded = encodedLuraphPrototypes.find(closureIdentity);
            if (encoded == encodedLuraphPrototypes.end() ||
                encoded->second.instructionStream !=
                    functions[functionIndex].instructionStream)
            {
                continue;
            }
            const EncodedLuraphPrototype*& selected =
                encodedLuraphPrototypeByFunction[functionIndex];
            if (!selected || encoded->second.instructions.size() >
                    selected->instructions.size())
            {
                selected = &encoded->second;
            }
        }

        struct StaticallyLoweredLuraphPrototype
        {
            std::vector<std::string> statements;
            std::string returnStatement;
            std::set<std::size_t> requiredCaptureCells;
        };
        std::unordered_map<ValueFingerprint, StaticallyLoweredLuraphPrototype,
            ValueFingerprintHash> staticallyLoweredLuraphPrototypes;
        for (const auto& [closureIdentity, prototype] :
             encodedLuraphPrototypes)
        {
            const auto captureRegisters =
                luraphParentCaptureRegisters.find(closureIdentity);
            const auto captureCells =
                luraphCaptureCellsByClosure.find(closureIdentity);
            if (captureRegisters == luraphParentCaptureRegisters.end() &&
                captureCells == luraphCaptureCellsByClosure.end())
                continue;
            std::unordered_map<std::int64_t,
                const EncodedLuraphInstruction*> instructionByPc;
            for (const EncodedLuraphInstruction& instruction :
                 prototype.instructions)
            {
                instructionByPc[instruction.programCounter] = &instruction;
            }
            if (!instructionByPc.contains(1))
                continue;

            auto columnInteger = [](const EncodedLuraphInstruction& instruction,
                                    std::size_t column)
                -> std::optional<std::int64_t> {
                if (column >= instruction.columns.size() ||
                    !instruction.columns[column])
                {
                    return std::nullopt;
                }
                return fingerprintInteger(
                    instruction.columns[column]->valueIdentity);
            };
            auto columnLiteral = [&](const EncodedLuraphInstruction& instruction,
                                     std::size_t column)
                -> std::optional<std::string> {
                if (column >= instruction.columns.size() ||
                    !instruction.columns[column])
                {
                    return std::nullopt;
                }
                const VmTableAccess& value = *instruction.columns[column];
                return literalFromIdentity(
                    value.valueIdentity, storedString(value.valueTextId));
            };

            StaticallyLoweredLuraphPrototype lowered;
            std::unordered_map<std::int64_t, std::string> registers;
            auto registerExpression = [&](std::int64_t index) {
                if (const auto known = registers.find(index);
                    known != registers.end())
                {
                    return known->second;
                }
                return "registers[" + std::to_string(index) + "]";
            };
            auto assignRegister = [&](std::int64_t index,
                                      std::string expression) {
                registers[index] = expression;
                lowered.statements.push_back(
                    "registers[" + std::to_string(index) + "] = " +
                    std::move(expression));
            };

            std::int64_t programCounter = 1;
            std::unordered_set<std::int64_t> visited;
            bool completed = false;
            const std::size_t maximumSteps =
                prototype.instructions.size() * 4 + 8;
            for (std::size_t step = 0; step < maximumSteps; ++step)
            {
                if (!visited.insert(programCounter).second)
                    break;
                const auto found = instructionByPc.find(programCounter);
                if (found == instructionByPc.end())
                    break;
                const EncodedLuraphInstruction& instruction = *found->second;
                const std::optional<std::int64_t> opcode =
                    fingerprintInteger(instruction.opcode.valueIdentity);
                if (!opcode)
                    break;

                if (*opcode == 63)
                {
                    // This Luraph handler writes p=r[p], followed by the
                    // dispatch loop's common p=p+1 epilogue.
                    const std::optional<std::int64_t> target =
                        columnInteger(instruction, 1); // r
                    if (!target)
                        break;
                    programCounter = *target + 1;
                    continue;
                }
                if (*opcode == 141)
                {
                    // Load a by-reference captured virtual register:
                    // o=m[U]; R[r]=o[2][o[1]].
                    const std::optional<std::int64_t> destination =
                        columnInteger(instruction, 1); // r
                    const std::optional<std::int64_t> captureIndex =
                        columnInteger(instruction, 2); // U
                    if (!destination || !captureIndex)
                        break;
                    if (captureCells != luraphCaptureCellsByClosure.end())
                    {
                        if (const auto cell = captureCells->second.find(
                                *captureIndex);
                            cell != captureCells->second.end())
                        {
                            lowered.requiredCaptureCells.insert(cell->second);
                            assignRegister(*destination,
                                "vm_parent_cells[" +
                                    std::to_string(cell->second) +
                                    "].value");
                            ++programCounter;
                            continue;
                        }
                    }
                    if (captureRegisters ==
                        luraphParentCaptureRegisters.end())
                    {
                        break;
                    }
                    const auto parentRegister = captureRegisters->second.find(
                        *captureIndex);
                    if (parentRegister == captureRegisters->second.end())
                        break;
                    assignRegister(*destination,
                        "vm_captures[" +
                            std::to_string(parentRegister->second) + "]");
                    ++programCounter;
                    continue;
                }
                if (*opcode == 134)
                {
                    // Store a by-reference captured virtual register:
                    // o=m[W]; o[2][o[1]]=R[r].
                    const std::optional<std::int64_t> captureIndex =
                        columnInteger(instruction, 0); // W
                    const std::optional<std::int64_t> sourceRegister =
                        columnInteger(instruction, 1); // r
                    if (!captureIndex || !sourceRegister ||
                        captureCells == luraphCaptureCellsByClosure.end())
                    {
                        break;
                    }
                    const auto cell = captureCells->second.find(*captureIndex);
                    if (cell == captureCells->second.end())
                        break;
                    lowered.requiredCaptureCells.insert(cell->second);
                    lowered.statements.push_back(
                        "vm_parent_cells[" +
                        std::to_string(cell->second) + "].value = " +
                        registerExpression(*sourceRegister));
                    ++programCounter;
                    continue;
                }
                if (*opcode == 191)
                {
                    // R[U] = R[r] == n
                    const std::optional<std::int64_t> destination =
                        columnInteger(instruction, 2); // U
                    const std::optional<std::int64_t> sourceRegister =
                        columnInteger(instruction, 1); // r
                    const std::optional<std::string> constant =
                        columnLiteral(instruction, 3); // n
                    if (!destination || !sourceRegister || !constant)
                        break;
                    assignRegister(*destination,
                        registerExpression(*sourceRegister) + " == " +
                            *constant);
                    ++programCounter;
                    continue;
                }
                if (*opcode == 114)
                {
                    // Single-result return: return R[r].
                    const std::optional<std::int64_t> sourceRegister =
                        columnInteger(instruction, 1); // r
                    if (!sourceRegister)
                        break;
                    lowered.returnStatement =
                        "return " + registerExpression(*sourceRegister);
                    completed = true;
                    break;
                }
                break;
            }
            if (completed)
            {
                staticallyLoweredLuraphPrototypes.emplace(
                    closureIdentity, std::move(lowered));
            }
        }
        std::vector<std::unordered_map<ValueFingerprint, CaptureSlotEvidence,
            ValueFingerprintHash>> captureSlotsByIdentity(functions.size());
        std::vector<std::unordered_set<ValueFingerprint, ValueFingerprintHash>>
            ambiguousCaptureIdentities(functions.size());
        std::size_t recoveredCaptureSlots = 0;
        std::size_t recoveredMutableCaptureSlots = 0;
        for (std::size_t targetFunctionIndex = 0;
             targetFunctionIndex < functions.size();
             ++targetFunctionIndex)
        {
            const std::optional<RecoveredClosureSite>& site =
                representativeClosureSiteByFunction[targetFunctionIndex];
            if (!site || closureCaptureEvidence[targetFunctionIndex] < 2)
                continue;
            const auto records = captureRecordsByClosure.find(site->closureIdentity);
            if (records == captureRecordsByClosure.end())
                continue;
            std::unordered_map<std::uint16_t,
                std::unordered_set<ValueFingerprint, ValueFingerprintHash>>
                identitiesByUpvalue;
            for (const VmClosureCaptureRecord& capture : records->second)
                identitiesByUpvalue[capture.upvalueIndex].insert(capture.capturedIdentity);

            for (const auto& [upvalueIndex, identities] : identitiesByUpvalue)
            {
                std::string parentRegister;
                bool ambiguousParent = false;
                for (const ValueFingerprint& identity : identities)
                {
                    const std::string candidate = liveVregExpressionForIdentity(
                        site->parentFunctionIndex,
                        site->parentFrameSerial,
                        site->instruction,
                        identity);
                    if (!candidate.starts_with("registers[") ||
                        candidate.size() <= std::string_view{"registers[]"}.size() ||
                        candidate.back() != ']')
                    {
                        continue;
                    }
                    const std::string key = candidate.substr(
                        std::string_view{"registers["}.size(),
                        candidate.size() - std::string_view{"registers["}.size() - 1);
                    if (parentRegister.empty())
                        parentRegister = key;
                    else if (parentRegister != key)
                        ambiguousParent = true;
                }
                if (parentRegister.empty() || ambiguousParent)
                    continue;

                const bool mutableValue = identities.size() > 1;
                ++recoveredCaptureSlots;
                if (mutableValue)
                    ++recoveredMutableCaptureSlots;
                for (const ValueFingerprint& identity : identities)
                {
                    if (ambiguousCaptureIdentities[targetFunctionIndex].contains(identity))
                        continue;
                    CaptureSlotEvidence evidence{
                        parentRegister,
                        upvalueIndex,
                        mutableValue,
                        true,
                    };
                    auto [known, inserted] = captureSlotsByIdentity[targetFunctionIndex]
                        .try_emplace(identity, evidence);
                    if (!inserted && known->second.registerKey != parentRegister)
                    {
                        captureSlotsByIdentity[targetFunctionIndex].erase(known);
                        ambiguousCaptureIdentities[targetFunctionIndex].insert(identity);
                    }
                }
            }
        }
        struct CaptureSiteObservation
        {
            std::unordered_set<ValueFingerprint, ValueFingerprintHash> identities;
            std::unordered_set<std::string> initialParentSlots;
        };
        auto captureSiteKey = [](std::int64_t vpc, std::string_view registerKey) {
            return std::to_string(vpc) + "\x1f" + std::string(registerKey);
        };
        std::vector<std::unordered_map<std::string, CaptureSiteObservation>>
            captureSiteObservations(functions.size());
        for (std::size_t targetFunctionIndex = 0;
             targetFunctionIndex < functions.size();
             ++targetFunctionIndex)
        {
            const std::optional<RecoveredClosureSite>& site =
                representativeClosureSiteByFunction[targetFunctionIndex];
            if (!site)
                continue;
            for (const InterpreterFrame& targetFrame :
                 functions[targetFunctionIndex].frames)
            {
                const auto accesses = accessIndicesByFrame.find(targetFrame.frameSerial);
                if (accesses == accessIndicesByFrame.end())
                    continue;
                std::optional<std::int64_t> currentVpc;
                for (std::uint32_t accessIndex : accesses->second)
                {
                    const VmTableAccess access = vmTableAccesses.get(accessIndex);
                    if (access.tableIdentity == targetFrame.instructionStream &&
                        access.kind == static_cast<std::uint8_t>(
                            VmTableAccessKind::Read) &&
                        access.keyIsInteger &&
                        (targetFrame.columnar
                            ? (access.valueIdentity.type == LUA_TNUMBER ||
                                access.valueIdentity.type == LUA_TINTEGER)
                            : access.valueIdentity.type == LUA_TTABLE))
                    {
                        currentVpc = access.integerKey;
                        continue;
                    }
                    if (!currentVpc ||
                        access.kind != static_cast<std::uint8_t>(
                            VmTableAccessKind::Write) ||
                        access.tableIdentity != targetFrame.registerBank ||
                        access.valueIdentity.type == LUA_TNIL)
                    {
                        continue;
                    }
                    const std::string key = captureSiteKey(
                        *currentVpc, accessKeyExpression(access));
                    CaptureSiteObservation& observation =
                        captureSiteObservations[targetFunctionIndex][key];
                    observation.identities.insert(access.valueIdentity);
                    if (nodeHasVregOrigin(
                            targetFunctionIndex, access.valueWriteNode))
                    {
                        continue;
                    }
                    bool matchesInvocationArgument = false;
                    if (const auto invocation = virtualCallByFrame.find(
                            targetFrame.frameSerial);
                        invocation != virtualCallByFrame.end())
                    {
                        for (const AutonomousOperand& argument :
                             invocation->second->arguments)
                        {
                            if (argument.writeNode != 0 &&
                                autonomousNodeIdentity(argument.writeNode) ==
                                    access.valueIdentity)
                            {
                                matchesInvocationArgument = true;
                                break;
                            }
                        }
                    }
                    if (matchesInvocationArgument)
                        continue;
                    const std::string parentValue = liveVregExpressionForIdentity(
                        site->parentFunctionIndex,
                        site->parentFrameSerial,
                        site->instruction,
                        access.valueIdentity);
                    if (parentValue.starts_with("registers[") &&
                        parentValue.ends_with(']'))
                    {
                        observation.initialParentSlots.insert(parentValue.substr(
                            std::string_view{"registers["}.size(),
                            parentValue.size() -
                                std::string_view{"registers["}.size() - 1));
                    }
                }
            }
        }
        std::vector<std::unordered_map<std::string, CaptureSlotEvidence>>
            captureSlotsByVirtualSite(functions.size());
        for (std::size_t functionIndex = 0;
             functionIndex < functions.size();
             ++functionIndex)
        {
            std::unordered_map<std::string,
                std::unordered_set<ValueFingerprint, ValueFingerprintHash>>
                identitiesBySlot;
            for (const auto& [siteKey, observation] :
                 captureSiteObservations[functionIndex])
            {
                if (observation.initialParentSlots.size() != 1)
                    continue;
                const std::string& slot = *observation.initialParentSlots.begin();
                captureSlotsByVirtualSite[functionIndex][siteKey] = {
                    slot, 0, false, true};
                identitiesBySlot[slot].insert(
                    observation.identities.begin(), observation.identities.end());
            }
            bool changed = true;
            while (changed)
            {
                changed = false;
                for (const auto& [siteKey, observation] :
                     captureSiteObservations[functionIndex])
                {
                    if (captureSlotsByVirtualSite[functionIndex].contains(siteKey) ||
                        observation.identities.size() < 2)
                    {
                        continue;
                    }
                    std::string bestSlot;
                    std::size_t bestOverlap = 0;
                    bool ambiguous = false;
                    for (const auto& [slot, knownIdentities] : identitiesBySlot)
                    {
                        std::size_t overlap = 0;
                        for (const ValueFingerprint& identity :
                             observation.identities)
                        {
                            if (knownIdentities.contains(identity))
                                ++overlap;
                        }
                        if (overlap > bestOverlap)
                        {
                            bestSlot = slot;
                            bestOverlap = overlap;
                            ambiguous = false;
                        }
                        else if (overlap != 0 && overlap == bestOverlap &&
                            slot != bestSlot)
                        {
                            ambiguous = true;
                        }
                    }
                    // Two matching concrete states are strong enough to join
                    // repeated GETUPVAL/SETUPVAL sites while excluding a
                    // singleton LOADK that happens to equal the counter.
                    if (ambiguous || bestOverlap < 2)
                        continue;
                    captureSlotsByVirtualSite[functionIndex][siteKey] = {
                        bestSlot, 0, true, false};
                    identitiesBySlot[bestSlot].insert(
                        observation.identities.begin(), observation.identities.end());
                    changed = true;
                }
            }
            std::unordered_set<std::string> reportedSlots;
            for (auto& [siteKey, evidence] :
                 captureSlotsByVirtualSite[functionIndex])
            {
                (void)siteKey;
                evidence.mutableValue = identitiesBySlot[evidence.registerKey].size() > 1;
                if (reportedSlots.insert(evidence.registerKey).second)
                {
                    ++recoveredCaptureSlots;
                    if (evidence.mutableValue)
                        ++recoveredMutableCaptureSlots;
                }
            }
        }
        enum class LuraphCaptureCellOperationKind : std::uint8_t
        {
            Load,
            Store,
        };
        struct LuraphCaptureCellOperation
        {
            LuraphCaptureCellOperationKind kind =
                LuraphCaptureCellOperationKind::Load;
            std::size_t cellIndex = 0;
            std::int64_t registerIndex = 0;
        };
        std::vector<std::unordered_map<std::int64_t,
            LuraphCaptureCellOperation>> luraphCaptureCellOperations(
                functions.size());
        if (selectedLuraph)
        {
            for (std::size_t functionIndex = 0;
                 functionIndex < encodedLuraphPrototypeByFunction.size();
                 ++functionIndex)
            {
                const EncodedLuraphPrototype* prototype =
                    encodedLuraphPrototypeByFunction[functionIndex];
                if (!prototype)
                    continue;
                const auto cells = luraphCaptureCellsByClosure.find(
                    prototype->closureIdentity);
                if (cells == luraphCaptureCellsByClosure.end())
                    continue;
                for (const EncodedLuraphInstruction& instruction :
                     prototype->instructions)
                {
                    const std::optional<std::int64_t> opcode =
                        fingerprintInteger(instruction.opcode.valueIdentity);
                    if (!opcode || (*opcode != 141 && *opcode != 134))
                        continue;
                    const std::size_t captureColumn = *opcode == 141 ? 2 : 0;
                    if (!instruction.columns[captureColumn] ||
                        !instruction.columns[1])
                    {
                        continue;
                    }
                    const std::optional<std::int64_t> captureIndex =
                        fingerprintInteger(
                            instruction.columns[captureColumn]->valueIdentity);
                    const std::optional<std::int64_t> registerIndex =
                        fingerprintInteger(
                            instruction.columns[1]->valueIdentity);
                    if (!captureIndex || !registerIndex)
                        continue;
                    const auto cell = cells->second.find(*captureIndex);
                    if (cell == cells->second.end())
                        continue;
                    luraphCaptureCellOperations[functionIndex].try_emplace(
                        instruction.programCounter,
                        LuraphCaptureCellOperation{
                            *opcode == 141
                                ? LuraphCaptureCellOperationKind::Load
                                : LuraphCaptureCellOperationKind::Store,
                            cell->second,
                            *registerIndex,
                        });
                }
            }
        }
        std::vector<bool> functionUsesClosureContext(functions.size(), false);
        std::vector<bool> functionUsesParentCaptureCells(functions.size(), false);
        bool usesClosureFactory = !staticallyLoweredLuraphPrototypes.empty() ||
            luraphCaptureCells.size() > 1;
        auto callable = [](std::string expression) {
            bool simple = !expression.empty();
            std::size_t start = 0;
            while (simple && start < expression.size())
            {
                const std::size_t separator = expression.find('.', start);
                const std::string_view part(
                    expression.data() + start,
                    (separator == std::string::npos ? expression.size() : separator) - start);
                simple = autonomousIdentifier(part);
                if (separator == std::string::npos)
                    break;
                start = separator + 1;
            }
            return simple ? expression : "(" + expression + ")";
        };
        auto join = [](const std::vector<std::string>& values, std::string_view separator) {
            std::ostringstream out;
            for (std::size_t index = 0; index < values.size(); ++index)
            {
                if (index)
                    out << separator;
                out << values[index];
            }
            return out.str();
        };
        auto validateRenderedNode = [&](std::uint32_t nodeId, std::string expression) {
            if (nodeId == 0 || nodeId >= registerWriteNodes.size())
                return expression;
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            const ValueFingerprint observedIdentity = autonomousNodeIdentity(nodeId);
            const std::string observed = node.valueId != 0 && node.valueId < strings.size()
                ? literalFromValue(strings[node.valueId])
                : literalFromIdentity(observedIdentity);
            const bool invalidReceiver = expression.find("(true)[") != std::string::npos ||
                expression.find("(false)[") != std::string::npos ||
                expression.find("(nil)[") != std::string::npos ||
                expression.find("({})[") != std::string::npos;
            const bool booleanMismatch = (expression == "true" || expression == "false") &&
                observedIdentity.type != LUA_TBOOLEAN;
            const bool stringMismatch = !expression.empty() &&
                (expression.front() == '\"' || expression.front() == '\'') &&
                observedIdentity.type != LUA_TSTRING;
            const bool nilArithmetic = observedIdentity.type != LUA_TNIL &&
                (expression.find("nil *") != std::string::npos ||
                    expression.find("* nil") != std::string::npos ||
                    expression.find("nil +") != std::string::npos ||
                    expression.find("+ nil") != std::string::npos ||
                    expression.find("nil -") != std::string::npos ||
                    expression.find("- nil") != std::string::npos ||
                    expression.find("nil /") != std::string::npos ||
                    expression.find("/ nil") != std::string::npos ||
                    expression.find("nil %") != std::string::npos ||
                    expression.find("% nil") != std::string::npos ||
                    expression.find("-(nil") != std::string::npos);
            if ((invalidReceiver || booleanMismatch || stringMismatch || nilArithmetic ||
                    expression.size() > 2048) &&
                !observed.empty() && observed != "nil")
            {
                return observed;
            }
            return expression;
        };

        std::vector<std::unordered_map<std::uint32_t, std::string>> expressionCaches(functions.size());
        std::vector<std::unordered_map<std::uint32_t, bool>> dependencyCaches(functions.size());
        std::function<std::string(std::size_t, std::uint32_t, std::unordered_set<std::uint32_t>&)>
            renderNode;
        std::function<std::string(std::size_t, const AutonomousTrigger&,
            std::unordered_set<std::uint32_t>&)> renderCall;
        std::function<std::string(std::size_t, const AutonomousLuaCallEvent&,
            std::unordered_set<std::uint32_t>&)> renderLuaCall;
        std::function<std::string(std::size_t, const CallResultRef&,
            std::unordered_set<std::uint32_t>&)> renderObservedCall;
        std::function<bool(std::size_t, std::uint32_t, std::unordered_set<std::uint32_t>&)>
            dependsOnVreg;

        renderCall = [&](std::size_t functionIndex, const AutonomousTrigger& trigger,
                         std::unordered_set<std::uint32_t>& active) {
            std::string callee = trigger.calleeExpression;
            if (trigger.kind == AutonomousTriggerKind::InstanceNamecall)
            {
                std::string receiver = liveVregExpression(
                    functionIndex, trigger.frameSerial, trigger.instruction,
                    trigger.receiverWriteNode);
                if (receiver.empty())
                {
                    receiver = renderNode(
                        functionIndex, trigger.receiverWriteNode, active);
                }
                std::vector<std::string> arguments;
                for (const AutonomousOperand& operand : trigger.arguments)
                {
                    std::string argument = liveVregExpression(
                        functionIndex, trigger.frameSerial, trigger.instruction,
                        operand.writeNode);
                    if (argument.empty())
                        argument = renderNode(functionIndex, operand.writeNode, active);
                    arguments.push_back(std::move(argument));
                }
                if (autonomousIdentifier(trigger.member))
                    return receiver + ":" + trigger.member + "(" + join(arguments, ", ") + ")";
                arguments.insert(arguments.begin(), receiver);
                return receiver + "[\"" + escapeText(trigger.member) + "\"](" +
                    join(arguments, ", ") + ")";
            }
            if (callee.empty())
            {
                callee = liveVregExpression(
                    functionIndex, trigger.frameSerial, trigger.instruction,
                    trigger.calleeWriteNode);
                if (callee.empty())
                    callee = renderNode(functionIndex, trigger.calleeWriteNode, active);
            }
            if (callee.empty() || callee == "nil")
                callee = "external_c_unresolved";
            std::vector<std::string> arguments;
            for (std::size_t argumentIndex = 0;
                 argumentIndex < trigger.arguments.size();
                 ++argumentIndex)
            {
                const AutonomousOperand& operand = trigger.arguments[argumentIndex];
                if (const auto firstResult = callResults.find(operand.writeNode);
                    firstResult != callResults.end() && firstResult->second.index == 0 &&
                    firstResult->second.groupKey() != static_cast<const void*>(&trigger))
                {
                    const std::size_t remaining = trigger.arguments.size() - argumentIndex;
                    const std::vector<std::uint32_t>& producerResults =
                        firstResult->second.resultWriteNodes();
                    bool completeSuffix = producerResults.size() == remaining;
                    for (std::size_t resultIndex = 0;
                         completeSuffix && resultIndex < remaining;
                         ++resultIndex)
                    {
                        completeSuffix = trigger.arguments[argumentIndex + resultIndex].writeNode ==
                            producerResults[resultIndex];
                    }
                    if (completeSuffix)
                    {
                        arguments.push_back(renderObservedCall(
                            functionIndex, firstResult->second, active));
                        break;
                    }
                }
                std::string expression = liveVregExpression(
                    functionIndex, trigger.frameSerial, trigger.instruction,
                    operand.writeNode);
                if (expression.empty())
                    expression = renderNode(functionIndex, operand.writeNode, active);
                if ((expression.empty() || expression == "nil") && !operand.observedValue.empty())
                    expression = literalFromValue(operand.observedValue);
                arguments.push_back(std::move(expression));
            }
            return callable(std::move(callee)) + "(" + join(arguments, ", ") + ")";
        };

        renderLuaCall = [&](std::size_t functionIndex,
                            const AutonomousLuaCallEvent& call,
                            std::unordered_set<std::uint32_t>& active) {
            std::string callee = liveVregExpression(
                functionIndex, call.frameSerial, call.instruction,
                call.calleeWriteNode);
            if (callee.empty() && call.calleeWriteNode != 0)
            {
                callee = renderNode(functionIndex, call.calleeWriteNode, active);
            }
            if ((callee.empty() || callee == "nil") &&
                nearestRecoveredFunction(call.childFrameSerial))
            {
                const std::size_t recovered =
                    *nearestRecoveredFunction(call.childFrameSerial);
                callee = functions[recovered].name;
            }
            if (callee.empty() || callee == "nil")
                callee = "external_c_unresolved";

            std::vector<std::string> arguments;
            arguments.reserve(call.arguments.size());
            for (const AutonomousOperand& operand : call.arguments)
            {
                std::string argument = liveVregExpression(
                    functionIndex, call.frameSerial, call.instruction,
                    operand.writeNode);
                if (argument.empty())
                    argument = renderNode(functionIndex, operand.writeNode, active);
                if ((argument.empty() || argument == "nil") &&
                    !operand.observedValue.empty())
                {
                    argument = literalFromValue(operand.observedValue);
                }
                arguments.push_back(std::move(argument));
            }
            return callable(std::move(callee)) + "(" + join(arguments, ", ") + ")";
        };

        renderObservedCall = [&](std::size_t functionIndex,
                                 const CallResultRef& call,
                                 std::unordered_set<std::uint32_t>& active) {
            return call.luaCall
                ? renderLuaCall(functionIndex, *call.luaCall, active)
                : renderCall(functionIndex, *call.trigger, active);
        };

        renderNode = [&](std::size_t functionIndex, std::uint32_t nodeId,
                         std::unordered_set<std::uint32_t>& active) -> std::string {
            if (nodeId == 0 || nodeId >= registerWriteNodes.size())
                return "nil";
            if (const auto cached = expressionCaches[functionIndex].find(nodeId);
                cached != expressionCaches[functionIndex].end())
            {
                return cached->second;
            }
            // Obfuscators such as Luraph can build tens of thousands of
            // single-source register versions before reaching an observable
            // operation.  Do not mirror that linear graph on the native C++
            // stack; the concrete value remains a sound leaf when the bounded
            // renderer has already walked far enough to recover an epoch.
            if (active.size() >= 256)
            {
                const RegisterWriteNode leaf = registerWriteNodes.get(nodeId);
                return leaf.valueId != 0 && leaf.valueId < strings.size()
                    ? literalFromValue(strings[leaf.valueId])
                    : literalFromIdentity(autonomousNodeIdentity(nodeId));
            }
            if (!active.insert(nodeId).second)
            {
                const RegisterWriteNode cycle = registerWriteNodes.get(nodeId);
                return cycle.valueId != 0 && cycle.valueId < strings.size()
                    ? literalFromValue(strings[cycle.valueId])
                    : literalFromIdentity(autonomousNodeIdentity(nodeId));
            }
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            const ValueFingerprint nodeIdentity = autonomousNodeIdentity(nodeId);
            if (const auto recovered = recoveredFunctionByClosure.find(nodeIdentity);
                recovered != recoveredFunctionByClosure.end())
            {
                std::string expression;
                if (const auto read = tableReadByWriteNode.find(nodeId);
                    read != tableReadByWriteNode.end() &&
                    !functions[functionIndex].instructionRecords.contains(
                        read->second.tableIdentity) &&
                    read->second.tableIdentity !=
                        functions[functionIndex].instructionStream)
                {
                    std::string receiver = liveVregExpression(
                        functionIndex, read->second.frameSerial,
                        read->second.instruction,
                        read->second.receiverWriteNode);
                    if (!receiver.empty())
                    {
                        std::string keyExpression = accessKeyExpression(read->second);
                        if (read->second.keyWriteNode != 0)
                        {
                            std::string renderedKey = renderNode(
                                functionIndex, read->second.keyWriteNode, active);
                            if (!renderedKey.empty() && renderedKey != "nil")
                                keyExpression = std::move(renderedKey);
                        }
                        expression = callable(std::move(receiver)) + "[" +
                            keyExpression + "]";
                    }
                }
                if (expression.empty())
                    expression = functions[recovered->second].name;
                active.erase(nodeId);
                expressionCaches[functionIndex][nodeId] = expression;
                return expression;
            }

            if (const auto access = tableReadByWriteNode.find(nodeId);
                access != tableReadByWriteNode.end())
            {
                const VmTableAccess& read = access->second;
                std::string expression;
                const std::string nativeValue = functionValueExpression(
                    storedString(read.valueTextId));
                if (!nativeValue.empty())
                {
                    // A native C-closure identity is concrete and globally
                    // stable.  Prefer it over receiver provenance: flattened
                    // VMs aggressively reuse the same host register for the
                    // environment table, method, and later arguments.
                    expression = nativeValue;
                }
                else if (!functions[functionIndex].instructionRecords.contains(
                             read.tableIdentity) &&
                    read.tableIdentity != functions[functionIndex].instructionStream)
                {
                    std::string receiver = liveVregExpression(
                        functionIndex, read.frameSerial, read.instruction,
                        read.receiverWriteNode);
                    if (!receiver.empty())
                    {
                        std::string keyExpression = accessKeyExpression(read);
                        if (read.keyWriteNode != 0)
                        {
                            std::string renderedKey = renderNode(
                                functionIndex, read.keyWriteNode, active);
                            if (!renderedKey.empty() && renderedKey != "nil")
                                keyExpression = std::move(renderedKey);
                        }
                        expression = callable(std::move(receiver)) + "[" +
                            keyExpression + "]";
                    }
                }
                if (expression.empty())
                {
                    if (const auto recovered = recoveredFunctionByClosure.find(
                            read.valueIdentity);
                        recovered != recoveredFunctionByClosure.end())
                    {
                        expression = functions[recovered->second].name;
                    }
                }
                if (expression.empty() &&
                    functions[functionIndex].registerBanks.contains(read.tableIdentity))
                {
                    expression = "registers[" + accessKeyExpression(read) + "]";
                    ++result.virtualRegisterReads;
                }
                else if (expression.empty() &&
                    (functions[functionIndex].instructionRecords.contains(read.tableIdentity) ||
                    read.tableIdentity == functions[functionIndex].instructionStream)
                )
                {
                    expression = literalFromIdentity(
                        read.valueIdentity, storedString(read.valueTextId));
                }
                else if (expression.empty())
                {
                    std::string keyExpression = accessKeyExpression(read);
                    if (read.keyWriteNode != 0)
                    {
                        std::string renderedKey = renderNode(
                            functionIndex, read.keyWriteNode, active);
                        if (!renderedKey.empty() && renderedKey != "nil")
                            keyExpression = std::move(renderedKey);
                    }
                    // SETTABLE records an exact immutable version for each
                    // concrete slot. Prefer that producer when available;
                    // IronBrew uses temporary tables to marshal MULTRET values
                    // and rendering only the receiver would collapse these to
                    // {}[index], severing the virtual register dataflow.
                    if (const auto exact = exactTableReadSource.find(nodeId);
                        exact != exactTableReadSource.end())
                    {
                        expression = renderNode(functionIndex, exact->second, active);
                    }
                    forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                        if (expression.empty() && source.tableLoadIndex != 0 &&
                            source.sourceWriteNode != 0 &&
                            source.sourceWriteNode != read.receiverWriteNode &&
                            source.sourceWriteNode != read.keyWriteNode)
                        {
                            expression = renderNode(
                                functionIndex, source.sourceWriteNode, active);
                        }
                    });
                    std::string receiver;
                    if (expression.empty() || expression == "nil")
                        receiver = renderNode(functionIndex, read.receiverWriteNode, active);
                    if ((expression.empty() || expression == "nil") &&
                        (receiver.empty() || receiver == "nil"))
                    {
                        expression = node.valueId != 0 && node.valueId < strings.size()
                            ? literalFromValue(strings[node.valueId])
                            : literalFromIdentity(
                                read.valueIdentity, storedString(read.valueTextId));
                    }
                    else if (expression.empty() || expression == "nil")
                        expression = callable(std::move(receiver)) + "[" +
                            keyExpression + "]";
                }
                active.erase(nodeId);
                expression = validateRenderedNode(nodeId, std::move(expression));
                expressionCaches[functionIndex][nodeId] = expression;
                return expression;
            }
            if (const auto call = callResults.find(nodeId); call != callResults.end())
            {
                std::string expression = renderObservedCall(
                    functionIndex, call->second, active);
                if (call->second.index != 0)
                    expression = "select(" + std::to_string(call->second.index + 1) + ", " +
                        expression + ")";
                active.erase(nodeId);
                expressionCaches[functionIndex][nodeId] = expression;
                return expression;
            }
            if (nodeIdentity.type == LUA_TTABLE &&
                functions[functionIndex].registerBanks.contains(nodeIdentity))
            {
                active.erase(nodeId);
                expressionCaches[functionIndex][nodeId] = "registers";
                return "registers";
            }
            std::vector<std::string> sources;
            sources.reserve(node.sourceCount);
            forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                if (source.sourceWriteNode != 0)
                    sources.push_back(renderNode(functionIndex, source.sourceWriteNode, active));
                else if (source.tableLoadIndex != 0 &&
                    source.tableLoadIndex < tableLoadSnapshots.size())
                {
                    const StoredTableLoadSnapshot load = tableLoadSnapshots.get(source.tableLoadIndex);
                    if (const std::string_view nativePath = storedString(load.nativePathId);
                        !nativePath.empty())
                    {
                        sources.emplace_back(nativePath);
                    }
                    else
                        sources.push_back(literalFromValue(storedString(load.valueId)));
                }
                else
                    sources.push_back(locationValue(source.location));
            });
            std::string expression;
            const std::string operation = operationName(node.operationLocation);
            auto binary = [&](std::string_view symbol, bool reverse = false) {
                if (sources.empty())
                    return std::string{"nil"};
                if (sources.size() < 2)
                    return sources.front();
                return "(" + (reverse ? sources[1] : sources[0]) + " " +
                    std::string(symbol) + " " + (reverse ? sources[0] : sources[1]) + ")";
            };
            if (operation == "ADD" || operation == "ADDK" || operation == "FORNLOOP_ADD") expression = binary("+");
            else if (operation == "SUB" || operation == "SUBK") expression = binary("-");
            else if (operation == "SUBRK") expression = binary("-", true);
            else if (operation == "MUL" || operation == "MULK") expression = binary("*");
            else if (operation == "DIV" || operation == "DIVK") expression = binary("/");
            else if (operation == "DIVRK") expression = binary("/", true);
            else if (operation == "MOD" || operation == "MODK") expression = binary("%");
            else if (operation == "POW" || operation == "POWK") expression = binary("^");
            else if (operation == "IDIV" || operation == "IDIVK") expression = binary("//");
            else if (operation == "AND" || operation == "ANDK") expression = binary("and");
            else if (operation == "OR" || operation == "ORK") expression = binary("or");
            else if (operation == "CONCAT") expression = join(sources, " .. ");
            else if (operation == "NOT") expression = sources.empty() ? "nil" : "not (" + sources.front() + ")";
            else if (operation == "MINUS") expression = sources.empty() ? "nil" : "-(" + sources.front() + ")";
            else if (operation == "LENGTH") expression = sources.empty() ? "nil" : "#(" + sources.front() + ")";
            else if (operation == "TABLE_GET" && sources.size() >= 3)
                expression = callable(sources[1]) + "[" + sources[2] + "]";
            else if (!sources.empty())
                expression = sources.front();
            else if (node.valueId != 0 && node.valueId < strings.size())
                expression = literalFromValue(strings[node.valueId]);
            else
                expression = literalFromIdentity(autonomousNodeIdentity(nodeId));

            expression = validateRenderedNode(nodeId, std::move(expression));
            active.erase(nodeId);
            expressionCaches[functionIndex][nodeId] = expression;
            return expression;
        };

        dependsOnVreg = [&](std::size_t functionIndex, std::uint32_t nodeId,
                            std::unordered_set<std::uint32_t>& active) -> bool {
            if (nodeId == 0 || nodeId >= registerWriteNodes.size())
                return false;
            if (const auto cached = dependencyCaches[functionIndex].find(nodeId);
                cached != dependencyCaches[functionIndex].end())
            {
                return cached->second;
            }
            if (active.size() >= 256)
                return false;
            if (!active.insert(nodeId).second)
                return false;
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            const ValueFingerprint nodeIdentity = autonomousNodeIdentity(nodeId);
            bool dependent = nodeIdentity.type == LUA_TTABLE &&
                functions[functionIndex].registerBanks.contains(nodeIdentity);
            if (const auto access = tableReadByWriteNode.find(nodeId);
                access != tableReadByWriteNode.end() &&
                functions[functionIndex].registerBanks.contains(access->second.tableIdentity))
            {
                dependent = true;
            }
            if (!dependent)
            {
                forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                    if (!dependent && source.sourceWriteNode != 0)
                        dependent = dependsOnVreg(functionIndex, source.sourceWriteNode, active);
                });
            }
            if (!dependent)
            {
                if (const auto call = callResults.find(nodeId); call != callResults.end())
                {
                    const std::uint32_t calleeWriteNode = call->second.luaCall
                        ? call->second.luaCall->calleeWriteNode
                        : call->second.trigger->calleeWriteNode;
                    const std::vector<AutonomousOperand>& arguments = call->second.luaCall
                        ? call->second.luaCall->arguments
                        : call->second.trigger->arguments;
                    dependent = dependsOnVreg(
                        functionIndex, calleeWriteNode, active);
                    for (const AutonomousOperand& operand : arguments)
                    {
                        if (!dependent)
                            dependent = dependsOnVreg(functionIndex, operand.writeNode, active);
                    }
                }
            }
            active.erase(nodeId);
            dependencyCaches[functionIndex][nodeId] = dependent;
            return dependent;
        };

        std::vector<std::unordered_map<std::uint32_t, std::optional<CallResultRef>>>
            callResultOriginCaches(functions.size());
        std::function<std::optional<CallResultRef>(std::size_t, std::uint32_t,
            std::uint64_t, std::uint64_t, std::unordered_set<std::uint32_t>&)>
            callResultOrigin;
        callResultOrigin = [&](std::size_t functionIndex, std::uint32_t nodeId,
                               std::uint64_t epochStart, std::uint64_t epochEnd,
                               std::unordered_set<std::uint32_t>& visited)
            -> std::optional<CallResultRef> {
            if (nodeId == 0 || nodeId >= registerWriteNodes.size() || visited.size() >= 256 ||
                !visited.insert(nodeId).second)
            {
                return std::nullopt;
            }
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            if (node.instruction < epochStart || node.instruction > epochEnd)
                return std::nullopt;
            if (const auto cached = callResultOriginCaches[functionIndex].find(nodeId);
                cached != callResultOriginCaches[functionIndex].end())
            {
                return cached->second;
            }
            if (const auto direct = callResults.find(nodeId); direct != callResults.end())
            {
                callResultOriginCaches[functionIndex][nodeId] = direct->second;
                return direct->second;
            }
            std::optional<CallResultRef> resultOrigin;
            auto considerOrigin = [&](std::optional<CallResultRef> candidate) {
                if (candidate && (!resultOrigin ||
                        (candidate->fromLuaCall() && !resultOrigin->fromLuaCall())))
                {
                    resultOrigin = candidate;
                }
            };
            if (const auto read = tableReadByWriteNode.find(nodeId);
                read != tableReadByWriteNode.end())
            {
                if (functions[functionIndex].registerBanks.contains(read->second.tableIdentity))
                {
                    callResultOriginCaches[functionIndex][nodeId] = std::nullopt;
                    return std::nullopt;
                }
                if (const auto exact = exactTableReadSource.find(nodeId);
                    exact != exactTableReadSource.end())
                {
                    considerOrigin(callResultOrigin(
                        functionIndex, exact->second, epochStart, epochEnd, visited));
                }
                bool hadExactSlotLineage = false;
                forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                    if (source.tableLoadIndex != 0 && source.sourceWriteNode != 0)
                    {
                        hadExactSlotLineage = true;
                        considerOrigin(callResultOrigin(functionIndex,
                            source.sourceWriteNode, epochStart, epochEnd, visited));
                    }
                });
                if (resultOrigin)
                {
                    callResultOriginCaches[functionIndex][nodeId] = resultOrigin;
                    return resultOrigin;
                }
                if (hadExactSlotLineage)
                {
                    callResultOriginCaches[functionIndex][nodeId] = std::nullopt;
                    return std::nullopt;
                }
            }
            forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                if (source.sourceWriteNode != 0)
                {
                    considerOrigin(callResultOrigin(
                        functionIndex, source.sourceWriteNode, epochStart, epochEnd, visited));
                }
            });
            callResultOriginCaches[functionIndex][nodeId] = resultOrigin;
            return resultOrigin;
        };

        struct Block
        {
            struct BranchCandidate
            {
                std::string condition;
                // successor -> [condition false observations, condition true observations]
                std::unordered_map<std::int64_t, std::array<std::size_t, 2>> successorVotes;
                std::uint64_t lastInstruction = 0;
            };

            std::int64_t vpc = 0;
            std::string opcode;
            std::vector<std::string> statements;
            std::unordered_set<std::string> statementSet;
            std::unordered_set<std::string> assignedRegisterKeys;
            std::unordered_map<std::string, std::size_t> registerStatementByKey;
            std::unordered_map<std::string, std::size_t> registerStatementQuality;
            std::unordered_set<std::string> exactCaptureCellRegisterKeys;
            std::unordered_set<std::string> parameterSetupRegisterKeys;
            std::unordered_map<std::string, std::size_t> transportArgumentByRegisterKey;
            std::unordered_map<std::string, std::unordered_map<std::size_t, std::size_t>>
                transportArgumentVotesByRegisterKey;
            std::unordered_map<std::string, std::unordered_map<std::size_t, std::size_t>>
                observedArgumentVotesByRegisterKey;
            std::unordered_map<std::string,
                std::unordered_set<ValueFingerprint, ValueFingerprintHash>>
                observedTransportValuesByRegisterKey;
            std::unordered_map<std::string, std::vector<std::string>>
                observedAssignmentValuesByRegisterKey;
            // destination -> {first-visit initializer, later-visit expression}
            std::unordered_map<std::string, std::pair<std::string, std::string>>
                recurrenceByRegisterKey;
            std::unordered_set<std::int64_t> successors;
            std::string condition;
            std::optional<std::int64_t> trueSuccessor;
            std::optional<std::int64_t> falseSuccessor;
            std::unordered_map<std::uint64_t, BranchCandidate> branchCandidates;
            std::string returnStatement;
            std::size_t observations = 0;
            bool parameterSetupBlock = false;
            bool returns = false;
        };
        std::vector<std::map<std::int64_t, Block>> blocksByFunction(functions.size());
        std::vector<std::unordered_set<std::int64_t>>
            observedVirtualProgramCounters(functions.size());
        struct UnexecutedClosureReference
        {
            ValueFingerprint identity;
            std::string name;
            std::size_t lexicalParent = 0;
            bool sharedParent = false;
        };
        std::vector<UnexecutedClosureReference> unexecutedClosures;
        std::unordered_map<ValueFingerprint, std::size_t, ValueFingerprintHash>
            unexecutedClosureByIdentity;
        std::size_t collapsedAnonymousTableFactories = 0;
        auto unexecutedClosureName = [&](const ValueFingerprint& identity,
                                         std::size_t parentFunctionIndex) {
            auto [known, inserted] = unexecutedClosureByIdentity.try_emplace(
                identity, unexecutedClosures.size());
            if (inserted)
            {
                UnexecutedClosureReference reference;
                reference.identity = identity;
                reference.name = "devirtualized_unexecuted_closure_" +
                    std::to_string(unexecutedClosures.size() + 1);
                reference.lexicalParent = parentFunctionIndex;
                unexecutedClosures.push_back(std::move(reference));
            }
            else if (unexecutedClosures[known->second].lexicalParent !=
                parentFunctionIndex)
            {
                unexecutedClosures[known->second].lexicalParent = 0;
                unexecutedClosures[known->second].sharedParent = true;
            }
            return unexecutedClosures[known->second].name;
        };
        std::uint64_t epochTableReadIdentityMatches = 0;
        std::uint64_t epochTableReadIntervalMatches = 0;
        std::uint64_t epochTableReadInternalRejects = 0;
        std::uint64_t epochTableReadReceiverRejects = 0;
        std::uint64_t epochTableReadMappings = 0;
        std::deque<std::string> epochTableReadDiagnostics;
        auto writeDependsOn = [&](std::uint32_t rootNode, std::uint32_t wantedNode) {
            if (rootNode == 0 || wantedNode == 0)
                return false;
            std::vector<std::uint32_t> pending{rootNode};
            std::unordered_set<std::uint32_t> visited;
            while (!pending.empty() && visited.size() < 512)
            {
                const std::uint32_t nodeId = pending.back();
                pending.pop_back();
                if (nodeId == wantedNode)
                    return true;
                if (nodeId == 0 || nodeId >= registerWriteNodes.size() ||
                    !visited.insert(nodeId).second)
                {
                    continue;
                }
                const RegisterWriteNode node = registerWriteNodes.get(nodeId);
                forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                    if (source.sourceWriteNode != 0)
                        pending.push_back(source.sourceWriteNode);
                });
            }
            return false;
        };
        std::unordered_map<std::uint32_t, std::optional<std::size_t>>
            vmVarargArgumentCaches;
        auto vmVarargArgument = [&](std::uint32_t rootNode)
            -> std::optional<std::size_t> {
            if (const auto cached = vmVarargArgumentCaches.find(rootNode);
                cached != vmVarargArgumentCaches.end())
            {
                return cached->second;
            }
            std::vector<std::uint32_t> pending{rootNode};
            std::unordered_set<std::uint32_t> visited;
            std::optional<std::size_t> argumentIndex;
            bool ambiguous = false;
            while (!pending.empty() && visited.size() < 256)
            {
                const std::uint32_t nodeId = pending.back();
                pending.pop_back();
                if (nodeId == 0 || nodeId >= registerWriteNodes.size() ||
                    !visited.insert(nodeId).second)
                {
                    continue;
                }
                const RegisterWriteNode node = registerWriteNodes.get(nodeId);
                if (node.kind == 11 && node.operationLocation != 0 &&
                    node.operationLocation < locations.size())
                {
                    const LocationKey& location = locations[node.operationLocation];
                    const std::string_view text = storedString(location.textId);
                    constexpr std::string_view prefix = "GETVARARGS[arg=";
                    if (text.starts_with(prefix))
                    {
                        const std::size_t close = text.find(']', prefix.size());
                        std::uint64_t parsedIndex = 0;
                        if (close != std::string_view::npos)
                        {
                            const auto parsed = std::from_chars(
                                text.data() + prefix.size(),
                                text.data() + close,
                                parsedIndex);
                            if (parsed.ec == std::errc{} &&
                                parsed.ptr == text.data() + close)
                            {
                                const std::size_t candidate =
                                    static_cast<std::size_t>(parsedIndex);
                                if (argumentIndex && *argumentIndex != candidate)
                                    ambiguous = true;
                                else
                                    argumentIndex = candidate;
                            }
                        }
                    }
                }
                // Follow only direct MOVE transport.  A TABLE_GET cannot be
                // treated as identity transport here: in a flattened VM it is
                // also how the callee slot's stale pre-CALL value re-enters the
                // host history, which previously mislabeled pairs(arg)'s first
                // result as arg.  Calls, table loads, math, concatenation, and
                // every other operation merely depend on a vararg; they are
                // not the vararg and terminate this search.
                if (node.kind != 3)
                    continue;
                forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                    if (source.sourceWriteNode != 0 &&
                        (source.flags & RegisterWriteSourceStructural) == 0)
                    {
                        pending.push_back(source.sourceWriteNode);
                    }
                });
            }
            if (ambiguous)
                argumentIndex.reset();
            vmVarargArgumentCaches[rootNode] = argumentIndex;
            return argumentIndex;
        };

        for (std::size_t functionIndex = 0; functionIndex < functions.size(); ++functionIndex)
        {
            VmFunction& function = functions[functionIndex];
            for (const InterpreterFrame& frame : function.frames)
            {
                const auto frameAccessesFound = accessIndicesByFrame.find(frame.frameSerial);
                if (frameAccessesFound == accessIndicesByFrame.end())
                    continue;
                const std::vector<std::uint32_t>& frameAccesses = frameAccessesFound->second;
                struct FetchOccurrence
                {
                    VmTableAccess access;
                    std::size_t position = 0;
                };
                std::vector<FetchOccurrence> fetches;
                for (std::size_t position = 0; position < frameAccesses.size(); ++position)
                {
                    const VmTableAccess access = vmTableAccesses.get(frameAccesses[position]);
                    if (access.tableIdentity == frame.instructionStream &&
                        access.kind == static_cast<std::uint8_t>(VmTableAccessKind::Read) &&
                        (frame.columnar
                            ? (access.valueIdentity.type == LUA_TNUMBER ||
                                access.valueIdentity.type == LUA_TINTEGER)
                            : access.valueIdentity.type == LUA_TTABLE) &&
                        access.keyIsInteger)
                    {
                        fetches.push_back({access, position});
                    }
                }
                if (fetches.size() < 2)
                    continue;
                if (!function.entryVpc)
                    function.entryVpc = fetches.front().access.integerKey;

                std::optional<std::int64_t> latestWrittenRegister;
                const auto observedVirtualCall = virtualCallByFrame.find(frame.frameSerial);
                const AutonomousLuaCallEvent* virtualCall =
                    observedVirtualCall == virtualCallByFrame.end()
                    ? nullptr
                    : observedVirtualCall->second;
                const RecoveredClosureSite* closureSite = nullptr;
                if (virtualCall && virtualCall->calleeWriteNode != 0)
                {
                    const ValueFingerprint calleeIdentity =
                        autonomousNodeIdentity(virtualCall->calleeWriteNode);
                    if (const auto site = recoveredClosureSites.find(calleeIdentity);
                        site != recoveredClosureSites.end() &&
                        site->second.targetFunctionIndex == functionIndex)
                    {
                        closureSite = &site->second;
                    }
                }
                if (!closureSite)
                {
                    for (const auto& [identity, site] : recoveredClosureSites)
                    {
                        (void)identity;
                        if (site.targetFunctionIndex != functionIndex)
                            continue;
                        if (closureSite)
                        {
                            closureSite = nullptr;
                            break;
                        }
                        closureSite = &site;
                    }
                }
                // Identity equality is not sufficient for mutable scalar
                // captures: an unrelated literal can equal the current cell
                // value.  Remember concrete guest registers already proven to
                // hold each capture slot so derived writes can be validated by
                // dataflow instead of by value alone.
                std::unordered_map<std::string, std::string>
                    liveCaptureSlotByRegister;
                for (std::size_t occurrence = 0; occurrence < fetches.size(); ++occurrence)
                {
                    const VmTableAccess& fetch = fetches[occurrence].access;
                    const std::uint64_t endInstruction = occurrence + 1 < fetches.size()
                        ? fetches[occurrence + 1].access.instruction - 1
                        : std::numeric_limits<std::uint64_t>::max();
                    observedVirtualProgramCounters[functionIndex].insert(
                        fetch.integerKey);
                    Block& block = blocksByFunction[functionIndex][fetch.integerKey];
                    block.vpc = fetch.integerKey;
                    if (frame.columnar && block.opcode.empty())
                    {
                        block.opcode = literalFromIdentity(
                            fetch.valueIdentity, storedString(fetch.valueTextId));
                    }
                    const bool firstObservation = block.observations++ == 0;
                    if (occurrence + 1 < fetches.size() &&
                        fetches[occurrence + 1].access.integerKey != fetch.integerKey)
                    {
                        block.successors.insert(fetches[occurrence + 1].access.integerKey);
                    }

                    auto appendStatement = [&](std::string statement) {
                        if (!statement.empty() && block.statementSet.insert(statement).second)
                            block.statements.push_back(std::move(statement));
                    };
                    std::optional<std::int64_t> epochHighestWrittenRegister;
                    std::unordered_set<std::size_t> epochTransportArguments;
                    std::unordered_set<std::size_t> epochObservedArguments;
                    std::unordered_map<const void*, std::size_t> callGroups;
                    std::unordered_map<std::string, std::size_t>
                        packedCallResultCounts;
                    std::unordered_map<std::uint32_t,
                        std::optional<CallResultRef>> epochCallResultCache;
                    auto epochCallResult = [&](std::uint32_t nodeId,
                                               const ValueFingerprint* observedIdentity)
                        -> std::optional<CallResultRef> {
                        if (const auto cached = epochCallResultCache.find(nodeId);
                            cached != epochCallResultCache.end())
                        {
                            return cached->second;
                        }
                        std::unordered_set<std::uint32_t> ancestry;
                        if (const auto origin = callResultOrigin(
                                functionIndex, nodeId, fetch.instruction,
                                endInstruction, ancestry))
                        {
                            epochCallResultCache[nodeId] = origin;
                            return origin;
                        }
                        if (nodeId == 0 || nodeId >= registerWriteNodes.size())
                        {
                            epochCallResultCache[nodeId] = std::nullopt;
                            return std::nullopt;
                        }
                        const ValueFingerprint targetIdentity =
                            observedIdentity && observedIdentity->type >= 0
                            ? *observedIdentity
                            : autonomousNodeIdentity(nodeId);
                        if (targetIdentity.type == LUA_TNIL)
                        {
                            epochCallResultCache[nodeId] = std::nullopt;
                            return std::nullopt;
                        }
                        const std::uint64_t valueInstruction =
                            registerWriteNodes.get(nodeId).instruction;
                        std::optional<CallResultRef> candidate;
                        bool ambiguous = false;
                        auto consider = [&](CallResultRef result) {
                            if (!candidate)
                            {
                                candidate = result;
                                return;
                            }
                            if (candidate->groupKey() != result.groupKey() ||
                                candidate->index != result.index)
                            {
                                ambiguous = true;
                            }
                        };
                        auto considerResults = [&](const auto& call) {
                            if (call.instruction < fetch.instruction ||
                                call.instruction > endInstruction ||
                                call.instruction > valueInstruction)
                            {
                                return;
                            }
                            for (std::size_t resultIndex = 0;
                                 resultIndex < call.resultWriteNodes.size();
                                 ++resultIndex)
                            {
                                const std::uint32_t resultNode =
                                    call.resultWriteNodes[resultIndex];
                                if (resultNode == 0 ||
                                    resultNode >= registerWriteNodes.size() ||
                                    autonomousNodeIdentity(resultNode) != targetIdentity)
                                {
                                    continue;
                                }
                                if constexpr (std::is_same_v<
                                        std::remove_cvref_t<decltype(call)>,
                                        AutonomousLuaCallEvent>)
                                {
                                    consider(CallResultRef{
                                        nullptr, &call, resultIndex});
                                }
                                else
                                {
                                    consider(CallResultRef{
                                        &call, nullptr, resultIndex});
                                }
                            }
                        };
                        if (const auto triggers = triggersByFrame.find(frame.frameSerial);
                            triggers != triggersByFrame.end())
                        {
                            for (const AutonomousTrigger* trigger : triggers->second)
                                considerResults(*trigger);
                        }
                        if (const auto calls = luaCallsByFrame.find(frame.frameSerial);
                            calls != luaCallsByFrame.end())
                        {
                            for (const AutonomousLuaCallEvent* call : calls->second)
                                considerResults(*call);
                        }
                        if (ambiguous)
                            candidate.reset();
                        epochCallResultCache[nodeId] = candidate;
                        return candidate;
                    };
                    auto renderEpochNode = [&](std::uint32_t nodeId,
                                               const ValueFingerprint* observedIdentity = nullptr) {
                        if (const auto origin = epochCallResult(
                                nodeId, observedIdentity))
                        {
                            std::size_t resultIndex = origin->index;
                            const ValueFingerprint targetIdentity = autonomousNodeIdentity(nodeId);
                            std::optional<std::size_t> identityIndex;
                            bool identityAmbiguous = false;
                            const std::vector<std::uint32_t>& originResults =
                                origin->resultWriteNodes();
                            if (targetIdentity.type >= 0)
                            {
                                for (std::size_t candidateIndex = 0;
                                     candidateIndex < originResults.size();
                                     ++candidateIndex)
                                {
                                    const std::uint32_t candidateNode =
                                        originResults[candidateIndex];
                                    if (candidateNode == 0 ||
                                        candidateNode >= registerWriteNodes.size() ||
                                        autonomousNodeIdentity(candidateNode) != targetIdentity)
                                    {
                                        continue;
                                    }
                                    if (identityIndex)
                                        identityAmbiguous = true;
                                    else
                                        identityIndex = candidateIndex;
                                }
                            }
                            if (identityIndex && !identityAmbiguous)
                                resultIndex = *identityIndex;
                            std::unordered_set<std::uint32_t> renderedNodes;
                            const std::string rendered = renderNode(
                                functionIndex, nodeId, renderedNodes);
                            if (rendered.starts_with("select("))
                            {
                                const std::size_t comma = rendered.find(',');
                                std::uint64_t selected = 0;
                                if (comma != std::string::npos)
                                {
                                    const auto parsed = std::from_chars(
                                        rendered.data() + 7, rendered.data() + comma, selected);
                                    if (parsed.ec == std::errc{} && selected != 0)
                                        resultIndex = static_cast<std::size_t>(selected - 1);
                                }
                            }
                            auto [group, inserted] = callGroups.try_emplace(
                                origin->groupKey(), callGroups.size() + 1);
                            const std::string name = "vm_results_" +
                                std::to_string(group->second);
                            packedCallResultCounts[name] =
                                origin->resultWriteNodes().size();
                            if (inserted)
                            {
                                std::unordered_set<std::uint32_t> activeNodes;
                                appendStatement("local " + name + " = table.pack(" +
                                    renderObservedCall(functionIndex, *origin, activeNodes) + ")");
                            }
                            return name + "[" + std::to_string(resultIndex + 1) + "]";
                        }
                        std::unordered_set<std::uint32_t> activeNodes;
                        return renderNode(functionIndex, nodeId, activeNodes);
                    };

                    const std::size_t endAccessPosition = occurrence + 1 < fetches.size()
                        ? fetches[occurrence + 1].position
                        : frameAccesses.size();
                    for (std::size_t accessPosition = fetches[occurrence].position;
                         accessPosition < endAccessPosition;
                         ++accessPosition)
                    {
                        const VmTableAccess access = vmTableAccesses.get(
                            frameAccesses[accessPosition]);
                        if (access.tableIdentity == fetch.valueIdentity && access.keyIsInteger &&
                            access.integerKey == 1 &&
                            access.kind == static_cast<std::uint8_t>(VmTableAccessKind::Read) &&
                            block.opcode.empty())
                        {
                            block.opcode = std::string(storedString(access.valueTextId));
                        }
                        if (access.kind != static_cast<std::uint8_t>(VmTableAccessKind::Write))
                            continue;
                        std::unordered_set<std::uint32_t> activeNodes;
                        if (function.registerBanks.contains(access.tableIdentity))
                        {
                            if (access.keyIsInteger &&
                                (!epochHighestWrittenRegister ||
                                    access.integerKey > *epochHighestWrittenRegister))
                            {
                                epochHighestWrittenRegister = access.integerKey;
                            }
                            const std::string registerKey = accessKeyExpression(access);
                            const bool firstDestination =
                                block.assignedRegisterKeys.insert(registerKey).second;
                            bool parameterSetup = false;
                            const std::int64_t positionalArgumentIndex =
                                access.keyIsInteger
                                ? (function.columnar
                                    ? access.integerKey - 1
                                    : access.integerKey)
                                : -1;
                            const bool positionalParameter =
                                positionalArgumentIndex >= 0 &&
                                static_cast<std::size_t>(positionalArgumentIndex) <
                                    maximumArgumentsByFunction[functionIndex];
                            const bool valueHasVregOrigin = nodeHasVregOrigin(
                                functionIndex, access.valueWriteNode);
                            const auto recoveredClosure =
                                recoveredFunctionByClosure.find(access.valueIdentity);
                            const bool valueIsRecoveredClosure = recoveredClosure !=
                                recoveredFunctionByClosure.end();
                            const auto recoveredClosureSite = valueIsRecoveredClosure
                                ? recoveredClosureSites.find(access.valueIdentity)
                                : recoveredClosureSites.end();
                            const bool valueCreatesRecoveredClosure =
                                recoveredClosureSite != recoveredClosureSites.end() &&
                                recoveredClosureSite->second.parentFrameSerial ==
                                    frame.frameSerial &&
                                recoveredClosureSite->second.instruction == access.instruction;
                            const bool valueHasCallResultOrigin =
                                epochCallResult(access.valueWriteNode,
                                    &access.valueIdentity).has_value();
                            std::string priorLiveClosureValue;
                            if (valueIsRecoveredClosure &&
                                !valueCreatesRecoveredClosure &&
                                !valueHasCallResultOrigin &&
                                access.instruction != 0)
                            {
                                priorLiveClosureValue =
                                    liveVregExpressionForIdentity(
                                        functionIndex, frame.frameSerial,
                                        access.instruction - 1,
                                        access.valueIdentity);
                                if (priorLiveClosureValue ==
                                    "registers[" + registerKey + "]")
                                {
                                    priorLiveClosureValue.clear();
                                }
                            }
                            bool valueHasLiveTableReceiver = false;
                            if (const auto read = tableReadByWriteNode.find(
                                    access.valueWriteNode);
                                read != tableReadByWriteNode.end() &&
                                !functions[functionIndex].instructionRecords.contains(
                                    read->second.tableIdentity) &&
                                read->second.tableIdentity != function.instructionStream)
                            {
                                valueHasLiveTableReceiver = !liveVregExpression(
                                    functionIndex, read->second.frameSerial,
                                    read->second.instruction,
                                    read->second.receiverWriteNode).empty();
                            }
                            const CaptureSlotEvidence* capturedSlotEvidence = nullptr;
                            std::string capturedValue;
                            if (closureSite &&
                                closureCaptureEvidence[functionIndex] >= 2 &&
                                !valueHasCallResultOrigin &&
                                !valueIsRecoveredClosure)
                            {
                                const std::string siteKey = captureSiteKey(
                                    fetch.integerKey, registerKey);
                                if (const auto capture =
                                        captureSlotsByVirtualSite[functionIndex].find(siteKey);
                                    capture != captureSlotsByVirtualSite[functionIndex].end())
                                {
                                    capturedSlotEvidence = &capture->second;
                                    if (!valueHasVregOrigin &&
                                        capture->second.directParentSeed)
                                    {
                                        capturedValue = "vm_captures[" +
                                            capture->second.registerKey + "]";
                                    }
                                }
                                else if (const auto identityCapture =
                                             captureSlotsByIdentity[functionIndex].find(
                                                 access.valueIdentity);
                                         identityCapture !=
                                             captureSlotsByIdentity[functionIndex].end())
                                {
                                    capturedSlotEvidence = &identityCapture->second;
                                    if (!valueHasVregOrigin &&
                                        identityCapture->second.directParentSeed)
                                    {
                                        capturedValue = "vm_captures[" +
                                            identityCapture->second.registerKey + "]";
                                    }
                                }
                            }
                            std::string epochTableReadValue;
                            std::uint64_t epochTableReadInstruction = 0;
                            bool epochTableReadAmbiguous = false;
                            bool epochTableReadHasLineage = false;
                            std::unordered_set<std::string>
                                epochTableReadFallbackExpressions;
                            std::size_t localIntervalMatches = 0;
                            std::size_t localApplicationMatches = 0;
                            std::size_t localReceiverRejects = 0;
                            std::optional<VmTableAccess> nearestIdentityTableRead;
                            std::optional<VmTableAccess> lastIntervalTableRead;
                            std::optional<VmTableAccess> lastRejectedTableRead;
                            if (const auto candidates = payloadTableReadsByValue.find(
                                    access.valueIdentity);
                                candidates != payloadTableReadsByValue.end())
                            {
                                epochTableReadIdentityMatches += candidates->second.size();
                                constexpr std::uint64_t reorderedReadWindow = 64;
                                std::uint64_t applicationReadStart = fetch.instruction >
                                    reorderedReadWindow
                                    ? fetch.instruction - reorderedReadWindow
                                    : 0;
                                if (occurrence != 0)
                                {
                                    applicationReadStart = std::max(
                                        applicationReadStart,
                                        fetches[occurrence - 1].access.instruction + 1);
                                }
                                auto candidateIterator = std::lower_bound(
                                    candidates->second.begin(), candidates->second.end(),
                                    applicationReadStart,
                                    [&](std::uint32_t candidateIndex,
                                        std::uint64_t wantedInstruction) {
                                        return vmTableAccesses.get(candidateIndex).instruction <
                                            wantedInstruction;
                                    });
                                const std::uint64_t epochUpper =
                                    std::min(endInstruction, access.instruction);
                                std::uint64_t nearestDistance =
                                    std::numeric_limits<std::uint64_t>::max();
                                auto considerNearest = [&](std::uint32_t candidateIndex) {
                                    const VmTableAccess candidate =
                                        vmTableAccesses.get(candidateIndex);
                                    const std::uint64_t distance =
                                        candidate.instruction < fetch.instruction
                                        ? fetch.instruction - candidate.instruction
                                        : candidate.instruction > epochUpper
                                            ? candidate.instruction - epochUpper
                                            : 0;
                                    if (distance < nearestDistance)
                                    {
                                        nearestDistance = distance;
                                        nearestIdentityTableRead = candidate;
                                    }
                                };
                                if (candidateIterator != candidates->second.end())
                                    considerNearest(*candidateIterator);
                                if (candidateIterator != candidates->second.begin())
                                    considerNearest(*std::prev(candidateIterator));
                                for (; candidateIterator != candidates->second.end();
                                     ++candidateIterator)
                                {
                                    const VmTableAccess candidate =
                                        vmTableAccesses.get(*candidateIterator);
                                    if (candidate.instruction > access.instruction ||
                                        candidate.instruction > endInstruction)
                                    {
                                        break;
                                    }
                                    ++epochTableReadIntervalMatches;
                                    ++localIntervalMatches;
                                    lastIntervalTableRead = candidate;
                                    // A runtime table can also appear in an
                                    // instruction record as an operand.  That
                                    // does not make the table VM metadata.  In
                                    // particular, GETTABLE's source table is
                                    // commonly embedded in the decoded record
                                    // after being loaded from a vreg.  Reject
                                    // only the actual VM storage identities;
                                    // the live-vreg proof below decides whether
                                    // every other table is application state.
                                    if (function.registerBanks.contains(
                                            candidate.tableIdentity) ||
                                        candidate.tableIdentity == function.instructionStream)
                                    {
                                        ++epochTableReadInternalRejects;
                                        continue;
                                    }
                                    ++localApplicationMatches;
                                    std::string receiver = liveVregExpression(
                                        functionIndex, frame.frameSerial,
                                        candidate.instruction,
                                        candidate.receiverWriteNode);
                                    if (receiver.empty())
                                    {
                                        receiver = liveVregExpressionForIdentity(
                                            functionIndex, frame.frameSerial,
                                            candidate.instruction,
                                            candidate.tableIdentity);
                                    }
                                    if (receiver.empty())
                                    {
                                        ++epochTableReadReceiverRejects;
                                        ++localReceiverRejects;
                                        lastRejectedTableRead = candidate;
                                        continue;
                                    }
                                    std::string keyExpression =
                                        accessKeyExpression(candidate);
                                    if (candidate.keyWriteNode != 0)
                                    {
                                        std::string liveKey = liveVregExpression(
                                            functionIndex, frame.frameSerial,
                                            candidate.instruction,
                                            candidate.keyWriteNode);
                                        if (liveKey.empty())
                                            liveKey = renderEpochNode(
                                                candidate.keyWriteNode);
                                        if (!liveKey.empty() && liveKey != "nil")
                                            keyExpression = std::move(liveKey);
                                    }
                                    const std::string expression =
                                        callable(std::move(receiver)) + "[" +
                                        keyExpression + "]";
                                    const bool exactLineage =
                                        candidate.valueWriteNode != 0 &&
                                        writeDependsOn(access.valueWriteNode,
                                            candidate.valueWriteNode);
                                    if (!exactLineage && epochTableReadHasLineage)
                                        continue;
                                    if (exactLineage && !epochTableReadHasLineage)
                                    {
                                        epochTableReadHasLineage = true;
                                        epochTableReadInstruction = 0;
                                        epochTableReadValue.clear();
                                        epochTableReadAmbiguous = false;
                                    }
                                    if (!exactLineage)
                                    {
                                        epochTableReadFallbackExpressions.insert(
                                            expression);
                                    }
                                    if (candidate.instruction >
                                        epochTableReadInstruction)
                                    {
                                        epochTableReadInstruction = candidate.instruction;
                                        epochTableReadValue = expression;
                                        epochTableReadAmbiguous = false;
                                    }
                                    else if (candidate.instruction ==
                                            epochTableReadInstruction &&
                                        !epochTableReadValue.empty() &&
                                        epochTableReadValue != expression)
                                    {
                                        epochTableReadAmbiguous = true;
                                    }
                                }
                            }
                            if (!epochTableReadHasLineage &&
                                epochTableReadFallbackExpressions.size() > 1)
                            {
                                epochTableReadAmbiguous = true;
                            }
                            if (epochTableReadAmbiguous)
                                epochTableReadValue.clear();
                            if (!epochTableReadValue.empty())
                            {
                                ++epochTableReadMappings;
                            }
                            else if (lastIntervalTableRead || nearestIdentityTableRead)
                            {
                                const VmTableAccess& diagnosticRead =
                                    lastRejectedTableRead
                                    ? *lastRejectedTableRead
                                    : lastIntervalTableRead
                                        ? *lastIntervalTableRead
                                        : *nearestIdentityTableRead;
                                std::ostringstream diagnostic;
                                diagnostic << "function=" << (functionIndex + 1)
                                           << " vpc=" << fetch.integerKey
                                           << " register=" << registerKey
                                           << " value=" << fingerprintText(access.valueIdentity)
                                           << " epoch=" << fetch.instruction << '-'
                                           << std::min(endInstruction, access.instruction)
                                           << " interval_candidates=" << localIntervalMatches
                                           << " application_candidates=" << localApplicationMatches
                                           << " receiver_rejects=" << localReceiverRejects
                                           << " candidate_frame=" <<
                                                diagnosticRead.frameSerial
                                           << " candidate_instruction=" <<
                                                diagnosticRead.instruction
                                           << " candidate_table=" <<
                                                fingerprintText(diagnosticRead.tableIdentity)
                                           << " candidate_key=" <<
                                                accessKeyExpression(diagnosticRead);
                                if (epochTableReadDiagnostics.size() == 32)
                                    epochTableReadDiagnostics.pop_front();
                                epochTableReadDiagnostics.push_back(diagnostic.str());
                            }
                            if (virtualCall && access.keyIsInteger &&
                                !valueHasCallResultOrigin &&
                                !valueIsRecoveredClosure)
                            {
                                const std::int64_t rawArgumentIndex =
                                    positionalArgumentIndex;
                                if (rawArgumentIndex >= 0 &&
                                    static_cast<std::size_t>(rawArgumentIndex) <
                                        virtualCall->arguments.size() &&
                                    !valueHasVregOrigin)
                                {
                                    const AutonomousOperand& argument =
                                        virtualCall->arguments[
                                            static_cast<std::size_t>(rawArgumentIndex)];
                                    parameterSetup = argument.writeNode != 0 &&
                                        (writeDependsOn(
                                             access.valueWriteNode,
                                             argument.writeNode) ||
                                            autonomousNodeIdentity(argument.writeNode) ==
                                                access.valueIdentity);
                                }
                            }
                            if (parameterSetup)
                                block.parameterSetupBlock = true;
                            if (parameterSetup ||
                                (block.parameterSetupBlock && positionalParameter))
                            {
                                block.parameterSetupRegisterKeys.insert(registerKey);
                                ++result.virtualRegisterWrites;
                                continue;
                            }
                            if (block.parameterSetupRegisterKeys.contains(registerKey))
                            {
                                ++result.virtualRegisterWrites;
                                continue;
                            }
                            if (virtualCall && !valueHasVregOrigin &&
                                !valueHasCallResultOrigin &&
                                !valueIsRecoveredClosure)
                            {
                                block.observedTransportValuesByRegisterKey[registerKey]
                                    .insert(access.valueIdentity);
                                std::vector<std::size_t> identityMatches;
                                for (std::size_t candidate = 0;
                                     candidate < virtualCall->arguments.size();
                                     ++candidate)
                                {
                                    const std::uint32_t argumentNode =
                                        virtualCall->arguments[candidate].writeNode;
                                    if (argumentNode != 0 &&
                                        autonomousNodeIdentity(argumentNode) ==
                                            access.valueIdentity)
                                    {
                                        identityMatches.push_back(candidate);
                                    }
                                }
                                std::optional<std::size_t> observedArgument;
                                for (std::size_t candidate : identityMatches)
                                {
                                    if (!epochObservedArguments.contains(candidate))
                                    {
                                        observedArgument = candidate;
                                        break;
                                    }
                                }
                                if (!observedArgument && identityMatches.size() == 1)
                                    observedArgument = identityMatches.front();
                                if (observedArgument)
                                {
                                    ++block.observedArgumentVotesByRegisterKey[registerKey]
                                        [*observedArgument];
                                    epochObservedArguments.insert(*observedArgument);
                                }
                            }
                            std::optional<std::size_t> transportArgument;
                            bool transportMappingChanged = false;
                            if (!valueIsRecoveredClosure)
                            {
                                if (const std::optional<std::size_t> explicitVararg =
                                    vmVarargArgument(access.valueWriteNode);
                                    explicitVararg && *explicitVararg <
                                        maximumArgumentsByFunction[functionIndex])
                                {
                                    const auto known = block
                                        .transportArgumentByRegisterKey.find(registerKey);
                                    transportMappingChanged =
                                        known == block.transportArgumentByRegisterKey.end() ||
                                        known->second != *explicitVararg;
                                    block.transportArgumentByRegisterKey[registerKey] =
                                        *explicitVararg;
                                    transportArgument = *explicitVararg;
                                    epochTransportArguments.insert(*explicitVararg);
                                }
                            }
                            // Provenance is not identity: pairs(argument), a
                            // format/math result, and a table lookup all depend
                            // on the argument but must not be rewritten to the
                            // argument itself.  Only the explicit GETVARARGS
                            // marker above is accepted immediately.  Untagged
                            // transports are resolved after all invocations by
                            // the contiguous multi-register evidence pass.
                            if (!transportArgument)
                            {
                                if (const auto known = block
                                        .transportArgumentByRegisterKey.find(registerKey);
                                    known != block.transportArgumentByRegisterKey.end())
                                {
                                    transportArgument = known->second;
                                }
                            }
                            std::string assignedValue;
                            if (valueIsRecoveredClosure &&
                                valueCreatesRecoveredClosure)
                            {
                                assignedValue = functions[recoveredClosure->second].name;
                                assignedValue = "vm_make_closure(" +
                                    std::to_string(recoveredClosure->second + 1) +
                                    ", " + assignedValue +
                                    ", registers, vm_shared_cells, " +
                                    luraphCaptureCellSources(access.valueIdentity) +
                                    ")";
                                usesClosureFactory = true;
                                functionUsesClosureContext[recoveredClosure->second] = true;
                            }
                            else if (!capturedValue.empty())
                            {
                                assignedValue = std::move(capturedValue);
                                functionUsesClosureContext[functionIndex] = true;
                            }
                            else if (!epochTableReadValue.empty() &&
                                !valueHasCallResultOrigin)
                            {
                                assignedValue = std::move(epochTableReadValue);
                            }
                            else if (!priorLiveClosureValue.empty() &&
                                !valueHasLiveTableReceiver)
                            {
                                assignedValue = std::move(priorLiveClosureValue);
                            }
                            else if (valueIsRecoveredClosure &&
                                !valueHasLiveTableReceiver &&
                                !valueHasVregOrigin &&
                                !valueHasCallResultOrigin)
                            {
                                assignedValue = functions[recoveredClosure->second].name;
                            }
                            else if (transportArgument)
                            {
                                assignedValue = "arguments[" +
                                    std::to_string(*transportArgument + 1) + "]";
                            }
                            else
                            {
                                assignedValue = renderEpochNode(
                                    access.valueWriteNode, &access.valueIdentity);
                            }
                            bool writesMutableCapture = false;
                            std::string captureExpression;
                            if (capturedSlotEvidence)
                            {
                                captureExpression = "vm_captures[" +
                                    capturedSlotEvidence->registerKey + "]";
                                const bool plainRegisterTransport =
                                    assignedValue.starts_with("registers[") &&
                                    assignedValue.ends_with(']') &&
                                    assignedValue.find_first_of(
                                        " ()+-*/%^#,.\"'",
                                        std::string_view{"registers["}.size()) ==
                                        std::string::npos;
                                bool derivesFromCapture = false;
                                for (const auto& [sourceRegister, captureSlot] :
                                     liveCaptureSlotByRegister)
                                {
                                    if (captureSlot != capturedSlotEvidence->registerKey)
                                        continue;
                                    const std::string sourceExpression =
                                        "registers[" + sourceRegister + "]";
                                    if (assignedValue.find(sourceExpression) !=
                                        std::string::npos)
                                    {
                                        derivesFromCapture = true;
                                        break;
                                    }
                                }
                                if (assignedValue == captureExpression ||
                                    plainRegisterTransport ||
                                    (!valueHasVregOrigin && !derivesFromCapture))
                                {
                                    assignedValue = captureExpression;
                                    functionUsesClosureContext[functionIndex] = true;
                                }
                                else if (capturedSlotEvidence->mutableValue &&
                                    derivesFromCapture)
                                {
                                    writesMutableCapture = true;
                                }
                            }
                            bool anonymousFactoryCall =
                                assignedValue.find("(function(...) end)(") !=
                                std::string::npos;
                            if (!anonymousFactoryCall &&
                                assignedValue.starts_with("vm_results_") &&
                                assignedValue.ends_with("[1]"))
                            {
                                const std::size_t resultIndexOpen =
                                    assignedValue.rfind('[');
                                const std::string resultName = assignedValue.substr(
                                    0, resultIndexOpen);
                                const auto resultCount =
                                    packedCallResultCounts.find(resultName);
                                if (resultCount != packedCallResultCounts.end() &&
                                    resultCount->second == 1)
                                {
                                    const std::string declarationPrefix =
                                        "local " + resultName + " = table.pack(";
                                    for (std::string& statement : block.statements)
                                    {
                                        if (!statement.starts_with(declarationPrefix) ||
                                            statement.find("(function(...) end)(") ==
                                                std::string::npos)
                                        {
                                            continue;
                                        }
                                        block.statementSet.erase(statement);
                                        statement.clear();
                                        anonymousFactoryCall = true;
                                    }
                                }
                            }
                            if (anonymousFactoryCall &&
                                access.valueIdentity.type == LUA_TTABLE)
                            {
                                assignedValue = "{}";
                                ++collapsedAnonymousTableFactories;
                            }
                            else if (anonymousFactoryCall &&
                                access.valueIdentity.type == LUA_TFUNCTION &&
                                !valueIsRecoveredClosure &&
                                nativePathForIdentity(access.valueIdentity).empty())
                            {
                                assignedValue = unexecutedClosureName(
                                    access.valueIdentity, functionIndex);
                            }
                            auto& observedAssignmentValues =
                                block.observedAssignmentValuesByRegisterKey[registerKey];
                            if (std::find(observedAssignmentValues.begin(),
                                    observedAssignmentValues.end(), assignedValue) ==
                                observedAssignmentValues.end())
                            {
                                for (const std::string& previous :
                                     observedAssignmentValues)
                                {
                                    const std::string prefix = "(" + previous + " + ";
                                    if (!assignedValue.starts_with(prefix) ||
                                        !assignedValue.ends_with(')'))
                                    {
                                        continue;
                                    }
                                    const std::string delta = assignedValue.substr(
                                        prefix.size(),
                                        assignedValue.size() - prefix.size() - 1);
                                    if (delta.empty())
                                        continue;
                                    block.recurrenceByRegisterKey.try_emplace(
                                        registerKey,
                                        previous,
                                        "(registers[" + registerKey + "] + " +
                                            delta + ")");
                                    break;
                                }
                                if (observedAssignmentValues.size() < 16)
                                    observedAssignmentValues.push_back(assignedValue);
                            }
                            const std::string assignment = "registers[" + registerKey +
                                "] = " + assignedValue;
                            auto assignmentQuality = [](std::string_view statement) {
                                std::size_t dependencies = 0;
                                const std::size_t separator = statement.find(" = ");
                                const std::size_t expressionStart = separator ==
                                    std::string_view::npos ? 0 : separator + 3;
                                for (std::string_view marker : {
                                         std::string_view{"registers["},
                                         std::string_view{"arguments["},
                                         std::string_view{"vm_captures["}})
                                {
                                    std::size_t position = expressionStart;
                                    while ((position = statement.find(marker, position)) !=
                                        std::string_view::npos)
                                    {
                                        ++dependencies;
                                        position += marker.size();
                                    }
                                }
                                return dependencies;
                            };
                            const std::size_t quality = assignmentQuality(assignment);
                            if (firstObservation || firstDestination)
                            {
                                const std::size_t statementIndex = block.statements.size();
                                appendStatement(assignment);
                                if (block.statements.size() != statementIndex)
                                {
                                    block.registerStatementByKey[registerKey] = statementIndex;
                                    block.registerStatementQuality[registerKey] = quality;
                                }
                            }
                            else if (const auto existing =
                                         block.registerStatementByKey.find(registerKey);
                                     existing != block.registerStatementByKey.end())
                            {
                                std::string& old = block.statements[existing->second];
                                const std::string selfAssignment = "registers[" +
                                    registerKey + "] = registers[" + registerKey + "]";
                                const std::size_t oldQuality =
                                    block.registerStatementQuality[registerKey];
                                const bool replace = transportMappingChanged ||
                                    (old == selfAssignment && assignment != selfAssignment) ||
                                    (quality != 0 &&
                                        (oldQuality == 0 || quality < oldQuality));
                                if (replace)
                                {
                                    block.statementSet.erase(old);
                                    if (block.statementSet.insert(assignment).second)
                                    {
                                        old = assignment;
                                        block.registerStatementQuality[registerKey] = quality;
                                    }
                                    else
                                    {
                                        block.statementSet.insert(old);
                                    }
                                }
                            }
                            if (capturedSlotEvidence &&
                                (assignedValue == captureExpression ||
                                    writesMutableCapture))
                            {
                                liveCaptureSlotByRegister[registerKey] =
                                    capturedSlotEvidence->registerKey;
                            }
                            else
                            {
                                liveCaptureSlotByRegister.erase(registerKey);
                            }
                            if (writesMutableCapture)
                            {
                                appendStatement(captureExpression +
                                    " = registers[" + registerKey + "]");
                                functionUsesClosureContext[functionIndex] = true;
                            }
                            ++result.virtualRegisterWrites;
                        }
                        else
                        {
                            activeNodes.clear();
                            if (!dependsOnVreg(
                                    functionIndex, access.receiverWriteNode, activeNodes))
                                continue;
                            activeNodes.clear();
                            const std::string receiver = renderNode(
                                functionIndex, access.receiverWriteNode, activeNodes);
                            std::string storedValue;
                            if (recoveredFunctionByClosure.contains(
                                    access.valueIdentity))
                            {
                                storedValue = liveVregExpressionForIdentity(
                                    functionIndex, frame.frameSerial,
                                    access.instruction,
                                    access.valueIdentity);
                            }
                            if (storedValue.empty())
                                storedValue = renderEpochNode(access.valueWriteNode);
                            std::string keyExpression = accessKeyExpression(access);
                            if (access.keyWriteNode != 0)
                            {
                                const std::string renderedKey =
                                    renderEpochNode(access.keyWriteNode);
                                if (!renderedKey.empty() && renderedKey != "nil")
                                    keyExpression = renderedKey;
                            }
                            activeNodes.clear();
                            const bool registerReceiver =
                                receiver.starts_with("registers[") && receiver.ends_with(']');
                            if (registerReceiver)
                            {
                                const std::string registerKey = receiver.substr(
                                    std::string_view{"registers["}.size(),
                                    receiver.size() - std::string_view{"registers["}.size() - 1);
                                appendStatement("do local vm_table = " + receiver +
                                    "; if type(vm_table) ~= \"table\" then vm_table = {}; registers[" +
                                    registerKey + "] = vm_table end; vm_table[" +
                                    keyExpression + "] = " +
                                    storedValue + " end");
                            }
                            else
                            {
                                appendStatement("do local vm_table = " + receiver +
                                    "; vm_table[" + keyExpression + "] = " +
                                    storedValue + " end");
                            }
                        }
                    }

                    if (const auto exactCapture =
                            luraphCaptureCellOperations[functionIndex].find(
                                fetch.integerKey);
                        exactCapture !=
                            luraphCaptureCellOperations[functionIndex].end())
                    {
                        const LuraphCaptureCellOperation& operation =
                            exactCapture->second;
                        functionUsesParentCaptureCells[functionIndex] = true;
                        const std::string registerKey =
                            std::to_string(operation.registerIndex);
                        const std::string cellExpression =
                            "vm_parent_cells[" +
                            std::to_string(operation.cellIndex) + "].value";
                        if (operation.kind ==
                            LuraphCaptureCellOperationKind::Load)
                        {
                            const std::string assignment = "registers[" +
                                registerKey + "] = " + cellExpression;
                            std::size_t statementIndex = block.statements.size();
                            if (const auto existing =
                                    block.registerStatementByKey.find(registerKey);
                                existing != block.registerStatementByKey.end() &&
                                existing->second < block.statements.size())
                            {
                                statementIndex = existing->second;
                                block.statementSet.erase(
                                    block.statements[statementIndex]);
                                block.statements[statementIndex] = assignment;
                                block.statementSet.insert(assignment);
                            }
                            else
                            {
                                const auto duplicate = std::find(
                                    block.statements.begin(),
                                    block.statements.end(), assignment);
                                if (duplicate != block.statements.end())
                                {
                                    statementIndex = static_cast<std::size_t>(
                                        duplicate - block.statements.begin());
                                }
                                else
                                {
                                    block.statements.push_back(assignment);
                                    block.statementSet.insert(assignment);
                                }
                                block.registerStatementByKey[registerKey] =
                                    statementIndex;
                            }
                            block.registerStatementQuality[registerKey] = 1;
                            block.assignedRegisterKeys.insert(registerKey);
                            block.exactCaptureCellRegisterKeys.insert(registerKey);
                        }
                        else
                        {
                            appendStatement(cellExpression + " = registers[" +
                                registerKey + "]");
                        }
                    }

                    const auto frameTriggers = triggersByFrame.find(frame.frameSerial);
                    if (frameTriggers != triggersByFrame.end())
                    {
                        const auto triggerBegin = std::lower_bound(
                            frameTriggers->second.begin(), frameTriggers->second.end(),
                            fetch.instruction,
                            [](const AutonomousTrigger* trigger, std::uint64_t instruction) {
                                return trigger->instruction < instruction;
                            });
                        for (auto triggerIt = triggerBegin;
                             triggerIt != frameTriggers->second.end() &&
                                 (*triggerIt)->instruction <= endInstruction;
                             ++triggerIt)
                        {
                            const AutonomousTrigger& trigger = **triggerIt;
                            std::unordered_set<std::uint32_t> activeNodes;
                            bool relevant = trigger.kind !=
                                    AutonomousTriggerKind::NativeCall ||
                                trigger.calleeExpression == "print" ||
                                trigger.calleeExpression == "warn" ||
                                dependsOnVreg(
                                functionIndex, trigger.calleeWriteNode, activeNodes) ||
                                dependsOnVreg(
                                    functionIndex, trigger.receiverWriteNode, activeNodes);
                            for (const AutonomousOperand& operand : trigger.arguments)
                            {
                                if (!relevant)
                                {
                                    relevant = dependsOnVreg(
                                        functionIndex, operand.writeNode, activeNodes);
                                }
                            }
                            if (!relevant || !trigger.resultWriteNodes.empty())
                                continue;
                            activeNodes.clear();
                            const std::string renderedCall =
                                renderCall(functionIndex, trigger, activeNodes);
                            bool representedByPackedResult = false;
                            const std::size_t callOpen = renderedCall.find('(');
                            const std::string_view callee = callOpen == std::string::npos
                                ? std::string_view{}
                                : std::string_view(renderedCall).substr(0, callOpen);
                            for (std::string& statement : block.statements)
                            {
                                const std::size_t packed = statement.find("table.pack(");
                                if (packed == std::string::npos || callee.empty() ||
                                    statement.find(callee, packed) == std::string::npos)
                                {
                                    continue;
                                }
                                representedByPackedResult = true;
                                const std::string candidate = statement.substr(
                                    0, packed + std::string_view{"table.pack("}.size()) +
                                    renderedCall + ")";
                                auto dependencyCount = [](std::string_view text) {
                                    std::size_t count = 0;
                                    std::size_t position = 0;
                                    while ((position = text.find("registers[", position)) !=
                                        std::string_view::npos)
                                    {
                                        ++count;
                                        position += std::string_view{"registers["}.size();
                                    }
                                    return count;
                                };
                                if (dependencyCount(candidate) > dependencyCount(statement))
                                {
                                    block.statementSet.erase(statement);
                                    if (block.statementSet.insert(candidate).second)
                                        statement = candidate;
                                    else
                                        block.statementSet.insert(statement);
                                }
                                break;
                            }
                            if (!representedByPackedResult)
                                appendStatement(renderedCall);
                            ++result.retainedCalls;
                        }
                    }

                    const auto frameLuaCalls = luaCallsByFrame.find(frame.frameSerial);
                    if (frameLuaCalls != luaCallsByFrame.end())
                    {
                        const auto callBegin = std::lower_bound(
                            frameLuaCalls->second.begin(), frameLuaCalls->second.end(),
                            fetch.instruction,
                            [](const AutonomousLuaCallEvent* call, std::uint64_t instruction) {
                                return call->instruction < instruction;
                            });
                        for (auto callIt = callBegin;
                             callIt != frameLuaCalls->second.end() &&
                                 (*callIt)->instruction <= endInstruction;
                             ++callIt)
                        {
                            const AutonomousLuaCallEvent& call = **callIt;
                            // Calls with return versions are emitted by the
                            // destination assignment through callResults.  A
                            // second standalone invocation would execute the
                            // virtual function twice and discard its result.
                            if (!call.resultWriteNodes.empty())
                                continue;
                            const std::optional<std::size_t> recovered =
                                nearestRecoveredFunction(call.childFrameSerial);
                            std::unordered_set<std::uint32_t> activeNodes;
                            if (!recovered &&
                                !dependsOnVreg(
                                    functionIndex, call.calleeWriteNode, activeNodes))
                            {
                                continue;
                            }
                            activeNodes.clear();
                            appendStatement(renderLuaCall(
                                functionIndex, call, activeNodes));
                            ++result.retainedCalls;
                        }
                    }

                    const auto frameReturns = returnsByFrame.find(frame.frameSerial);
                    if (frameReturns != returnsByFrame.end())
                    {
                        const auto returnBegin = std::lower_bound(
                            frameReturns->second.begin(), frameReturns->second.end(),
                            fetch.instruction,
                            [&](std::uint32_t index, std::uint64_t instruction) {
                                return vmReturns.get(index).instruction < instruction;
                            });
                        for (auto returnIt = returnBegin;
                             returnIt != frameReturns->second.end();
                             ++returnIt)
                        {
                            const VmReturnRecord returned = vmReturns.get(*returnIt);
                            if (returned.instruction > endInstruction)
                                break;
                            std::vector<std::string> values;
                            std::vector<ValueFingerprint> valueIdentities;
                            for (std::uint32_t index = 0;
                                 index < returned.sourceCount;
                                 ++index)
                            {
                                const VmReturnSource source = vmReturnSources.get(
                                    returned.sourceOffset + index);
                                std::unordered_set<std::uint32_t> activeNodes;
                                std::string value = renderNode(
                                    functionIndex, source.writeNode, activeNodes);
                                if ((value.empty() || value == "nil") && source.valueId != 0)
                                    value = literalFromValue(storedString(source.valueId));
                                values.push_back(std::move(value));
                                valueIdentities.push_back(
                                    autonomousNodeIdentity(source.writeNode));
                            }
                            bool translatedLuraphSignal = false;
                            if (function.columnar && values.size() == 3)
                            {
                                const std::optional<std::string> signal =
                                    vmScalarLiteral(valueIdentities[0]);
                                const std::optional<std::int64_t> base =
                                    fingerprintInteger(valueIdentities[1]);
                                const std::optional<std::int64_t> marker =
                                    fingerprintInteger(valueIdentities[2]);
                                if (signal && base && marker && *base >= 0)
                                {
                                    if (*signal == "true")
                                    {
                                        // Luraph's inner dispatcher reports a
                                        // tail call as (true, base, width). The
                                        // outer wrapper then invokes R[base];
                                        // publishing the tuple itself replaces
                                        // the application result with decoder
                                        // metadata (for example a coroutine
                                        // becomes boolean true).
                                        std::vector<std::string> arguments;
                                        std::int64_t argumentCount =
                                            std::max<std::int64_t>(0, *marker - 1);
                                        if (*marker == 0)
                                        {
                                            const std::optional<std::int64_t> dynamicTop =
                                                epochHighestWrittenRegister
                                                    ? epochHighestWrittenRegister
                                                    : latestWrittenRegister;
                                            if (dynamicTop && *dynamicTop >= *base)
                                                argumentCount = *dynamicTop - *base;
                                        }
                                        for (std::int64_t argument = 0;
                                             argument < argumentCount;
                                             ++argument)
                                        {
                                            arguments.push_back("registers[" +
                                                std::to_string(*base + argument + 1) + "]");
                                        }
                                        block.returnStatement = "return " +
                                            callable("registers[" + std::to_string(*base) + "]") +
                                            "(" + join(arguments, ", ") + ")";
                                        translatedLuraphSignal = true;
                                        ++result.retainedCalls;
                                    }
                                    else if (*signal == "false" && *marker >= *base)
                                    {
                                        // (false, first, last) is the companion
                                        // signal for returning a virtual-bank
                                        // slice through the wrapper's unpack.
                                        std::vector<std::string> returnedValues;
                                        for (std::int64_t slot = *base;
                                             slot <= *marker;
                                             ++slot)
                                        {
                                            returnedValues.push_back("registers[" +
                                                std::to_string(slot) + "]");
                                        }
                                        block.returnStatement = returnedValues.empty()
                                            ? "return"
                                            : "return " + join(returnedValues, ", ");
                                        translatedLuraphSignal = true;
                                    }
                                }
                            }
                            if (!translatedLuraphSignal)
                            {
                                block.returnStatement = values.empty()
                                    ? "return"
                                    : "return " + join(values, ", ");
                            }
                            block.returns = true;
                        }
                    }

                    const auto frameBranches = branchesByFrame.find(frame.frameSerial);
                    if (frameBranches != branchesByFrame.end())
                    {
                        const auto branchBegin = std::lower_bound(
                            frameBranches->second.begin(), frameBranches->second.end(),
                            fetch.instruction,
                            [&](std::uint32_t index, std::uint64_t instruction) {
                                return vmBranches.get(index).instruction < instruction;
                            });
                        for (auto branchIt = branchBegin;
                             branchIt != frameBranches->second.end();
                             ++branchIt)
                        {
                            const VmBranchRecord branch = vmBranches.get(*branchIt);
                            if (branch.instruction > endInstruction)
                                break;
                            std::unordered_set<std::uint32_t> activeNodes;
                            const bool relevant = dependsOnVreg(
                                functionIndex, branch.firstWriteNode, activeNodes) ||
                                dependsOnVreg(
                                    functionIndex, branch.secondWriteNode, activeNodes);
                            if (!relevant)
                                continue;
                            const std::string left = renderEpochNode(branch.firstWriteNode);
                            std::string right = branch.secondWriteNode != 0
                                ? renderEpochNode(branch.secondWriteNode)
                                : literalFromValue(storedString(branch.constantValueId));
                            std::string condition;
                            switch (static_cast<LuauOpcode>(branch.opcode))
                            {
                            case LOP_JUMPIF: condition = left; break;
                            case LOP_JUMPIFNOT: condition = "not (" + left + ")"; break;
                            case LOP_JUMPIFEQ: condition = left + " == " + right; break;
                            case LOP_JUMPIFNOTEQ: condition = left + " ~= " + right; break;
                            case LOP_JUMPIFLE: condition = left + " <= " + right; break;
                            case LOP_JUMPIFNOTLE: condition = left + " > " + right; break;
                            case LOP_JUMPIFLT: condition = left + " < " + right; break;
                            case LOP_JUMPIFNOTLT: condition = left + " >= " + right; break;
                            case LOP_JUMPXEQKNIL: case LOP_JUMPXEQKB:
                            case LOP_JUMPXEQKN: case LOP_JUMPXEQKS:
                                condition = left + (branch.negated ? " ~= " : " == ") + right;
                                break;
                            default: break;
                            }
                            if (condition.empty() || occurrence + 1 >= fetches.size())
                                continue;
                            const std::int64_t observedSuccessor =
                                fetches[occurrence + 1].access.integerKey;
                            const std::uint64_t branchSite =
                                (static_cast<std::uint64_t>(branch.functionIndex) << 32u) |
                                branch.programCounter;
                            Block::BranchCandidate& candidate =
                                block.branchCandidates[branchSite];
                            if (candidate.condition.empty())
                                candidate.condition = condition;
                            ++candidate.successorVotes[observedSuccessor]
                                [branch.jumped ? 1u : 0u];
                            candidate.lastInstruction = std::max(
                                candidate.lastInstruction, branch.instruction);
                            // Within the first concrete observation the last
                            // relevant host branch remains the best proxy for
                            // the handler's dispatch decision.  Across loop
                            // observations, however, provenance recursively
                            // expands the recurrence (r = r + step), while an
                            // unrelated handler guard can look syntactically
                            // simpler.  Later observations therefore only add
                            // the missing successor; they do not replace the
                            // first observation's condition.
                            if (firstObservation || block.condition.empty())
                            {
                                block.condition = std::move(condition);
                            }
                            if (branch.jumped)
                                block.trueSuccessor = observedSuccessor;
                            else
                                block.falseSuccessor = observedSuccessor;
                            ++result.retainedBranches;
                        }
                    }
                    if (epochHighestWrittenRegister)
                        latestWrittenRegister = epochHighestWrittenRegister;
                }
            }
        }

        // Repeated executions of one virtual block can expose progressively
        // wider call operands (most visibly a vararg forwarding site).  Each
        // observation numbers its packed result from one, so blindly retaining
        // every observation redeclares vm_results_N and lets the last concrete
        // sample overwrite the parameterized call.  Keep the earliest
        // declaration position, but replace its text with the observation that
        // carries the most register/argument dependencies.  Callee identity is
        // part of the key so distinct calls that happen to share an ordinal are
        // never coalesced.
        auto statementDependencyCount = [](std::string_view statement) {
            std::size_t dependencies = 0;
            for (std::string_view marker : {
                     std::string_view{"registers["},
                     std::string_view{"arguments["}})
            {
                std::size_t position = 0;
                while ((position = statement.find(marker, position)) !=
                    std::string_view::npos)
                {
                    ++dependencies;
                    position += marker.size();
                }
            }
            return dependencies;
        };
        std::vector<bool> functionUsesIteratorState(functions.size(), false);
        std::vector<bool> functionUsesRecurrenceState(functions.size(), false);
        std::size_t nextRecurrenceSlot = 1;
        std::size_t observedTransportMappings = 0;
        std::size_t correlatedVirtualBranches = 0;
        std::deque<std::string> correlatedBranchDiagnostics;
        for (std::size_t functionIndex = 0;
             functionIndex < blocksByFunction.size();
             ++functionIndex)
        {
            auto& functionBlocks = blocksByFunction[functionIndex];
            for (auto& [vpc, block] : functionBlocks)
            {
                const Block::BranchCandidate* selectedBranch = nullptr;
                std::optional<std::int64_t> selectedFalseSuccessor;
                std::optional<std::int64_t> selectedTrueSuccessor;
                std::uint64_t selectedBranchScore = 0;
                for (const auto& [site, candidate] : block.branchCandidates)
                {
                    (void)site;
                    std::optional<std::pair<std::int64_t, std::size_t>> bestFalse;
                    std::optional<std::pair<std::int64_t, std::size_t>> bestTrue;
                    std::size_t totalVotes = 0;
                    for (const auto& [successor, votes] : candidate.successorVotes)
                    {
                        totalVotes += votes[0] + votes[1];
                        if (votes[0] != 0 &&
                            (!bestFalse || votes[0] > bestFalse->second))
                        {
                            bestFalse = {successor, votes[0]};
                        }
                        if (votes[1] != 0 &&
                            (!bestTrue || votes[1] > bestTrue->second))
                        {
                            bestTrue = {successor, votes[1]};
                        }
                    }
                    if (!bestFalse || !bestTrue ||
                        bestFalse->first == bestTrue->first)
                    {
                        continue;
                    }
                    const std::size_t supportingVotes =
                        bestFalse->second + bestTrue->second;
                    const std::size_t contradictoryVotes =
                        totalVotes > supportingVotes
                        ? totalVotes - supportingVotes
                        : 0;
                    const std::uint64_t score =
                        static_cast<std::uint64_t>(
                            std::min(bestFalse->second, bestTrue->second)) *
                            1'000'000ull +
                        static_cast<std::uint64_t>(supportingVotes) * 1'000ull -
                        std::min<std::uint64_t>(contradictoryVotes, 999ull);
                    if (score <= selectedBranchScore)
                        continue;
                    selectedBranch = &candidate;
                    selectedFalseSuccessor = bestFalse->first;
                    selectedTrueSuccessor = bestTrue->first;
                    selectedBranchScore = score;
                }
                if (selectedBranch)
                {
                    block.condition = selectedBranch->condition;
                    block.falseSuccessor = selectedFalseSuccessor;
                    block.trueSuccessor = selectedTrueSuccessor;
                    ++correlatedVirtualBranches;
                    if (correlatedBranchDiagnostics.size() < 512)
                    {
                        std::ostringstream diagnostic;
                        diagnostic << "function=" << (functionIndex + 1)
                                   << " vpc=" << vpc
                                   << " condition=" << selectedBranch->condition
                                   << " false=" << *selectedFalseSuccessor
                                   << " true=" << *selectedTrueSuccessor;
                        correlatedBranchDiagnostics.push_back(diagnostic.str());
                    }
                }
                else if (block.trueSuccessor && block.falseSuccessor &&
                    *block.trueSuccessor == *block.falseSuccessor)
                {
                    block.condition.clear();
                    block.trueSuccessor.reset();
                    block.falseSuccessor.reset();
                }
                struct PackedObservation
                {
                    std::size_t anchor = 0;
                    std::size_t quality = 0;
                };
                std::unordered_map<std::string, PackedObservation> observations;
                std::vector<bool> discard(block.statements.size(), false);
                struct ObservedTransportCandidate
                {
                    std::int64_t registerIndex = -1;
                    std::string registerKey;
                    std::size_t statementIndex = 0;
                    std::size_t argumentIndex = 0;
                };
                std::vector<ObservedTransportCandidate> observedTransportCandidates;
                for (const auto& [registerKey, observedValues] :
                     block.observedTransportValuesByRegisterKey)
                {
                    if (block.exactCaptureCellRegisterKeys.contains(registerKey))
                        continue;
                    if (observedValues.size() < 2)
                        continue;
                    const auto votes =
                        block.observedArgumentVotesByRegisterKey.find(registerKey);
                    const auto statement =
                        block.registerStatementByKey.find(registerKey);
                    if (votes == block.observedArgumentVotesByRegisterKey.end() ||
                        statement == block.registerStatementByKey.end() ||
                        statement->second >= block.statements.size())
                    {
                        continue;
                    }
                    std::size_t selectedArgument = 0;
                    std::size_t selectedVotes = 0;
                    std::size_t runnerUpVotes = 0;
                    for (const auto& [argumentIndex, count] : votes->second)
                    {
                        if (count > selectedVotes)
                        {
                            runnerUpVotes = selectedVotes;
                            selectedVotes = count;
                            selectedArgument = argumentIndex;
                        }
                        else
                            runnerUpVotes = std::max(runnerUpVotes, count);
                    }
                    if (selectedVotes < 2 || selectedVotes <= runnerUpVotes)
                        continue;
                    std::int64_t registerIndex = -1;
                    const auto parsed = std::from_chars(
                        registerKey.data(),
                        registerKey.data() + registerKey.size(),
                        registerIndex);
                    if (parsed.ec != std::errc{} ||
                        parsed.ptr != registerKey.data() + registerKey.size() ||
                        registerIndex < 0)
                    {
                        continue;
                    }
                    observedTransportCandidates.push_back({
                        registerIndex,
                        registerKey,
                        statement->second,
                        selectedArgument,
                    });
                }
                // A concrete value can coincidentally equal one invocation
                // argument (pairs' state table is a common example).  Treat
                // identity voting as vararg transport only when it recovers a
                // contiguous register lane with the same contiguous argument
                // ordering.  A singleton is not enough evidence to rewrite
                // executable dataflow.
                std::sort(observedTransportCandidates.begin(),
                    observedTransportCandidates.end(),
                    [](const ObservedTransportCandidate& left,
                       const ObservedTransportCandidate& right) {
                        return left.registerIndex < right.registerIndex;
                    });
                for (std::size_t start = 0;
                     start < observedTransportCandidates.size();)
                {
                    std::size_t end = start + 1;
                    while (end < observedTransportCandidates.size() &&
                        observedTransportCandidates[end].registerIndex ==
                            observedTransportCandidates[end - 1].registerIndex + 1 &&
                        observedTransportCandidates[end].argumentIndex ==
                            observedTransportCandidates[end - 1].argumentIndex + 1)
                    {
                        ++end;
                    }
                    if (end - start >= 2)
                    {
                        for (std::size_t index = start; index < end; ++index)
                        {
                            const ObservedTransportCandidate& candidate =
                                observedTransportCandidates[index];
                            block.statements[candidate.statementIndex] =
                                "registers[" + candidate.registerKey +
                                "] = arguments[" +
                                std::to_string(candidate.argumentIndex + 1) + "]";
                            ++observedTransportMappings;
                        }
                    }
                    start = end;
                }
                if (block.parameterSetupBlock)
                {
                    for (const auto& [registerKey, statementIndex] :
                         block.registerStatementByKey)
                    {
                        if (block.exactCaptureCellRegisterKeys.contains(registerKey))
                            continue;
                        std::int64_t registerIndex = -1;
                        const auto parsed = std::from_chars(
                            registerKey.data(),
                            registerKey.data() + registerKey.size(),
                            registerIndex);
                        if (parsed.ec != std::errc{} ||
                            parsed.ptr != registerKey.data() + registerKey.size())
                        {
                            continue;
                        }
                        const std::int64_t argumentIndex =
                            functions[functionIndex].columnar
                            ? registerIndex - 1
                            : registerIndex;
                        if (argumentIndex >= 0 &&
                            static_cast<std::size_t>(argumentIndex) <
                                maximumArgumentsByFunction[functionIndex] &&
                            statementIndex < discard.size())
                        {
                            discard[statementIndex] = true;
                        }
                    }
                }
                for (const std::string& registerKey :
                     block.parameterSetupRegisterKeys)
                {
                    if (block.exactCaptureCellRegisterKeys.contains(registerKey))
                        continue;
                    if (const auto statement =
                            block.registerStatementByKey.find(registerKey);
                        statement != block.registerStatementByKey.end() &&
                        statement->second < discard.size())
                    {
                        discard[statement->second] = true;
                    }
                }
                for (std::size_t statementIndex = 0;
                     statementIndex < block.statements.size();
                     ++statementIndex)
                {
                    const std::string& statement = block.statements[statementIndex];
                    constexpr std::string_view declarationPrefix = "local ";
                    constexpr std::string_view packedSeparator = " = table.pack(";
                    if (!statement.starts_with(declarationPrefix))
                        continue;
                    const std::size_t separator = statement.find(packedSeparator);
                    if (separator == std::string::npos)
                        continue;
                    const std::size_t callStart = separator + packedSeparator.size();
                    if (callStart >= statement.size())
                        continue;

                    std::size_t calleeEnd = std::string::npos;
                    if (statement[callStart] == '(')
                    {
                        std::size_t depth = 0;
                        for (std::size_t position = callStart;
                             position < statement.size();
                             ++position)
                        {
                            if (statement[position] == '(')
                                ++depth;
                            else if (statement[position] == ')' && --depth == 0)
                            {
                                calleeEnd = position + 1;
                                break;
                            }
                        }
                    }
                    else
                    {
                        calleeEnd = statement.find('(', callStart);
                    }
                    if (calleeEnd == std::string::npos || calleeEnd <= callStart)
                        continue;

                    const std::string key = statement.substr(
                        declarationPrefix.size(), separator - declarationPrefix.size()) +
                        '\n' + statement.substr(callStart, calleeEnd - callStart);
                    const std::size_t quality = statementDependencyCount(statement);
                    auto [found, inserted] = observations.try_emplace(
                        key, PackedObservation{statementIndex, quality});
                    if (inserted)
                        continue;
                    if (quality > found->second.quality)
                    {
                        block.statements[found->second.anchor] = statement;
                        found->second.quality = quality;
                    }
                    discard[statementIndex] = true;
                }

                struct StandaloneCallObservation
                {
                    std::size_t anchor = 0;
                    std::size_t uniqueDependencies = 0;
                    std::size_t dependencies = 0;
                };
                std::unordered_map<std::string, StandaloneCallObservation>
                    standaloneCalls;
                auto uniqueDependencyCount = [](std::string_view statement) {
                    std::unordered_set<std::string> dependencies;
                    for (std::string_view marker : {
                             std::string_view{"registers["},
                             std::string_view{"arguments["},
                             std::string_view{"vm_captures["}})
                    {
                        std::size_t position = 0;
                        while ((position = statement.find(marker, position)) !=
                            std::string_view::npos)
                        {
                            const std::size_t close = statement.find(']', position);
                            if (close == std::string_view::npos)
                                break;
                            dependencies.emplace(statement.substr(
                                position, close - position + 1));
                            position = close + 1;
                        }
                    }
                    return dependencies.size();
                };
                for (std::size_t statementIndex = 0;
                     statementIndex < block.statements.size();
                     ++statementIndex)
                {
                    if (discard[statementIndex])
                        continue;
                    const std::string& statement = block.statements[statementIndex];
                    if (statement.empty() || statement.back() != ')' ||
                        statement.starts_with("local ") ||
                        statement.starts_with("registers[") ||
                        statement.starts_with("do ") ||
                        statement.starts_with("if ") ||
                        statement.starts_with("return "))
                    {
                        continue;
                    }
                    std::size_t callOpen = std::string::npos;
                    if (statement.front() == '(')
                    {
                        std::size_t depth = 0;
                        for (std::size_t position = 0;
                             position < statement.size();
                             ++position)
                        {
                            if (statement[position] == '(')
                                ++depth;
                            else if (statement[position] == ')' && --depth == 0)
                            {
                                if (position + 1 < statement.size() &&
                                    statement[position + 1] == '(')
                                {
                                    callOpen = position + 1;
                                }
                                break;
                            }
                        }
                    }
                    else
                        callOpen = statement.find('(');
                    if (callOpen == std::string::npos || callOpen == 0)
                        continue;
                    const std::string key = statement.substr(0, callOpen);
                    const std::size_t unique = uniqueDependencyCount(statement);
                    const std::size_t quality = statementDependencyCount(statement);
                    auto [found, inserted] = standaloneCalls.try_emplace(
                        key, StandaloneCallObservation{
                            statementIndex, unique, quality});
                    if (inserted)
                        continue;
                    if (unique > found->second.uniqueDependencies ||
                        (unique == found->second.uniqueDependencies &&
                            quality > found->second.dependencies))
                    {
                        block.statements[found->second.anchor] = statement;
                        found->second.uniqueDependencies = unique;
                        found->second.dependencies = quality;
                    }
                    discard[statementIndex] = true;
                }

                for (const auto& [registerKey, recurrence] :
                     block.recurrenceByRegisterKey)
                {
                    if (block.exactCaptureCellRegisterKeys.contains(registerKey))
                        continue;
                    const auto statement =
                        block.registerStatementByKey.find(registerKey);
                    if (statement == block.registerStatementByKey.end() ||
                        statement->second >= block.statements.size() ||
                        statement->second >= discard.size() ||
                        discard[statement->second])
                    {
                        continue;
                    }
                    const std::size_t recurrenceSlot = nextRecurrenceSlot++;
                    block.statements[statement->second] =
                        "if vm_recurrence_states[" +
                        std::to_string(recurrenceSlot) + "] then registers[" +
                        registerKey + "] = " + recurrence.second +
                        " else registers[" + registerKey + "] = " +
                        recurrence.first + "; vm_recurrence_states[" +
                        std::to_string(recurrenceSlot) + "] = true end";
                    const std::string destination = "registers[" + registerKey + "]";
                    std::size_t position = 0;
                    while ((position = block.condition.find(
                                recurrence.first, position)) != std::string::npos)
                    {
                        block.condition.replace(
                            position, recurrence.first.size(), destination);
                        position += destination.size();
                    }
                    functionUsesRecurrenceState[functionIndex] = true;
                }

                std::vector<std::string> statements;
                statements.reserve(block.statements.size());
                block.statementSet.clear();
                for (std::size_t statementIndex = 0;
                     statementIndex < block.statements.size();
                     ++statementIndex)
                {
                    if (discard[statementIndex])
                        continue;
                    std::string statement = std::move(block.statements[statementIndex]);
                    if (statement.empty())
                        continue;
                    if (block.statementSet.insert(statement).second)
                        statements.push_back(std::move(statement));
                }
                block.statements = std::move(statements);

                // Luraph lowers a generic-for step into a call whose two
                // visible result slots replace the state/control operands in
                // the virtual register bank.  The interpreter retains the
                // invariant iterator state outside that bank.  Replaying the
                // observed call literally works for the first key, then passes
                // that key as the next() state on the second iteration.  Keep
                // the hidden state/control explicitly whenever this exact
                // result-overwrites-operands shape is observed.
                for (std::string& statement : block.statements)
                {
                    constexpr std::string_view declarationPrefix = "local ";
                    constexpr std::string_view packedSeparator = " = table.pack(";
                    if (!statement.starts_with(declarationPrefix))
                        continue;
                    const std::size_t separator = statement.find(packedSeparator);
                    if (separator == std::string::npos)
                        continue;
                    const std::string resultName = statement.substr(
                        declarationPrefix.size(), separator - declarationPrefix.size());
                    const std::size_t callStart = separator + packedSeparator.size();
                    constexpr std::string_view registerCallee = "(registers[";
                    if (statement.compare(callStart, registerCallee.size(), registerCallee) != 0)
                        continue;
                    const std::size_t calleeClose = statement.find("])(", callStart);
                    if (calleeClose == std::string::npos)
                        continue;
                    std::int64_t calleeRegister = -1;
                    const char* registerBegin = statement.data() + callStart + registerCallee.size();
                    const char* registerEnd = statement.data() + calleeClose;
                    const auto parsed = std::from_chars(
                        registerBegin, registerEnd, calleeRegister);
                    if (parsed.ec != std::errc{} || parsed.ptr != registerEnd ||
                        calleeRegister < 0)
                    {
                        continue;
                    }
                    const std::string exactCall = "(registers[" +
                        std::to_string(calleeRegister) + "])(registers[" +
                        std::to_string(calleeRegister + 1) + "], registers[" +
                        std::to_string(calleeRegister + 2) + "])";
                    if (statement.compare(callStart, exactCall.size(), exactCall) != 0)
                        continue;
                    const std::string firstAssignment = "registers[" +
                        std::to_string(calleeRegister + 1) + "] = " +
                        resultName + "[1]";
                    const std::string secondAssignment = "registers[" +
                        std::to_string(calleeRegister + 2) + "] = " +
                        resultName + "[2]";
                    const bool hasFirstAssignment = std::find(
                        block.statements.begin(), block.statements.end(), firstAssignment) !=
                        block.statements.end();
                    const bool hasSecondAssignment = std::find(
                        block.statements.begin(), block.statements.end(), secondAssignment) !=
                        block.statements.end();
                    if (!hasFirstAssignment || !hasSecondAssignment)
                        continue;
                    statement = "local " + resultName +
                        " = table.pack(vm_iterator_call(" + std::to_string(vpc) +
                        ", registers[" + std::to_string(calleeRegister) +
                        "], registers[" + std::to_string(calleeRegister + 1) +
                        "], registers[" + std::to_string(calleeRegister + 2) + "]))";
                    functionUsesIteratorState[functionIndex] = true;
                }
            }
        }

        // Remove VM scratch state only when the recovered dataflow proves that
        // it cannot escape.  Columnar VMs commonly interleave real guest
        // instructions with opaque-predicate bookkeeping that constructs a
        // temporary table, fills numeric slots, and clears every participating
        // register without ever reading or exporting the table.  Keeping those
        // writes produces hundreds of executable-looking statements that have
        // no application semantics.
        auto registerReferences = [](std::string_view text,
                                     std::size_t start = 0) {
            std::vector<std::string> references;
            constexpr std::string_view marker = "registers[";
            std::size_t position = start;
            while ((position = text.find(marker, position)) !=
                std::string_view::npos)
            {
                const std::size_t keyStart = position + marker.size();
                const std::size_t close = text.find(']', keyStart);
                if (close == std::string_view::npos)
                    break;
                references.emplace_back(text.substr(keyStart, close - keyStart));
                position = close + 1;
            }
            return references;
        };
        auto registerAssignment = [](std::string_view statement)
            -> std::optional<std::pair<std::string, std::string_view>> {
            constexpr std::string_view prefix = "registers[";
            if (!statement.starts_with(prefix))
                return std::nullopt;
            const std::size_t close = statement.find(']', prefix.size());
            if (close == std::string_view::npos ||
                statement.substr(close, 4) != "] = ")
            {
                return std::nullopt;
            }
            return std::pair{
                std::string(statement.substr(prefix.size(), close - prefix.size())),
                statement.substr(close + 4),
            };
        };
        auto tableWriteReceiver = [](std::string_view statement)
            -> std::optional<std::string> {
            constexpr std::string_view prefix =
                "do local vm_table = registers[";
            if (!statement.starts_with(prefix))
                return std::nullopt;
            const std::size_t close = statement.find(']', prefix.size());
            if (close == std::string_view::npos)
                return std::nullopt;
            return std::string(statement.substr(
                prefix.size(), close - prefix.size()));
        };
        auto tableWriteOperands = [&](std::string_view statement) {
            // Ignore the generated receiver/type-guard prologue.  Only the
            // guest key/value expression follows the final vm_table[ marker.
            const std::size_t write = statement.rfind("vm_table[");
            return write == std::string_view::npos
                ? std::vector<std::string>{}
                : registerReferences(statement, write);
        };

        std::size_t removedDeadScratchTableWrites = 0;
        std::size_t removedDeadRegisterAssignments = 0;
        std::size_t collapsedTrampolineBlocks = 0;
        std::size_t prunedUnreachableBlocks = 0;
        std::size_t coalescedLinearBlocks = 0;
        for (std::size_t functionIndex = 0;
             functionIndex < blocksByFunction.size();
             ++functionIndex)
        {
            auto& functionBlocks = blocksByFunction[functionIndex];
            if (functionBlocks.empty())
                continue;

            bool createsRecoveredClosure = false;

            std::unordered_map<std::string, std::size_t> aliasIndex;
            std::vector<std::size_t> aliasParents;
            auto ensureAlias = [&](const std::string& key) {
                auto [found, inserted] = aliasIndex.try_emplace(
                    key, aliasParents.size());
                if (inserted)
                    aliasParents.push_back(found->second);
                return found->second;
            };
            auto findAlias = [&](std::size_t index) {
                std::size_t root = index;
                while (aliasParents[root] != root)
                    root = aliasParents[root];
                while (aliasParents[index] != index)
                {
                    const std::size_t next = aliasParents[index];
                    aliasParents[index] = root;
                    index = next;
                }
                return root;
            };
            auto uniteAliases = [&](const std::string& left,
                                    const std::string& right) {
                const std::size_t leftIndex = ensureAlias(left);
                const std::size_t rightIndex = ensureAlias(right);
                const std::size_t leftRoot = findAlias(leftIndex);
                const std::size_t rightRoot = findAlias(rightIndex);
                if (leftRoot != rightRoot)
                    aliasParents[rightRoot] = leftRoot;
            };

            std::unordered_set<std::string> tableReceivers;
            for (const auto& [vpc, block] : functionBlocks)
            {
                (void)vpc;
                for (const std::string& statement : block.statements)
                {
                    createsRecoveredClosure |=
                        statement.find("vm_make_closure(") != std::string::npos;
                    if (const auto receiver = tableWriteReceiver(statement))
                    {
                        tableReceivers.insert(*receiver);
                        ensureAlias(*receiver);
                    }
                    if (const auto assignment = registerAssignment(statement))
                    {
                        ensureAlias(assignment->first);
                        const std::vector<std::string> sources =
                            registerReferences(assignment->second);
                        const std::string exactSource = sources.size() == 1
                            ? "registers[" + sources.front() + "]"
                            : std::string{};
                        if (!exactSource.empty() && assignment->second == exactSource)
                            uniteAliases(assignment->first, sources.front());
                    }
                }
            }

            std::unordered_set<std::string> externallyUsedRegisters;
            auto noteExternal = [&](const std::vector<std::string>& references) {
                externallyUsedRegisters.insert(references.begin(), references.end());
            };
            for (const auto& [vpc, block] : functionBlocks)
            {
                (void)vpc;
                noteExternal(registerReferences(block.condition));
                noteExternal(registerReferences(block.returnStatement));
                for (const std::string& statement : block.statements)
                {
                    if (tableWriteReceiver(statement))
                    {
                        noteExternal(tableWriteOperands(statement));
                    }
                    else if (const auto assignment = registerAssignment(statement))
                    {
                        noteExternal(registerReferences(assignment->second));
                    }
                    else
                        noteExternal(registerReferences(statement));
                }
            }

            std::unordered_set<std::size_t> externallyUsedAliasRoots;
            for (const std::string& key : externallyUsedRegisters)
            {
                if (const auto found = aliasIndex.find(key);
                    found != aliasIndex.end())
                {
                    externallyUsedAliasRoots.insert(findAlias(found->second));
                }
            }
            std::unordered_set<std::string> deadTableReceivers;
            for (const std::string& receiver : tableReceivers)
            {
                const auto found = aliasIndex.find(receiver);
                if (found == aliasIndex.end() ||
                    !externallyUsedAliasRoots.contains(findAlias(found->second)))
                {
                    deadTableReceivers.insert(receiver);
                }
            }
            if (createsRecoveredClosure)
            {
                // vm_make_closure currently materializes the proven lexical
                // environment as a parent-register snapshot.  Until every
                // captured slot has an exact static register mapping, an
                // otherwise unread parent register can still be a live child
                // upvalue.  Preserve the creating function wholesale rather
                // than guessing at capture liveness.
                deadTableReceivers.clear();
            }

            for (auto& [vpc, block] : functionBlocks)
            {
                (void)vpc;
                std::erase_if(block.statements, [&](const std::string& statement) {
                    const auto receiver = tableWriteReceiver(statement);
                    if (!receiver || !deadTableReceivers.contains(*receiver))
                        return false;
                    ++removedDeadScratchTableWrites;
                    return true;
                });
            }

            struct AssignmentDependency
            {
                std::string destination;
                std::vector<std::string> sources;
                bool mandatory = false;
            };
            std::vector<AssignmentDependency> dependencies;
            std::unordered_set<std::string> liveRegisters;
            auto seedLive = [&](std::string_view expression) {
                const std::vector<std::string> references =
                    registerReferences(expression);
                liveRegisters.insert(references.begin(), references.end());
            };
            for (const auto& [vpc, block] : functionBlocks)
            {
                (void)vpc;
                seedLive(block.condition);
                seedLive(block.returnStatement);
                for (const std::string& statement : block.statements)
                {
                    if (const auto assignment = registerAssignment(statement))
                    {
                        const bool closureMarker =
                            assignment->second.find("vm_make_closure(") !=
                                std::string_view::npos ||
                            assignment->second.find("devirtualized_function_") !=
                                std::string_view::npos ||
                            assignment->second.find(
                                "devirtualized_unexecuted_closure_") !=
                                std::string_view::npos;
                        dependencies.push_back({
                            assignment->first,
                            registerReferences(assignment->second),
                            closureMarker,
                        });
                        if (closureMarker)
                            liveRegisters.insert(assignment->first);
                    }
                    else
                        seedLive(statement);
                }
            }
            // vm_make_closure snapshots the parent register bank.  Seed the
            // exact slots proven by child capture evidence so ordinary
            // liveness can remove unrelated scratch registers without
            // deleting a lexical upvalue initializer.
            for (std::size_t childIndex = 0;
                 childIndex < representativeClosureSiteByFunction.size();
                 ++childIndex)
            {
                const auto& site = representativeClosureSiteByFunction[childIndex];
                if (!site || site->parentFunctionIndex != functionIndex)
                    continue;
                for (const auto& [identity, evidence] :
                     captureSlotsByIdentity[childIndex])
                {
                    (void)identity;
                    liveRegisters.insert(evidence.registerKey);
                }
            }

            bool changed = true;
            while (changed)
            {
                changed = false;
                for (const AssignmentDependency& dependency : dependencies)
                {
                    if (!dependency.mandatory &&
                        !liveRegisters.contains(dependency.destination))
                    {
                        continue;
                    }
                    for (const std::string& source : dependency.sources)
                        changed |= liveRegisters.insert(source).second;
                }
            }
            for (auto& [vpc, block] : functionBlocks)
            {
                (void)vpc;
                std::erase_if(block.statements, [&](const std::string& statement) {
                    const auto assignment = registerAssignment(statement);
                    if (!assignment)
                        return false;
                    if (createsRecoveredClosure)
                        return false;
                    const bool closureMarker =
                        assignment->second.find("vm_make_closure(") !=
                            std::string_view::npos ||
                        assignment->second.find("devirtualized_function_") !=
                            std::string_view::npos ||
                        assignment->second.find(
                            "devirtualized_unexecuted_closure_") !=
                            std::string_view::npos;
                    if (closureMarker || liveRegisters.contains(assignment->first))
                        return false;
                    ++removedDeadRegisterAssignments;
                    return true;
                });
                block.statementSet.clear();
                block.statementSet.insert(
                    block.statements.begin(), block.statements.end());
            }

            auto soleSuccessor = [](const Block& block)
                -> std::optional<std::int64_t> {
                if (block.returns || !block.condition.empty() ||
                    block.trueSuccessor || block.falseSuccessor ||
                    block.successors.size() != 1)
                {
                    return std::nullopt;
                }
                return *block.successors.begin();
            };
            std::unordered_map<std::int64_t, std::int64_t> redirects;
            for (const auto& [vpc, block] : functionBlocks)
            {
                if (!block.statements.empty() || !soleSuccessor(block))
                    continue;
                std::unordered_set<std::int64_t> visited{vpc};
                std::int64_t target = *soleSuccessor(block);
                while (true)
                {
                    if (!visited.insert(target).second)
                    {
                        target = vpc;
                        break;
                    }
                    const auto nextBlock = functionBlocks.find(target);
                    if (nextBlock == functionBlocks.end() ||
                        !nextBlock->second.statements.empty())
                    {
                        break;
                    }
                    const std::optional<std::int64_t> next =
                        soleSuccessor(nextBlock->second);
                    if (!next)
                        break;
                    target = *next;
                }
                if (target != vpc)
                    redirects[vpc] = target;
            }
            auto redirect = [&](std::int64_t vpc) {
                std::unordered_set<std::int64_t> visited;
                while (visited.insert(vpc).second)
                {
                    const auto found = redirects.find(vpc);
                    if (found == redirects.end())
                        break;
                    vpc = found->second;
                }
                return vpc;
            };
            if (functions[functionIndex].entryVpc)
            {
                functions[functionIndex].entryVpc = redirect(
                    *functions[functionIndex].entryVpc);
            }
            for (auto& [vpc, block] : functionBlocks)
            {
                (void)vpc;
                if (block.trueSuccessor)
                    block.trueSuccessor = redirect(*block.trueSuccessor);
                if (block.falseSuccessor)
                    block.falseSuccessor = redirect(*block.falseSuccessor);
                std::unordered_set<std::int64_t> rewritten;
                for (const std::int64_t successor : block.successors)
                    rewritten.insert(redirect(successor));
                block.successors = std::move(rewritten);
            }
            for (const auto& [vpc, target] : redirects)
            {
                (void)target;
                collapsedTrampolineBlocks += functionBlocks.erase(vpc);
            }

            if (!functionBlocks.empty())
            {
                const std::int64_t entry = functions[functionIndex].entryVpc
                    .value_or(functionBlocks.begin()->first);
                std::vector<std::int64_t> pending{entry};
                std::unordered_set<std::int64_t> reachable;
                while (!pending.empty())
                {
                    const std::int64_t vpc = pending.back();
                    pending.pop_back();
                    if (!reachable.insert(vpc).second)
                        continue;
                    const auto found = functionBlocks.find(vpc);
                    if (found == functionBlocks.end())
                        continue;
                    const Block& block = found->second;
                    if (!block.condition.empty() && block.trueSuccessor &&
                        block.falseSuccessor)
                    {
                        pending.push_back(*block.trueSuccessor);
                        pending.push_back(*block.falseSuccessor);
                    }
                    else
                    {
                        pending.insert(pending.end(), block.successors.begin(),
                            block.successors.end());
                    }
                }
                for (auto iterator = functionBlocks.begin();
                     iterator != functionBlocks.end();)
                {
                    if (!reachable.contains(iterator->first))
                    {
                        iterator = functionBlocks.erase(iterator);
                        ++prunedUnreachableBlocks;
                    }
                    else
                        ++iterator;
                }
            }

            // Join maximal straight-line regions after trampoline removal.
            // A target with exactly one predecessor cannot be entered from a
            // different branch, so appending its statements and adopting its
            // terminator is an exact CFG transformation.  This turns one VM
            // state per guest opcode into one state per real basic block and
            // gives the final decompiler a substantially smaller graph.
            while (true)
            {
                std::unordered_map<std::int64_t, std::size_t> predecessorCounts;
                for (const auto& [vpc, block] : functionBlocks)
                {
                    (void)vpc;
                    if (!block.condition.empty() && block.trueSuccessor &&
                        block.falseSuccessor)
                    {
                        ++predecessorCounts[*block.trueSuccessor];
                        ++predecessorCounts[*block.falseSuccessor];
                    }
                    else
                    {
                        for (const std::int64_t successor : block.successors)
                            ++predecessorCounts[successor];
                    }
                }

                bool merged = false;
                const std::int64_t entry = functions[functionIndex].entryVpc
                    .value_or(functionBlocks.begin()->first);
                for (auto source = functionBlocks.begin();
                     source != functionBlocks.end();
                     ++source)
                {
                    Block& block = source->second;
                    if (block.returns || !block.condition.empty() ||
                        block.trueSuccessor || block.falseSuccessor ||
                        block.successors.size() != 1)
                    {
                        continue;
                    }
                    const std::int64_t targetVpc = *block.successors.begin();
                    if (targetVpc == source->first || targetVpc == entry ||
                        predecessorCounts[targetVpc] != 1)
                    {
                        continue;
                    }
                    const auto target = functionBlocks.find(targetVpc);
                    if (target == functionBlocks.end())
                        continue;

                    Block& tail = target->second;
                    block.statements.insert(block.statements.end(),
                        std::make_move_iterator(tail.statements.begin()),
                        std::make_move_iterator(tail.statements.end()));
                    if (block.opcode.empty())
                        block.opcode = std::move(tail.opcode);
                    block.successors = std::move(tail.successors);
                    block.condition = std::move(tail.condition);
                    block.trueSuccessor = tail.trueSuccessor;
                    block.falseSuccessor = tail.falseSuccessor;
                    block.returnStatement = std::move(tail.returnStatement);
                    block.returns = tail.returns;
                    block.statementSet.clear();
                    block.statementSet.insert(
                        block.statements.begin(), block.statements.end());
                    functionBlocks.erase(target);
                    ++coalescedLinearBlocks;
                    merged = true;
                    break;
                }
                if (!merged)
                    break;
            }
        }

        std::vector<std::optional<std::size_t>> luraphCaptureCellOwners(
            luraphCaptureCells.size());
        std::unordered_set<std::size_t> ambiguousLuraphCaptureCellOwners;
        auto associateCaptureCells = [&](const ValueFingerprint& closureIdentity,
                                         std::size_t parentFunctionIndex) {
            const auto cells = luraphCaptureCellsByClosure.find(closureIdentity);
            if (cells == luraphCaptureCellsByClosure.end())
                return;
            for (const auto& [captureIndex, cellIndex] : cells->second)
            {
                (void)captureIndex;
                if (cellIndex >= luraphCaptureCellOwners.size())
                    continue;
                std::optional<std::size_t>& owner =
                    luraphCaptureCellOwners[cellIndex];
                if (owner && *owner != parentFunctionIndex)
                    ambiguousLuraphCaptureCellOwners.insert(cellIndex);
                else
                    owner = parentFunctionIndex;
            }
        };
        std::vector<std::optional<ValueFingerprint>> closureByFunction(
            functions.size());
        std::unordered_set<std::size_t> ambiguousClosuresByFunction;
        for (const auto& [closureIdentity, functionIndex] :
             recoveredFunctionByClosure)
        {
            if (functionIndex >= functions.size())
                continue;
            if (closureByFunction[functionIndex] &&
                *closureByFunction[functionIndex] != closureIdentity)
            {
                ambiguousClosuresByFunction.insert(functionIndex);
            }
            else
                closureByFunction[functionIndex] = closureIdentity;
            if (const auto exactSite = recoveredClosureSites.find(
                    closureIdentity);
                exactSite != recoveredClosureSites.end() &&
                exactSite->second.targetFunctionIndex == functionIndex)
            {
                associateCaptureCells(closureIdentity,
                    exactSite->second.parentFunctionIndex);
            }
            else if (functionIndex <
                    representativeClosureSiteByFunction.size() &&
                representativeClosureSiteByFunction[functionIndex])
            {
                associateCaptureCells(closureIdentity,
                    representativeClosureSiteByFunction[functionIndex]
                        ->parentFunctionIndex);
            }
        }
        for (const UnexecutedClosureReference& closure : unexecutedClosures)
        {
            if (!closure.sharedParent)
                associateCaptureCells(closure.identity, closure.lexicalParent);
        }
        std::vector<std::set<std::size_t>> captureCellsOwnedByFunction(
            functions.size());
        for (std::size_t cellIndex = 1;
             cellIndex < luraphCaptureCellOwners.size();
             ++cellIndex)
        {
            if (luraphCaptureCellOwners[cellIndex] &&
                !ambiguousLuraphCaptureCellOwners.contains(cellIndex) &&
                *luraphCaptureCellOwners[cellIndex] < functions.size())
            {
                captureCellsOwnedByFunction[
                    *luraphCaptureCellOwners[cellIndex]].insert(cellIndex);
            }
        }
        auto loweringCellsMatchParent = [&](
            const StaticallyLoweredLuraphPrototype& lowered,
            std::size_t parentFunctionIndex) {
            for (std::size_t cellIndex : lowered.requiredCaptureCells)
            {
                if (cellIndex >= luraphCaptureCellOwners.size() ||
                    ambiguousLuraphCaptureCellOwners.contains(cellIndex) ||
                    !luraphCaptureCellOwners[cellIndex] ||
                    *luraphCaptureCellOwners[cellIndex] != parentFunctionIndex)
                {
                    return false;
                }
            }
            return true;
        };

        auto validatedStaticLowering = [&](
            const UnexecutedClosureReference& closure)
            -> const StaticallyLoweredLuraphPrototype* {
            if (closure.sharedParent)
                return nullptr;
            const auto lowered = staticallyLoweredLuraphPrototypes.find(
                closure.identity);
            if (lowered == staticallyLoweredLuraphPrototypes.end() ||
                !loweringCellsMatchParent(
                    lowered->second, closure.lexicalParent))
            {
                return nullptr;
            }
            if (lowered->second.requiredCaptureCells.empty())
            {
                const auto parent = luraphParentCaptureFunctions.find(
                    closure.identity);
                if (parent == luraphParentCaptureFunctions.end() ||
                    parent->second != closure.lexicalParent)
                {
                    return nullptr;
                }
            }
            return &lowered->second;
        };

        std::vector<const StaticallyLoweredLuraphPrototype*>
            executedStaticLowerings(functions.size(), nullptr);
        for (std::size_t functionIndex = 1;
             functionIndex < functions.size();
             ++functionIndex)
        {
            if (ambiguousClosuresByFunction.contains(functionIndex) ||
                !closureByFunction[functionIndex])
            {
                continue;
            }
            const ValueFingerprint& closureIdentity =
                *closureByFunction[functionIndex];
            const auto lowered = staticallyLoweredLuraphPrototypes.find(
                closureIdentity);
            if (lowered == staticallyLoweredLuraphPrototypes.end() ||
                lowered->second.requiredCaptureCells.empty())
            {
                continue;
            }
            const auto site = recoveredClosureSites.find(closureIdentity);
            if (site == recoveredClosureSites.end() ||
                site->second.targetFunctionIndex != functionIndex ||
                !loweringCellsMatchParent(
                    lowered->second, site->second.parentFunctionIndex))
            {
                continue;
            }
            executedStaticLowerings[functionIndex] = &lowered->second;
            functionUsesParentCaptureCells[functionIndex] = true;
        }

        std::vector<std::size_t> unexecutedClosureRuntimeSlots(
            unexecutedClosures.size());
        for (std::size_t closureIndex = 0;
             closureIndex < unexecutedClosures.size();
             ++closureIndex)
        {
            const std::size_t runtimeSlot =
                functions.size() + closureIndex + 1;
            unexecutedClosureRuntimeSlots[closureIndex] = runtimeSlot;
            const std::string assignmentSuffix =
                " = " + unexecutedClosures[closureIndex].name;
            const std::string replacement =
                " = vm_make_closure(" + std::to_string(runtimeSlot) + ", " +
                unexecutedClosures[closureIndex].name +
                ", registers, vm_shared_cells, " +
                luraphCaptureCellSources(
                    unexecutedClosures[closureIndex].identity) + ")";
            for (auto& functionBlocks : blocksByFunction)
            {
                for (auto& [vpc, block] : functionBlocks)
                {
                    (void)vpc;
                    for (std::string& statement : block.statements)
                    {
                        if (statement.ends_with(assignmentSuffix))
                        {
                            statement.resize(
                                statement.size() - assignmentSuffix.size());
                            statement += replacement;
                        }
                    }
                    block.statementSet.clear();
                    block.statementSet.insert(
                        block.statements.begin(), block.statements.end());
                }
            }
        }

        struct NaturalLoopRegion
        {
            std::unordered_set<std::int64_t> nodes;
            std::optional<std::int64_t> exit;
        };
        std::size_t structurallyEmittedFunctions = 0;
        std::size_t staticallyLoweredExecutedFunctions = 0;
        auto structuredFunctionBody = [&](std::size_t functionIndex,
                                          std::size_t baseIndent)
            -> std::optional<std::string> {
            const auto& blocks = blocksByFunction[functionIndex];
            if (blocks.empty())
                return std::nullopt;
            const std::int64_t entry = functions[functionIndex].entryVpc
                .value_or(blocks.begin()->first);
            if (!blocks.contains(entry))
                return std::nullopt;

            auto successorsOf = [&](const Block& block) {
                std::vector<std::int64_t> successors;
                if (block.returns)
                    return successors;
                if (!block.condition.empty() && block.trueSuccessor &&
                    block.falseSuccessor)
                {
                    successors.push_back(*block.trueSuccessor);
                    if (*block.falseSuccessor != *block.trueSuccessor)
                        successors.push_back(*block.falseSuccessor);
                    return successors;
                }
                if (!block.successors.empty())
                {
                    // This is the same deterministic choice used by the
                    // executable fallback for a partially observed jump.
                    successors.push_back(*std::min_element(
                        block.successors.begin(), block.successors.end()));
                }
                return successors;
            };

            std::unordered_set<std::int64_t> allNodes;
            std::unordered_map<std::int64_t, std::vector<std::int64_t>> predecessors;
            for (const auto& [vpc, block] : blocks)
            {
                allNodes.insert(vpc);
                for (const std::int64_t successor : successorsOf(block))
                {
                    if (blocks.contains(successor))
                        predecessors[successor].push_back(vpc);
                }
            }

            std::unordered_map<std::int64_t,
                std::unordered_set<std::int64_t>> dominators;
            for (const std::int64_t node : allNodes)
                dominators[node] = node == entry
                    ? std::unordered_set<std::int64_t>{entry}
                    : allNodes;
            bool dominatorsChanged = true;
            while (dominatorsChanged)
            {
                dominatorsChanged = false;
                for (const std::int64_t node : allNodes)
                {
                    if (node == entry)
                        continue;
                    std::unordered_set<std::int64_t> intersection;
                    bool firstPredecessor = true;
                    for (const std::int64_t predecessor : predecessors[node])
                    {
                        if (firstPredecessor)
                        {
                            intersection = dominators[predecessor];
                            firstPredecessor = false;
                            continue;
                        }
                        std::erase_if(intersection,
                            [&](std::int64_t candidate) {
                                return !dominators[predecessor].contains(candidate);
                            });
                    }
                    if (firstPredecessor)
                        intersection.clear();
                    intersection.insert(node);
                    if (intersection != dominators[node])
                    {
                        dominators[node] = std::move(intersection);
                        dominatorsChanged = true;
                    }
                }
            }

            std::unordered_map<std::int64_t, NaturalLoopRegion> loops;
            for (const auto& [source, block] : blocks)
            {
                for (const std::int64_t target : successorsOf(block))
                {
                    if (!blocks.contains(target) ||
                        !dominators[source].contains(target))
                    {
                        continue;
                    }
                    NaturalLoopRegion& loop = loops[target];
                    loop.nodes.insert(target);
                    loop.nodes.insert(source);
                    std::vector<std::int64_t> pending{source};
                    while (!pending.empty())
                    {
                        const std::int64_t node = pending.back();
                        pending.pop_back();
                        for (const std::int64_t predecessor : predecessors[node])
                        {
                            if (loop.nodes.insert(predecessor).second &&
                                predecessor != target)
                            {
                                pending.push_back(predecessor);
                            }
                        }
                    }
                }
            }

            for (auto& [header, loop] : loops)
            {
                std::unordered_set<std::int64_t> exits;
                for (const std::int64_t node : loop.nodes)
                {
                    for (const std::int64_t successor :
                         successorsOf(blocks.at(node)))
                    {
                        if (!loop.nodes.contains(successor))
                            exits.insert(successor);
                    }
                    if (node == header)
                        continue;
                    for (const std::int64_t predecessor : predecessors[node])
                    {
                        if (!loop.nodes.contains(predecessor))
                            return std::nullopt;
                    }
                }
                if (exits.size() > 1)
                    return std::nullopt;
                if (!exits.empty())
                    loop.exit = *exits.begin();
            }
            for (auto left = loops.begin(); left != loops.end(); ++left)
            {
                for (auto right = std::next(left); right != loops.end(); ++right)
                {
                    bool intersects = false;
                    bool leftContainsRight = true;
                    bool rightContainsLeft = true;
                    for (const std::int64_t node : left->second.nodes)
                    {
                        intersects |= right->second.nodes.contains(node);
                        rightContainsLeft &= right->second.nodes.contains(node);
                    }
                    for (const std::int64_t node : right->second.nodes)
                        leftContainsRight &= left->second.nodes.contains(node);
                    if (intersects && !leftContainsRight && !rightContainsLeft)
                        return std::nullopt;
                }
            }

            std::ostringstream body;
            std::size_t emittedSteps = 0;
            const std::size_t maximumSteps = blocks.size() * 32 + 32;
            std::function<bool(std::int64_t, std::optional<std::int64_t>,
                std::size_t, std::unordered_set<std::int64_t>&)> emitNode;
            std::function<bool(std::int64_t, std::optional<std::int64_t>,
                std::size_t, std::unordered_set<std::int64_t>&)> emitEdge;

            emitEdge = [&](std::int64_t successor,
                           std::optional<std::int64_t> currentLoop,
                           std::size_t indent,
                           std::unordered_set<std::int64_t>& active) {
                const std::string padding(indent, ' ');
                if (currentLoop)
                {
                    const NaturalLoopRegion& loop = loops.at(*currentLoop);
                    if (successor == *currentLoop)
                    {
                        body << padding << "continue\n";
                        return true;
                    }
                    if (!loop.nodes.contains(successor))
                    {
                        if (loop.exit && successor == *loop.exit)
                        {
                            body << padding << "break\n";
                            return true;
                        }
                        return false;
                    }
                }
                return emitNode(successor, currentLoop, indent, active);
            };

            emitNode = [&](std::int64_t vpc,
                           std::optional<std::int64_t> currentLoop,
                           std::size_t indent,
                           std::unordered_set<std::int64_t>& active) {
                if (++emittedSteps > maximumSteps || !blocks.contains(vpc))
                    return false;
                if (const auto loop = loops.find(vpc);
                    loop != loops.end() && (!currentLoop || *currentLoop != vpc))
                {
                    const std::string padding(indent, ' ');
                    body << padding << "while true do\n";
                    if (!emitNode(vpc, vpc, indent + 2, active))
                        return false;
                    body << padding << "end\n";
                    if (loop->second.exit)
                        return emitEdge(*loop->second.exit, currentLoop, indent, active);
                    return true;
                }
                if (!active.insert(vpc).second)
                    return false;

                const Block& block = blocks.at(vpc);
                const std::string padding(indent, ' ');
                for (const std::string& statement : block.statements)
                {
                    if (!statement.empty())
                        body << padding << statement << ";\n";
                }
                bool ok = true;
                if (block.returns)
                {
                    body << padding << (block.returnStatement.empty()
                        ? std::string{"return"}
                        : block.returnStatement) << '\n';
                }
                else if (!block.condition.empty() && block.trueSuccessor &&
                    block.falseSuccessor)
                {
                    body << padding << "if " << block.condition << " then\n";
                    ok = emitEdge(*block.trueSuccessor, currentLoop,
                        indent + 2, active);
                    body << padding << "else\n";
                    ok = emitEdge(*block.falseSuccessor, currentLoop,
                        indent + 2, active) && ok;
                    body << padding << "end\n";
                }
                else
                {
                    const std::vector<std::int64_t> successors =
                        successorsOf(block);
                    if (successors.empty())
                        body << padding << "return\n";
                    else
                        ok = emitEdge(successors.front(), currentLoop,
                            indent, active);
                }
                active.erase(vpc);
                return ok;
            };

            std::unordered_set<std::int64_t> active;
            if (!emitNode(entry, std::nullopt, baseIndent, active))
                return std::nullopt;
            return body.str();
        };

        std::ostringstream ir;
        ir << "Custom Luau VM semantic IR\n"
           << "profile: " << luaVmProfileName(result.detectedProfile) << '\n'
           << "trace_instructions: " << instructions << '\n'
           << "table_accesses: " << vmTableAccesses.size() << "\n\n";
        bool needsUnresolvedNative = false;
        for (const auto& functionBlocks : blocksByFunction)
        {
            for (const auto& [vpc, block] : functionBlocks)
            {
                (void)vpc;
                if (block.condition.find("external_c_unresolved") != std::string::npos)
                    needsUnresolvedNative = true;
                for (const std::string& statement : block.statements)
                {
                    if (statement.find("external_c_unresolved") != std::string::npos)
                        needsUnresolvedNative = true;
                }
            }
        }
        // A recovered closure belongs to the function that created it unless
        // concrete creation sites prove that it is shared by multiple scopes.
        // Shared/ambiguous closures are promoted to main.  This mirrors Luau's
        // lexical prototype tree while keeping sibling names predeclarable for
        // recursion and cross-references.
        std::vector<std::optional<std::size_t>> lexicalParent(functions.size());
        std::vector<bool> ambiguousLexicalParent(functions.size(), false);
        for (const auto& [identity, site] : recoveredClosureSites)
        {
            (void)identity;
            if (site.targetFunctionIndex == 0 ||
                site.targetFunctionIndex == site.parentFunctionIndex)
            {
                continue;
            }
            std::optional<std::size_t>& parent =
                lexicalParent[site.targetFunctionIndex];
            if (!parent)
                parent = site.parentFunctionIndex;
            else if (*parent != site.parentFunctionIndex)
                ambiguousLexicalParent[site.targetFunctionIndex] = true;
        }
        for (std::size_t functionIndex = 1;
             functionIndex < functions.size();
             ++functionIndex)
        {
            if (ambiguousLexicalParent[functionIndex] ||
                !lexicalParent[functionIndex])
            {
                lexicalParent[functionIndex] = 0;
            }
            std::unordered_set<std::size_t> visited{functionIndex};
            std::optional<std::size_t> ancestor = lexicalParent[functionIndex];
            while (ancestor && *ancestor != 0)
            {
                if (*ancestor >= functions.size() ||
                    !visited.insert(*ancestor).second)
                {
                    lexicalParent[functionIndex] = 0;
                    break;
                }
                ancestor = lexicalParent[*ancestor];
            }
        }
        std::vector<std::vector<std::size_t>> lexicalChildren(functions.size());
        for (std::size_t functionIndex = 1;
             functionIndex < functions.size();
             ++functionIndex)
        {
            lexicalChildren[*lexicalParent[functionIndex]].push_back(functionIndex);
        }
        for (std::vector<std::size_t>& children : lexicalChildren)
        {
            std::sort(children.begin(), children.end(),
                [&](std::size_t left, std::size_t right) {
                    return functions[left].firstInstruction <
                        functions[right].firstInstruction;
                });
        }
        std::vector<std::vector<std::size_t>>
            unexecutedClosuresByParent(functions.size());
        for (std::size_t closureIndex = 0;
             closureIndex < unexecutedClosures.size();
             ++closureIndex)
        {
            const std::size_t parent =
                unexecutedClosures[closureIndex].lexicalParent < functions.size()
                ? unexecutedClosures[closureIndex].lexicalParent
                : 0;
            unexecutedClosuresByParent[parent].push_back(closureIndex);
        }
        std::ostringstream source;
        if (needsUnresolvedNative)
            source << "local function external_c_unresolved(...) return nil end\n";
        if (usesClosureFactory)
        {
            source << "local vm_main_thread = {}\n"
                      "local vm_closure_contexts = {}\n"
                      "local function vm_closure_thread_context()\n"
                      "local thread = coroutine.running() or vm_main_thread\n"
                      "local contexts = vm_closure_contexts[thread]\n"
                      "if contexts == nil then contexts = {}; vm_closure_contexts[thread] = contexts end\n"
                      "return contexts\n"
                      "end\n"
                      "local function vm_get_closure_captures(slot)\n"
                      "local context = vm_closure_thread_context()[slot]\n"
                      "return context and context.registers or {}\n"
                      "end\n"
                      "local function vm_get_closure_cells(slot)\n"
                      "local context = vm_closure_thread_context()[slot]\n"
                      "return context and context.cells or {}\n"
                      "end\n"
                      "local function vm_make_closure(slot, fn, parent_registers, parent_cells, cell_sources)\n"
                      "local captures = {}\n"
                      "for key, value in pairs(parent_registers) do captures[key] = value end\n"
                      "local cells = parent_cells or {}\n"
                      "if cell_sources ~= nil then\n"
                      "for cell, source in pairs(cell_sources) do\n"
                      "if cells[cell] == nil then\n"
                      "local value = parent_registers[source.register]\n"
                      "if value == nil and source.has_initial then value = source.initial end\n"
                      "cells[cell] = { value = value }\n"
                      "end\n"
                      "end\n"
                      "end\n"
                      "return function(...)\n"
                      "local contexts = vm_closure_thread_context()\n"
                      "local previous = contexts[slot]\n"
                      "contexts[slot] = { registers = captures, cells = cells }\n"
                      "local results = table.pack(fn(...))\n"
                      "contexts[slot] = previous\n"
                      "return table.unpack(results, 1, results.n)\n"
                      "end\n"
                      "end\n";
        }
        if (!functions.empty())
            source << "local " << functions.front().name << '\n';

        std::vector<bool> emittedFunction(functions.size(), false);
        std::function<void(std::size_t, std::size_t)> emitFunction;
        emitFunction = [&](std::size_t functionIndex, std::size_t depth) {
            if (functionIndex >= functions.size() || emittedFunction[functionIndex])
                return;
            emittedFunction[functionIndex] = true;
            VmFunction& function = functions[functionIndex];
            auto& blocks = blocksByFunction[functionIndex];
            const std::string definitionIndent(depth * 2, ' ');
            const std::string bodyIndent((depth + 1) * 2, ' ');
            const std::string blockIndent((depth + 2) * 2, ' ');
            const std::string statementIndent((depth + 3) * 2, ' ');
            const std::string irIndent(depth * 2, ' ');
            const EncodedLuraphPrototype* encodedPrototype =
                functionIndex < encodedLuraphPrototypeByFunction.size()
                ? encodedLuraphPrototypeByFunction[functionIndex]
                : nullptr;

            ++result.virtualFunctions;
            result.virtualInstructions += blocks.size();
            ir << irIndent << "function " << function.name
               << " stream=" << fingerprintText(function.instructionStream)
               << " frames=" << function.frames.size()
               << " lexical_depth=" << depth;
            if (functionIndex != 0 && lexicalParent[functionIndex])
                ir << " parent=" << functions[*lexicalParent[functionIndex]].name;
            if (encodedPrototype)
                ir << " encoded_instructions=" <<
                    encodedPrototype->instructions.size();
            ir << '\n';

            if (encodedPrototype)
            {
                static constexpr std::array<std::string_view, 7> columnNames{
                    "W", "r", "U", "n", "k", "F", "line",
                };
                for (const EncodedLuraphInstruction& instruction :
                     encodedPrototype->instructions)
                {
                    ir << irIndent << "  encoded " <<
                        instruction.programCounter << " opcode=" <<
                        literalFromIdentity(instruction.opcode.valueIdentity,
                            storedString(instruction.opcode.valueTextId)) <<
                        " observed_in_trace=" <<
                        (observedVirtualProgramCounters[functionIndex].contains(
                                instruction.programCounter)
                            ? "true" : "false");
                    for (std::size_t columnIndex = 0;
                         columnIndex < instruction.columns.size();
                         ++columnIndex)
                    {
                        if (!instruction.columns[columnIndex])
                            continue;
                        const VmTableAccess& value =
                            *instruction.columns[columnIndex];
                        ir << ' ' << columnNames[columnIndex] << '=' <<
                            escapeText(literalFromIdentity(value.valueIdentity,
                                storedString(value.valueTextId)), 160);
                    }
                    ir << '\n';
                }
            }

            source << definitionIndent << function.name << " = function(...)\n";
            const std::vector<std::size_t>& children = lexicalChildren[functionIndex];
            const std::vector<std::size_t>& unresolvedChildren =
                unexecutedClosuresByParent[functionIndex];
            if (!children.empty() || !unresolvedChildren.empty())
            {
                source << bodyIndent << "local ";
                bool firstDeclaration = true;
                for (std::size_t child : children)
                {
                    if (!firstDeclaration)
                        source << ", ";
                    source << functions[child].name;
                    firstDeclaration = false;
                }
                for (std::size_t closureIndex : unresolvedChildren)
                {
                    if (!firstDeclaration)
                        source << ", ";
                    source << unexecutedClosures[closureIndex].name;
                    firstDeclaration = false;
                }
                source << '\n';
                for (std::size_t child : children)
                    emitFunction(child, depth + 1);
                for (std::size_t closureIndex : unresolvedChildren)
                {
                    const UnexecutedClosureReference& closure =
                        unexecutedClosures[closureIndex];
                    const auto encoded = encodedLuraphPrototypes.find(
                        closure.identity);
                    const std::size_t encodedInstructionCount =
                        encoded == encodedLuraphPrototypes.end()
                        ? 0
                        : encoded->second.instructions.size();
                    const StaticallyLoweredLuraphPrototype* lowered =
                        validatedStaticLowering(closure);
                    source << bodyIndent << closure.name << " = function(...)\n";
                    if (lowered)
                    {
                        source << blockIndent << "local registers = {}\n"
                               << blockIndent << "local arguments = {...}\n"
                               << blockIndent <<
                                    "for index = 1, select(\"#\", ...) do "
                                    "registers[index] = arguments[index] end\n"
                               << blockIndent <<
                                    "local vm_captures = "
                                    "vm_get_closure_captures(" <<
                                    unexecutedClosureRuntimeSlots[closureIndex] <<
                                    ")\n";
                        if (!lowered->requiredCaptureCells.empty())
                        {
                            source << blockIndent <<
                                "local vm_parent_cells = "
                                "vm_get_closure_cells(" <<
                                unexecutedClosureRuntimeSlots[closureIndex] <<
                                ")\n";
                        }
                        for (const std::string& statement :
                             lowered->statements)
                        {
                            source << blockIndent << statement << ";\n";
                        }
                        source << blockIndent <<
                            lowered->returnStatement << '\n';
                    }
                    else
                    {
                        source << blockIndent <<
                            "error(\"dormant virtual closure " <<
                            closure.name << " retained " <<
                            encodedInstructionCount <<
                            " encoded instruction(s), but this path was not "
                            "concretely executed\", 0)\n";
                    }
                    source << bodyIndent << "end\n";
                    ir << irIndent << "  function " << closure.name <<
                        " parent=" << function.name <<
                        " encoded_only=true encoded_instructions=" <<
                        encodedInstructionCount << " statically_lowered=" <<
                        (lowered ? "true" : "false") << '\n';
                    if (encoded != encodedLuraphPrototypes.end())
                    {
                        static constexpr std::array<std::string_view, 7>
                            columnNames{
                                "W", "r", "U", "n", "k", "F", "line",
                            };
                        for (const EncodedLuraphInstruction& instruction :
                             encoded->second.instructions)
                        {
                            ir << irIndent << "    encoded " <<
                                instruction.programCounter << " opcode=" <<
                                literalFromIdentity(
                                    instruction.opcode.valueIdentity,
                                    storedString(
                                        instruction.opcode.valueTextId));
                            for (std::size_t columnIndex = 0;
                                 columnIndex < instruction.columns.size();
                                 ++columnIndex)
                            {
                                if (!instruction.columns[columnIndex])
                                    continue;
                                const VmTableAccess& value =
                                    *instruction.columns[columnIndex];
                                ir << ' ' << columnNames[columnIndex] << '=' <<
                                    escapeText(literalFromIdentity(
                                        value.valueIdentity,
                                        storedString(value.valueTextId)), 160);
                            }
                            ir << '\n';
                        }
                    }
                    if (lowered)
                    {
                        for (const std::string& statement :
                             lowered->statements)
                        {
                            ir << irIndent << "    lowered " << statement <<
                                '\n';
                        }
                        ir << irIndent << "    lowered " <<
                            lowered->returnStatement << '\n';
                    }
                    ir << irIndent << "  end\n";
                    ++result.virtualFunctions;
                    result.virtualInstructions += encodedInstructionCount;
                }
            }

            const StaticallyLoweredLuraphPrototype* executedLowering =
                children.empty() && unresolvedChildren.empty()
                ? executedStaticLowerings[functionIndex]
                : nullptr;
            if (executedLowering)
            {
                source << bodyIndent << "local registers = {}\n"
                       << bodyIndent << "local arguments = {...}\n"
                       << bodyIndent << (function.columnar
                            ? "for index = 1, select(\"#\", ...) do registers[index] = arguments[index] end\n"
                            : "for index = 1, select(\"#\", ...) do registers[index - 1] = arguments[index] end\n")
                       << bodyIndent <<
                            "local vm_captures = vm_get_closure_captures(" <<
                            (functionIndex + 1) << ")\n"
                       << bodyIndent <<
                            "local vm_parent_cells = vm_get_closure_cells(" <<
                            (functionIndex + 1) << ")\n";
                for (const std::string& statement :
                     executedLowering->statements)
                {
                    source << bodyIndent << statement << ";\n";
                    ir << irIndent << "  lowered " << statement << '\n';
                }
                source << bodyIndent << executedLowering->returnStatement << '\n'
                       << definitionIndent << "end\n";
                ir << irIndent << "  lowered " <<
                    executedLowering->returnStatement << '\n'
                   << irIndent << "end\n\n";
                ++staticallyLoweredExecutedFunctions;
                return;
            }

            source << bodyIndent << "local registers = {}\n"
                   << bodyIndent << "local arguments = {...}\n";
            if (usesClosureFactory)
                source << bodyIndent << "local vm_shared_cells = {}\n";
            if (functionUsesClosureContext[functionIndex])
            {
                source << bodyIndent << "local vm_captures = vm_get_closure_captures(" <<
                    (functionIndex + 1) << ")\n";
            }
            if (functionUsesParentCaptureCells[functionIndex])
            {
                source << bodyIndent <<
                    "local vm_parent_cells = vm_get_closure_cells(" <<
                    (functionIndex + 1) << ")\n";
            }
            if (functionUsesIteratorState[functionIndex])
            {
                source << bodyIndent << "local vm_iterator_states = {}\n"
                       << bodyIndent << "local function vm_iterator_call(slot, fn, state, control)\n"
                       << blockIndent << "local iterator = vm_iterator_states[slot]\n"
                       << blockIndent << "if iterator == nil then iterator = {state = state, control = control}; vm_iterator_states[slot] = iterator end\n"
                       << blockIndent << "local results = table.pack(fn(iterator.state, iterator.control))\n"
                       << blockIndent << "iterator.control = results[1]\n"
                       << blockIndent << "if results[1] == nil then vm_iterator_states[slot] = nil end\n"
                       << blockIndent << "return table.unpack(results, 1, results.n)\n"
                       << bodyIndent << "end\n";
            }
            if (functionUsesRecurrenceState[functionIndex])
                source << bodyIndent << "local vm_recurrence_states = {}\n";
            source << bodyIndent << (function.columnar
                ? "for index = 1, select(\"#\", ...) do registers[index] = arguments[index] end\n"
                : "for index = 1, select(\"#\", ...) do registers[index - 1] = arguments[index] end\n");
            for (const auto& [key, value] : initialRegistersByFunction[functionIndex])
            {
                source << bodyIndent << "if registers[" << key
                       << "] == nil then registers[" << key << "] = "
                       << value << " end\n";
            }
            if (blocks.empty())
            {
                source << bodyIndent << "return\n"
                       << definitionIndent << "end\n";
                ir << irIndent << "end\n\n";
                return;
            }
            for (const auto& [vpc, block] : blocks)
            {
                ir << irIndent << "  block " << vpc;
                if (!block.opcode.empty())
                    ir << " opcode=" << escapeText(block.opcode);
                ir << '\n';
                for (const std::string& statement : block.statements)
                {
                    if (!statement.empty())
                        ir << irIndent << "    " << statement << '\n';
                }
                if (block.returns)
                {
                    ir << irIndent << "    " << (block.returnStatement.empty()
                        ? std::string{"return"}
                        : block.returnStatement) << '\n';
                }
                else if (!block.condition.empty() && block.trueSuccessor &&
                    block.falseSuccessor)
                {
                    ir << irIndent << "    branch " << block.condition << " ? "
                       << *block.trueSuccessor << " : " << *block.falseSuccessor
                       << '\n';
                }
                else if (block.successors.size() == 1)
                {
                    ir << irIndent << "    jump " << *block.successors.begin() << '\n';
                }
                else if (!block.successors.empty())
                {
                    ir << irIndent << "    observed_jump " << *std::min_element(
                        block.successors.begin(), block.successors.end()) << '\n';
                }
            }
            if (const std::optional<std::string> structured =
                    structuredFunctionBody(functionIndex, (depth + 1) * 2))
            {
                source << *structured
                       << definitionIndent << "end\n";
                ++structurallyEmittedFunctions;
                ir << irIndent << "end\n\n";
                return;
            }
            source << bodyIndent << "local virtual_pc = "
                   << function.entryVpc.value_or(blocks.begin()->first) << "\n"
                   << bodyIndent << "while virtual_pc ~= nil do\n";
            bool firstBlock = true;
            for (auto& [vpc, block] : blocks)
            {
                source << blockIndent << (firstBlock ? "if " : "elseif ")
                       << "virtual_pc == " << vpc << " then\n";
                firstBlock = false;
                for (const std::string& statement : block.statements)
                {
                    if (statement.empty())
                        continue;
                    source << statementIndent << statement << ";\n";
                }
                if (block.returns)
                {
                    const std::string& returned = block.returnStatement.empty()
                        ? std::string{"return"}
                        : block.returnStatement;
                    source << statementIndent << returned << '\n';
                }
                if (!block.returns)
                {
                    if (!block.condition.empty() && block.trueSuccessor && block.falseSuccessor)
                    {
                        source << statementIndent << "if " << block.condition
                               << " then virtual_pc = " << *block.trueSuccessor
                               << " else virtual_pc = " << *block.falseSuccessor
                               << " end\n";
                    }
                    else if (block.successors.size() == 1)
                    {
                        const std::int64_t successor = *block.successors.begin();
                        source << statementIndent << "virtual_pc = " << successor << '\n';
                    }
                    else if (!block.successors.empty())
                    {
                        const std::int64_t successor = *std::min_element(
                            block.successors.begin(), block.successors.end());
                        source << statementIndent << "virtual_pc = " << successor << '\n';
                    }
                    else
                        source << statementIndent << "virtual_pc = nil\n";
                }
            }
            source << blockIndent << "else\n"
                   << statementIndent << "return\n"
                   << blockIndent << "end\n"
                   << bodyIndent << "end\n"
                   << definitionIndent << "end\n";
            ir << irIndent << "end\n\n";
        };
        if (!functions.empty())
        {
            emitFunction(0, 0);
            source << "return " << functions.front().name << "(...)\n";
        }
        // Straight-line coalescing changes representation, not the number of
        // recovered guest instructions.  Preserve that public/audit count.
        result.virtualInstructions += coalescedLinearBlocks;

        if (result.virtualFunctions == 0 || result.virtualInstructions == 0)
        {
            result.error = "interpreter candidates were found, but no complete virtual instruction epochs survived";
            return result;
        }

        result.source = source.str();
        result.semanticIr = ir.str();
        std::size_t encodedPrototypeInstructions = 0;
        for (const auto& [identity, prototype] : encodedLuraphPrototypes)
        {
            (void)identity;
            encodedPrototypeInstructions += prototype.instructions.size();
        }
        std::size_t encodedDormantInstructions = 0;
        std::size_t staticallyLoweredDormantClosures = 0;
        for (const UnexecutedClosureReference& closure : unexecutedClosures)
        {
            if (const auto encoded = encodedLuraphPrototypes.find(closure.identity);
                encoded != encodedLuraphPrototypes.end())
            {
                encodedDormantInstructions += encoded->second.instructions.size();
            }
            if (validatedStaticLowering(closure))
                ++staticallyLoweredDormantClosures;
        }
        std::size_t attachedEncodedInstructions = encodedDormantInstructions;
        std::size_t observedEncodedInstructions = 0;
        for (std::size_t functionIndex = 0;
             functionIndex < encodedLuraphPrototypeByFunction.size();
             ++functionIndex)
        {
            const EncodedLuraphPrototype* prototype =
                encodedLuraphPrototypeByFunction[functionIndex];
            if (!prototype)
                continue;
            attachedEncodedInstructions += prototype->instructions.size();
            for (const EncodedLuraphInstruction& instruction :
                 prototype->instructions)
            {
                if (observedVirtualProgramCounters[functionIndex].contains(
                        instruction.programCounter))
                {
                    ++observedEncodedInstructions;
                }
            }
        }
        std::ostringstream report;
        report << "Custom Luau VM devirtualization report\n"
               << "requested_profile: " << luaVmProfileName(requestedProfile) << '\n'
               << "detected_profile: " << luaVmProfileName(result.detectedProfile) << '\n'
               << "traced_instructions: " << result.tracedInstructions << '\n'
               << "table_accesses: " << result.tableAccesses << '\n'
               << "interpreter_frames: " << interpreterFrames.size() << '\n'
               << "virtual_functions: " << result.virtualFunctions << '\n'
               << "virtual_instructions: " << result.virtualInstructions << '\n'
               << "virtual_register_reads: " << result.virtualRegisterReads << '\n'
               << "virtual_register_writes: " << result.virtualRegisterWrites << '\n'
               << "retained_calls: " << result.retainedCalls << '\n'
               << "retained_branches: " << result.retainedBranches << '\n'
               << "file_spill_used: " << (result.usedFileSpill ? "true" : "false") << '\n'
               << "spill_used_bytes: " << result.spillUsedBytes << '\n'
               << "spill_mapped_bytes: " << result.spillMappedBytes << '\n'
               << "coverage: concrete executed paths only; unexecuted virtual branches are not invented\n";
        report << "payload_boundary_frame: " << payloadBoundaryFrame << '\n'
               << "payload_boundary_instruction: " << payloadBoundaryInstruction << '\n'
               << "payload_boundary_gap: " << payloadBoundaryGap << '\n'
               << "short_payload_frames: " << shortPayloadFrames << '\n'
               << "closure_capture_records: " << vmClosureCaptures.size() << '\n'
               << "captured_table_snapshot_slots: " <<
                    vmCapturedTableSlots.size() << '\n'
               << "shared_capture_cells: " <<
                    (luraphCaptureCells.size() - 1) << '\n'
               << "matched_closure_captures: " << matchedClosureCaptures << '\n'
               << "recovered_capture_slots: " << recoveredCaptureSlots << '\n'
               << "recovered_mutable_capture_slots: " <<
                    recoveredMutableCaptureSlots << '\n'
               << "named_unexecuted_closures: " << unexecutedClosures.size() << '\n'
               << "encoded_luraph_prototypes: " <<
                    encodedLuraphPrototypes.size() << '\n'
               << "encoded_luraph_instructions: " <<
                    encodedPrototypeInstructions << '\n'
               << "attached_encoded_instructions: " <<
                    attachedEncodedInstructions << '\n'
               << "observed_encoded_instructions: " <<
                    observedEncodedInstructions << '\n'
               << "encoded_dormant_instructions: " <<
                    encodedDormantInstructions << '\n'
               << "statically_lowered_dormant_closures: " <<
                    staticallyLoweredDormantClosures << '\n'
               << "statically_lowered_executed_functions: " <<
                    staticallyLoweredExecutedFunctions << '\n'
               << "collapsed_anonymous_table_factories: " <<
                    collapsedAnonymousTableFactories << '\n'
               << "removed_dead_scratch_table_writes: " <<
                    removedDeadScratchTableWrites << '\n'
               << "removed_dead_register_assignments: " <<
                    removedDeadRegisterAssignments << '\n'
               << "collapsed_trampoline_blocks: " <<
                    collapsedTrampolineBlocks << '\n'
               << "pruned_unreachable_blocks: " <<
                    prunedUnreachableBlocks << '\n'
               << "coalesced_linear_blocks: " <<
                    coalescedLinearBlocks << '\n'
               << "structurally_emitted_functions: " <<
                    structurallyEmittedFunctions << '\n'
               << "matched_wrapper_calls: " << matchedWrapperCalls << '\n'
               << "matched_virtual_closures: " << recoveredFunctionByClosure.size() << '\n'
               << "deferred_native_calls: " << vmNativeCalls.size() << '\n'
               << "selected_deferred_native_calls: " <<
                    selectedDeferredNativeCalls.size() << '\n'
               << "observed_argument_transport_mappings: " <<
                    observedTransportMappings << '\n'
               << "virtual_argument_frames: " << virtualCallByFrame.size() << '\n'
               << "selected_parent_lua_calls: " << selectedParentLuaCalls << '\n'
               << "vreg_origin_lua_calls: " << vregOriginLuaCalls << '\n'
               << "mapped_closure_lua_calls: " << mappedClosureLuaCalls << '\n';
        for (const auto& [upvalueIndex, count] :
             instructionStreamCaptureUpvalues)
        {
            report << "instruction_stream_capture_upvalue[" << upvalueIndex <<
                "]: " << count << '\n';
        }
        for (const UnexecutedClosureReference& closure : unexecutedClosures)
        {
            report << "unexecuted_closure[" << closure.name << "]: identity=" <<
                fingerprintText(closure.identity) << " lexical_parent=" <<
                (closure.lexicalParent + 1) << " shared_parent=" <<
                (closure.sharedParent ? "true" : "false");
            if (const auto captures = captureRecordsByClosure.find(closure.identity);
                captures != captureRecordsByClosure.end())
            {
                std::unordered_set<std::string> uniqueCaptures;
                for (const VmClosureCaptureRecord& capture : captures->second)
                {
                    std::string key = std::to_string(capture.upvalueIndex);
                    if (capture.upvalueNameId != 0)
                    {
                        key += '(';
                        key += storedString(capture.upvalueNameId);
                        key += ')';
                    }
                    key += ':' + fingerprintText(capture.capturedIdentity);
                    if (uniqueCaptures.size() < 16)
                        uniqueCaptures.insert(key);
                }
                report << " captures=" << uniqueCaptures.size();
                for (const std::string& capture : uniqueCaptures)
                    report << ' ' << capture;
            }
            else
                report << " captures=0";
            if (const auto bindings = luraphParentCaptureRegisters.find(
                    closure.identity);
                bindings != luraphParentCaptureRegisters.end())
            {
                report << " parent_capture_registers=" <<
                    bindings->second.size();
                for (const auto& [captureIndex, parentRegister] :
                     bindings->second)
                {
                    report << ' ' << captureIndex << "->" << parentRegister;
                }
                if (const auto parent = luraphParentCaptureFunctions.find(
                        closure.identity);
                    parent != luraphParentCaptureFunctions.end())
                {
                    report << " inferred_parent=" << (parent->second + 1)
                           << " parent_validated=" <<
                        ((!closure.sharedParent &&
                            parent->second == closure.lexicalParent)
                            ? "true" : "false");
                }
            }
            report << '\n';

            const auto captures = captureRecordsByClosure.find(closure.identity);
            if (captures == captureRecordsByClosure.end())
                continue;
            std::map<std::uint16_t, ValueFingerprint> tableByUpvalue;
            std::unordered_set<std::string> ambiguousTableCaptures;
            for (const VmClosureCaptureRecord& capture : captures->second)
            {
                if (capture.capturedIdentity.type != LUA_TTABLE)
                    continue;
                auto [known, inserted] = tableByUpvalue.try_emplace(
                    capture.upvalueIndex, capture.capturedIdentity);
                if (!inserted && known->second != capture.capturedIdentity)
                {
                    ambiguousTableCaptures.insert(
                        std::to_string(capture.upvalueIndex));
                }
            }
            for (const auto& [upvalueIndex, tableIdentity] : tableByUpvalue)
            {
                if (ambiguousTableCaptures.contains(
                        std::to_string(upvalueIndex)))
                {
                    report << "  captured_table[u" << upvalueIndex <<
                        "]: ambiguous\n";
                    continue;
                }
                const auto state = capturedTableStates.find(tableIdentity);
                if (state == capturedTableStates.end())
                {
                    report << "  captured_table[u" << upvalueIndex <<
                        "]: slots=0\n";
                    continue;
                }
                std::size_t nonNilSlots = 0;
                for (const auto& [key, value] : state->second.slots)
                {
                    (void)key;
                    if (value.valueIdentity.type != LUA_TNIL)
                        ++nonNilSlots;
                }
                report << "  captured_table[u" << upvalueIndex <<
                    "]: identity=" << fingerprintText(tableIdentity) <<
                    " slots=" << nonNilSlots << " reads=" <<
                    state->second.reads << " writes=" << state->second.writes <<
                    " snapshots=" << state->second.snapshots;
                std::size_t reportedSlots = 0;
                for (const auto& [key, value] : state->second.slots)
                {
                    if (value.valueIdentity.type == LUA_TNIL ||
                        reportedSlots >= 64)
                    {
                        continue;
                    }
                    report << ' ' << key << '=' << escapeText(
                        literalFromIdentity(value.valueIdentity,
                            storedString(value.valueTextId)), 120);
                    ++reportedSlots;
                }
                if (reportedSlots < nonNilSlots)
                    report << " ...";
                report << '\n';
                if (instructionStreamCaptureUpvalue &&
                    upvalueIndex == static_cast<std::uint16_t>(
                        *instructionStreamCaptureUpvalue + 6))
                {
                    for (const auto& [captureIndex, captured] :
                         state->second.slots)
                    {
                        if (captured.valueIdentity.type != LUA_TTABLE)
                            continue;
                        const auto descriptor = capturedTableStates.find(
                            captured.valueIdentity);
                        if (descriptor == capturedTableStates.end())
                            continue;
                        const auto parentSlot =
                            descriptor->second.slots.find(1);
                        const auto parentBank =
                            descriptor->second.slots.find(2);
                        if (parentSlot == descriptor->second.slots.end() ||
                            parentBank == descriptor->second.slots.end())
                        {
                            continue;
                        }
                        report << "    descriptor[" << captureIndex <<
                            "]: parent_register=" <<
                            literalFromIdentity(
                                parentSlot->second.valueIdentity,
                                storedString(
                                    parentSlot->second.valueTextId)) <<
                            " parent_bank=" << fingerprintText(
                                parentBank->second.valueIdentity);
                        if (ambiguousRegisterBankOwners.contains(
                                parentBank->second.valueIdentity))
                        {
                            report << " owner=ambiguous";
                        }
                        else if (const auto owner =
                                     uniqueRegisterBankOwners.find(
                                         parentBank->second.valueIdentity);
                                 owner != uniqueRegisterBankOwners.end())
                        {
                            report << " owner=" << (owner->second + 1);
                        }
                        else
                            report << " owner=unmatched";
                        report << '\n';
                    }
                }
            }
        }
        report << "correlated_virtual_branches: " << correlatedVirtualBranches << '\n'
               << "correlated_branch_diagnostics: " <<
                    correlatedBranchDiagnostics.size() << '\n';
        for (const std::string& diagnostic : correlatedBranchDiagnostics)
            report << "  " << diagnostic << '\n';
        report << "epoch_table_read_identity_matches: " <<
                    epochTableReadIdentityMatches << '\n'
               << "epoch_table_read_interval_matches: " <<
                    epochTableReadIntervalMatches << '\n'
               << "epoch_table_read_internal_rejects: " <<
                    epochTableReadInternalRejects << '\n'
               << "epoch_table_read_receiver_rejects: " <<
                    epochTableReadReceiverRejects << '\n'
               << "epoch_table_read_mappings: " << epochTableReadMappings << '\n'
               << "epoch_table_read_diagnostics: " <<
                    epochTableReadDiagnostics.size() << '\n';
        for (const std::string& diagnostic : epochTableReadDiagnostics)
            report << "  " << diagnostic << '\n';
        report << "observable_frames: " << observableFrames.size() << '\n';
        std::size_t reportedObservableFrames = 0;
        for (std::uint32_t frame : observableFrames)
        {
            if (reportedObservableFrames++ >= 16)
                break;
            report << "observable_frame[" << frame << "]";
            const auto tables = statsByFrame.find(frame);
            if (tables == statsByFrame.end())
            {
                report << ": no_table_accesses\n";
                continue;
            }
            std::vector<std::pair<ValueFingerprint, TableStats>> ranked = tables->second;
            std::sort(ranked.begin(), ranked.end(), [](const auto& left, const auto& right) {
                const std::uint64_t leftScore = left.second.branchUses * 4096 +
                    left.second.numericValueReads * 64 + left.second.reads;
                const std::uint64_t rightScore = right.second.branchUses * 4096 +
                    right.second.numericValueReads * 64 + right.second.reads;
                return leftScore > rightScore;
            });
            report << ": tables=" << ranked.size() << '\n';
            for (std::size_t tableIndex = 0;
                 tableIndex < std::min<std::size_t>(ranked.size(), 8);
                 ++tableIndex)
            {
                const auto& [identity, stats] = ranked[tableIndex];
                report << "  table " << fingerprintText(identity)
                       << " reads=" << stats.reads
                       << " writes=" << stats.writes
                       << " numeric_reads=" << stats.numericReads
                       << " numeric_values=" << stats.numericValueReads
                       << " branch_uses=" << stats.branchUses << '\n';
            }
        }
        for (std::size_t index = 0; index < functions.size(); ++index)
        {
            report << "function[" << index << "]: name=" << functions[index].name
                   << " frames=" << functions[index].frames.size()
                   << " blocks=" << blocksByFunction[index].size()
                   << " register_banks=" << functions[index].registerBanks.size()
                   << " capture_evidence=" << closureCaptureEvidence[index]
                   << " capture_sites=" << captureSlotsByVirtualSite[index].size();
            for (const InterpreterFrame& frame : functions[index].frames)
                report << " frame=" << frame.frameSerial;
            std::size_t reportedBanks = 0;
            for (const ValueFingerprint& registerBank :
                 functions[index].registerBanks)
            {
                if (reportedBanks++ >= 8)
                    break;
                report << " bank=" << fingerprintText(registerBank);
            }
            report << '\n';
        }
        report << "lua_call_events: " << autonomousLuaCalls.size() << '\n';
        std::size_t reportedCallEdges = 0;
        for (const AutonomousLuaCallEvent& call : autonomousLuaCalls)
        {
            const bool parentSelected = functionByFrame.contains(call.frameSerial);
            const bool childSelected = functionByFrame.contains(call.childFrameSerial);
            if ((!parentSelected && !childSelected) || reportedCallEdges++ >= 128)
                continue;
            report << "lua_call: parent_frame=" << call.frameSerial
                   << " child_frame=" << call.childFrameSerial
                   << " parent_selected=" << (parentSelected ? "true" : "false")
                   << " child_selected=" << (childSelected ? "true" : "false")
                   << " parent_tables=" << (statsByFrame.contains(call.frameSerial)
                        ? statsByFrame.at(call.frameSerial).size() : 0)
                   << " child_tables=" << (statsByFrame.contains(call.childFrameSerial)
                        ? statsByFrame.at(call.childFrameSerial).size() : 0)
                   << '\n';
        }
        result.report = report.str();
        Luau::CompileOptions compileOptions;
        compileOptions.optimizationLevel = 1;
        compileOptions.debugLevel = 2;
        const std::string compiled = Luau::compile(result.source, compileOptions);
        if (compiled.empty() || compiled.front() == '\0')
        {
            const std::string diagnostic = compiled.size() > 1 ? compiled.substr(1) : std::string{};
            result.error = diagnostic.empty()
                ? "recovered VM program did not compile"
                : "recovered VM program did not compile: " + diagnostic;
            if (diagnostic.starts_with(':'))
            {
                const std::size_t end = diagnostic.find(':', 1);
                std::uint64_t failedLine = 0;
                const auto parsed = end == std::string::npos
                    ? std::from_chars(diagnostic.data() + 1, diagnostic.data() + diagnostic.size(), failedLine)
                    : std::from_chars(diagnostic.data() + 1, diagnostic.data() + end, failedLine);
                if (parsed.ec == std::errc{} && failedLine != 0)
                {
                    std::istringstream lines(result.source);
                    std::string line;
                    std::uint64_t number = 0;
                    while (std::getline(lines, line))
                    {
                        ++number;
                        if (number + 2 >= failedLine && number <= failedLine + 2)
                            result.error += "\n  " + std::to_string(number) + " | " + line;
                        if (number > failedLine + 2)
                            break;
                    }
                }
            }
            return result;
        }
        result.bytecode.assign(compiled.begin(), compiled.end());

        const LlvmLuauBytecodeOptimizationResult optimized =
            optimizeLuauBytecodeWithLlvm(result.bytecode);
        if (optimized.ok && !optimized.bytecode.empty())
        {
            result.bytecode = optimized.bytecode;
            result.report += "llvm_optimized: true\nllvm_backend: " +
                optimized.llvmLibrary + "\n";
        }
        else
        {
            result.report += "llvm_optimized: false\nllvm_backend: " +
                optimized.error + "\n";
        }

        // The public source artifact must describe the post-LLVM bytecode, not
        // the pre-optimization reconstruction used to feed the lowering pass.
        // Medal also restores ordinary lexical if/loop/function syntax where
        // the optimized CFG is reducible.  Keep the executable reconstruction
        // only as a fallback when the final decompiler rejects the local
        // bytecode or produces source that does not compile.
        medal::DecompileOptions decompileOptions;
        decompileOptions.format = medal::BytecodeFormat::Luau;
        decompileOptions.output_mode = medal::OutputMode::Decompiled;
        decompileOptions.luau_opcode_key = 1;
        decompileOptions.include_banner = false;
        decompileOptions.include_diagnostics_as_comments = false;
        decompileOptions.include_instruction_comments = false;
        decompileOptions.preserve_debug_names = true;
        decompileOptions.prefer_structured_control_flow = true;
        decompileOptions.allow_state_machine_fallback = false;
        decompileOptions.strict = false;
        decompileOptions.limits.max_input_bytes = std::max(
            decompileOptions.limits.max_input_bytes, result.bytecode.size());
        const std::size_t physicalInstructionLimit =
            result.bytecode.size() / sizeof(std::uint32_t) +
            (result.bytecode.size() % sizeof(std::uint32_t) != 0 ? 1u : 0u);
        decompileOptions.limits.max_instructions_per_function = std::max(
            decompileOptions.limits.max_instructions_per_function,
            physicalInstructionLimit);
        decompileOptions.limits.max_constants_per_function = std::max(
            decompileOptions.limits.max_constants_per_function,
            physicalInstructionLimit);
        decompileOptions.limits.max_strings = std::max(
            decompileOptions.limits.max_strings, result.bytecode.size());
        decompileOptions.limits.max_string_bytes = std::max(
            decompileOptions.limits.max_string_bytes, result.bytecode.size());
        decompileOptions.limits.max_total_items = std::max(
            decompileOptions.limits.max_total_items, result.bytecode.size());

        const medal::DecompileResult finalDecompilation = medal::decompile(
            result.bytecode, decompileOptions);
        bool publishedFinalDecompilation = false;
        std::string finalDecompilationRejection;
        if (finalDecompilation.success && !finalDecompilation.source.empty())
        {
            if (finalDecompilation.source.find("__pc") != std::string::npos)
            {
                finalDecompilationRejection =
                    "Medal requested a secondary state-machine fallback";
            }
            else if (finalDecompilation.source.size() >
                std::max<std::size_t>(result.source.size() * 3, 64 * 1024))
            {
                finalDecompilationRejection =
                    "Medal structured output expanded beyond the bounded source ratio";
            }
            else
            {
                const std::string verification = Luau::compile(
                    finalDecompilation.source, compileOptions);
                if (!verification.empty() && verification.front() != '\0')
                {
                    result.source = finalDecompilation.source;
                    publishedFinalDecompilation = true;
                }
                else
                {
                    finalDecompilationRejection =
                        "Medal output did not recompile as Luau";
                }
            }
        }
        else
            finalDecompilationRejection = "Medal could not structure the optimized CFG";
        result.report += "final_source_from_optimized_bytecode: " +
            std::string(publishedFinalDecompilation ? "true\n" : "false\n");
        if (!publishedFinalDecompilation)
        {
            if (!finalDecompilationRejection.empty())
            {
                result.report += "final_decompiler_rejection: " +
                    finalDecompilationRejection + "\n";
            }
            std::size_t reportedDiagnostics = 0;
            for (const medal::Diagnostic& diagnostic :
                 finalDecompilation.diagnostics)
            {
                if (reportedDiagnostics++ == 8)
                    break;
                result.report += "final_decompiler_diagnostic: " +
                    diagnostic.code + ": " + diagnostic.message + "\n";
            }
        }

        result.ok = true;
        return result;
    }

    [[nodiscard]] AutonomousReconstructionResult makeAutonomousReconstruction() const
    {
        AutonomousReconstructionResult result;
        result.totalWriteNodes = registerWriteNodes.empty()
            ? 0
            : static_cast<std::uint64_t>(registerWriteNodes.size() - 1);
        result.triggerCount = autonomousTriggers.size();
        result.branchDepth = config.autonomousBranchDepth;
        result.spillUsedBytes = registerWriteNodes.spillUsedBytes() +
            registerWriteSources.spillUsedBytes() + tableLoadSnapshots.spillUsedBytes();
        result.spillMappedBytes = registerWriteNodes.spillMappedBytes() +
            registerWriteSources.spillMappedBytes() + tableLoadSnapshots.spillMappedBytes();
        result.availableMemoryAtSpill = autonomousSpillController.availableAtSpill();
        result.usedFileSpill = registerWriteNodes.spilled() || registerWriteSources.spilled() ||
            tableLoadSnapshots.spilled();
        if (config.autonomousBranchDepth <= 0)
        {
            result.error = "autonomous reconstruction was not enabled";
            return result;
        }

        auto operationName = [&](std::uint32_t location) {
            if (location == 0 || location >= locations.size())
                return std::string{};
            const LocationKey& key = locations[location];
            std::string text = key.textId < strings.size() ? strings[key.textId] : std::string{};
            if (const std::size_t marker = text.find("@I"); marker != std::string::npos)
                text.resize(marker);
            return text;
        };

        const std::uint64_t writeNodeCount = registerWriteNodes.size();
        std::vector<int> shallowestVisit(
            static_cast<std::size_t>(writeNodeCount),
            -1
        );
        std::vector<std::uint32_t> visitedNodes;
        std::vector<std::uint64_t> allowedInstructionBits(
            static_cast<std::size_t>((instructions + 64u) / 64u),
            0
        );
        std::unordered_set<std::uint64_t> overflowAllowedInstructions;
        auto allowInstruction = [&](std::uint64_t instruction) {
            if (instruction == 0)
                return;
            if (instruction <= instructions)
            {
                allowedInstructionBits[static_cast<std::size_t>(instruction / 64u)] |=
                    std::uint64_t{1} << (instruction % 64u);
            }
            else
                overflowAllowedInstructions.insert(instruction);
        };
        std::unordered_set<std::uint64_t> allowedBytecodeLocations;
        auto allowBytecodeLocation = [&](std::uint32_t functionIndex, std::uint32_t pc) {
            if (functionIndex != std::numeric_limits<std::uint32_t>::max() &&
                pc != std::numeric_limits<std::uint32_t>::max())
            {
                allowedBytecodeLocations.insert(
                    (static_cast<std::uint64_t>(functionIndex) << 32u) | pc
                );
            }
        };
        std::vector<std::uint64_t> eventResultBits(
            static_cast<std::size_t>((writeNodeCount + 63u) / 64u),
            0
        );
        auto markEventResult = [&](std::uint32_t nodeId) {
            if (nodeId != 0 && nodeId < writeNodeCount)
            {
                eventResultBits[static_cast<std::size_t>(nodeId / 64u)] |=
                    std::uint64_t{1} << (nodeId % 64u);
            }
        };
        auto isEventResult = [&](std::uint32_t nodeId) {
            return nodeId != 0 && nodeId < writeNodeCount &&
                (eventResultBits[static_cast<std::size_t>(nodeId / 64u)] &
                    (std::uint64_t{1} << (nodeId % 64u))) != 0;
        };
        struct PendingNode
        {
            std::uint32_t node = 0;
            int branchDepth = 0;
            std::uint32_t expectedLocation = 0;
            std::uint32_t expectedWriteIndex = 0;
        };
        std::vector<PendingNode> pendingNodes;
        auto addRoot = [&](std::uint32_t node) {
            if (node != 0)
                pendingNodes.push_back({node, 0, 0, 0});
        };
        auto queueSource = [&](const RegisterWriteSource& source, int branchDepth) {
            if (source.sourceWriteNode != 0)
            {
                pendingNodes.push_back({
                    source.sourceWriteNode,
                    branchDepth,
                    source.location,
                    source.sourceWriteIndex,
                });
            }
        };
        std::vector<std::uint8_t> retainedTriggers(autonomousTriggers.size(), 0);
        auto activateTrigger = [&](std::size_t index) {
            if (index >= autonomousTriggers.size() || retainedTriggers[index] != 0)
                return false;
            retainedTriggers[index] = 1;
            const AutonomousTrigger& trigger = autonomousTriggers[index];
            allowInstruction(trigger.instruction);
            allowBytecodeLocation(trigger.functionIndex, trigger.programCounter);
            addRoot(trigger.calleeWriteNode);
            addRoot(trigger.receiverWriteNode);
            addRoot(trigger.keyWriteNode);
            for (const AutonomousOperand& argument : trigger.arguments)
                addRoot(argument.writeNode);
            return true;
        };
        for (std::size_t index = 0; index < autonomousTriggers.size(); ++index)
        {
            const AutonomousTrigger& trigger = autonomousTriggers[index];
            for (std::uint32_t node : trigger.resultWriteNodes)
                markEventResult(node);

            activateTrigger(index);
        }

        auto drainPendingNodes = [&]() {
            while (!pendingNodes.empty())
            {
                const PendingNode pending = pendingNodes.back();
                pendingNodes.pop_back();
                const std::uint32_t nodeId = pending.node;
                if (nodeId == 0 || nodeId >= registerWriteNodes.size())
                    continue;
                int& visitedDepth = shallowestVisit[nodeId];
                if (visitedDepth >= 0 && visitedDepth <= pending.branchDepth)
                    continue;

                const RegisterWriteNode node = registerWriteNodes.get(nodeId);
                if (node.destinationWriteIndex == 0)
                {
                    result.error = "autonomous write node " + std::to_string(nodeId) +
                        " has no per-register write index";
                    return false;
                }
                if (pending.expectedWriteIndex != 0 &&
                    (pending.expectedWriteIndex != node.destinationWriteIndex ||
                        pending.expectedLocation != node.destination))
                {
                    result.error = "autonomous write node " + std::to_string(nodeId) +
                        " contains a stale or invalid source-register version";
                    return false;
                }
                if (visitedDepth < 0)
                    visitedNodes.push_back(nodeId);
                visitedDepth = pending.branchDepth;

                bool exactSourceVersions = true;
                forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                    if (!exactSourceVersions || source.sourceWriteNode == 0)
                        return;
                    exactSourceVersions = source.sourceWriteNode < registerWriteNodes.size() &&
                        source.sourceWriteIndex != 0;
                });
                if (!exactSourceVersions)
                {
                    result.error = "autonomous write node " + std::to_string(nodeId) +
                        " contains a stale or invalid source-register version";
                    return false;
                }
                allowInstruction(node.instruction);
                allowBytecodeLocation(node.functionIndex, node.programCounter);

                const bool tableLoad = anyRegisterWriteSource(
                    node,
                    [](const RegisterWriteSource& source) { return source.tableLoadIndex != 0; }
                );
                if (tableLoad)
                {
                    // The edge carrying the concrete table-load snapshot also
                    // points at the exact prior write version of that table
                    // slot. It is the value's main lineage and therefore does
                    // not consume branch depth. Receiver/key/state edges are
                    // partner branches and consume one level as usual.
                    bool slotValueQueued = false;
                    forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                        if (source.sourceWriteNode == 0)
                            return;
                        if (source.tableLoadIndex != 0 && !slotValueQueued)
                        {
                            queueSource(source, pending.branchDepth);
                            slotValueQueued = true;
                        }
                        else if ((source.flags & RegisterWriteSourceStructural) != 0)
                        {
                            queueSource(source, pending.branchDepth);
                        }
                        else if (pending.branchDepth < config.autonomousBranchDepth)
                            queueSource(source, pending.branchDepth + 1);
                    });
                    continue;
                }

                bool mainSourceQueued = false;
                forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                    if (source.sourceWriteNode == 0)
                        return;
                    if ((source.flags & RegisterWriteSourceStructural) != 0)
                    {
                        queueSource(source, pending.branchDepth);
                    }
                    else if (!mainSourceQueued)
                    {
                        queueSource(source, pending.branchDepth);
                        mainSourceQueued = true;
                    }
                    else if (pending.branchDepth < config.autonomousBranchDepth)
                    {
                        queueSource(source, pending.branchDepth + 1);
                    }
                });
            }
            return true;
        };

        if (!drainPendingNodes())
            return result;

        // Close two kinds of mandatory structural dependencies to a fixed
        // point. First, every scope/control instruction in a selected function
        // keeps the exact first/latest register versions used by its check,
        // loop, capture, or return. Second, a selected child prototype keeps
        // the parent CALL and exact closure/table-slot version that invoked it.
        // Either can expose another prototype, so repeat until both sets stop
        // growing.
        while (true)
        {
            std::unordered_set<std::uint32_t> selectedFunctions;
            selectedFunctions.reserve(allowedBytecodeLocations.size());
            for (const std::uint64_t encoded : allowedBytecodeLocations)
                selectedFunctions.insert(static_cast<std::uint32_t>(encoded >> 32u));

            const std::size_t locationsBefore = allowedBytecodeLocations.size();
            const std::size_t visitsBefore = visitedNodes.size();
            for (const auto& [encodedLocation, operands] : autonomousStructuralOperands)
            {
                const std::uint32_t functionIndex =
                    static_cast<std::uint32_t>(encodedLocation >> 32u);
                if (!selectedFunctions.contains(functionIndex))
                    continue;

                allowedBytecodeLocations.insert(encodedLocation);
                for (const AutonomousStructuralOperandVersion& operand : operands)
                {
                    addRoot(operand.firstWriteNode);
                    if (operand.latestWriteNode != operand.firstWriteNode)
                        addRoot(operand.latestWriteNode);
                }
            }
            for (const std::uint32_t childFunction : selectedFunctions)
            {
                const auto childCalls = autonomousLuaCallSites.find(childFunction);
                if (childCalls == autonomousLuaCallSites.end())
                    continue;
                for (const auto& [parentCallLocation, site] : childCalls->second)
                {
                    allowedBytecodeLocations.insert(parentCallLocation);
                    addRoot(site.firstCalleeWriteNode);
                    if (site.latestCalleeWriteNode != site.firstCalleeWriteNode)
                        addRoot(site.latestCalleeWriteNode);
                    addRoot(site.firstSetupWriteNode);
                    if (site.latestSetupWriteNode != site.firstSetupWriteNode)
                        addRoot(site.latestSetupWriteNode);
                }
            }
            if (!drainPendingNodes())
                return result;
            if (locationsBefore == allowedBytecodeLocations.size() &&
                visitsBefore == visitedNodes.size())
            {
                break;
            }
        }

        std::unordered_set<std::uint32_t> selectedFunctionsForCalls;
        selectedFunctionsForCalls.reserve(allowedBytecodeLocations.size());
        for (const std::uint64_t encoded : allowedBytecodeLocations)
            selectedFunctionsForCalls.insert(static_cast<std::uint32_t>(encoded >> 32u));
        std::vector<const AutonomousLuaCallEvent*> retainedLuaCalls;
        retainedLuaCalls.reserve(autonomousLuaCalls.size());
        for (const AutonomousLuaCallEvent& call : autonomousLuaCalls)
        {
            if (call.functionIndex == std::numeric_limits<std::uint32_t>::max() ||
                call.programCounter == std::numeric_limits<std::uint32_t>::max() ||
                !selectedFunctionsForCalls.contains(call.childFunctionIndex))
            {
                continue;
            }
            const std::uint64_t callLocation =
                (static_cast<std::uint64_t>(call.functionIndex) << 32u) |
                call.programCounter;
            if (!allowedBytecodeLocations.contains(callLocation))
                continue;
            allowInstruction(call.instruction);
            retainedLuaCalls.push_back(&call);
        }
        std::stable_sort(
            retainedLuaCalls.begin(),
            retainedLuaCalls.end(),
            [](const AutonomousLuaCallEvent* left, const AutonomousLuaCallEvent* right) {
                return left->instruction < right->instruction;
            }
        );

        result.allowedWriteNodes = visitedNodes.size();
        result.retainedTriggerCount = static_cast<std::uint64_t>(std::count(
            retainedTriggers.begin(), retainedTriggers.end(), std::uint8_t{1}
        ));
        std::vector<std::uint64_t> allowedNodeBits(
            static_cast<std::size_t>((writeNodeCount + 63u) / 64u),
            0
        );
        for (const std::uint32_t nodeId : visitedNodes)
        {
            allowedNodeBits[static_cast<std::size_t>(nodeId / 64u)] |=
                std::uint64_t{1} << (nodeId % 64u);
        }
        shallowestVisit.clear();
        shallowestVisit.shrink_to_fit();
        auto nodeAllowed = [&](std::uint32_t nodeId) {
            return nodeId != 0 && nodeId < writeNodeCount &&
                (allowedNodeBits[static_cast<std::size_t>(nodeId / 64u)] &
                    (std::uint64_t{1} << (nodeId % 64u))) != 0;
        };
        for (std::uint64_t instruction = 1; instruction <= instructions; ++instruction)
        {
            if ((allowedInstructionBits[static_cast<std::size_t>(instruction / 64u)] &
                    (std::uint64_t{1} << (instruction % 64u))) != 0)
            {
                result.allowedInstructions.push_back(instruction);
            }
        }
        result.allowedInstructions.insert(
            result.allowedInstructions.end(),
            overflowAllowedInstructions.begin(),
            overflowAllowedInstructions.end()
        );
        std::sort(result.allowedInstructions.begin(), result.allowedInstructions.end());
        result.allowedBytecodeLocations.assign(
            allowedBytecodeLocations.begin(),
            allowedBytecodeLocations.end()
        );
        std::sort(
            result.allowedBytecodeLocations.begin(),
            result.allowedBytecodeLocations.end()
        );

        // Keep the exact dynamic dependency inventory separate for reporting,
        // then enrich the bytecode carrier with only the executed structural
        // markers belonging to a function that the dependency walk selected.
        // This retains real prototype boundaries, condition checks, loops,
        // captures, and returns without promoting every executed VM function.
        std::unordered_set<std::uint32_t> survivingFunctions;
        std::unordered_set<std::uint64_t> structuredLocations =
            allowedBytecodeLocations;
        for (const std::uint64_t encoded : result.allowedBytecodeLocations)
            survivingFunctions.insert(static_cast<std::uint32_t>(encoded >> 32u));
        for (const std::uint64_t encoded : autonomousStructuralLocations)
        {
            if (survivingFunctions.contains(static_cast<std::uint32_t>(encoded >> 32u)))
                structuredLocations.insert(encoded);
        }
        std::vector<std::uint64_t> orderedStructuredLocations(
            structuredLocations.begin(), structuredLocations.end());
        std::sort(orderedStructuredLocations.begin(), orderedStructuredLocations.end());

        std::vector<LuauObservedBranch> observedBranches;
        observedBranches.reserve(autonomousObservedBranches.size());
        for (const auto& [encoded, flags] : autonomousObservedBranches)
        {
            if (!survivingFunctions.contains(static_cast<std::uint32_t>(encoded >> 32u)))
                continue;
            observedBranches.push_back({
                encoded,
                (flags & 1u) != 0,
                (flags & 2u) != 0,
            });
        }
        std::sort(
            observedBranches.begin(),
            observedBranches.end(),
            [](const LuauObservedBranch& left, const LuauObservedBranch& right) {
                return left.encodedLocation < right.encodedLocation;
            }
        );

        std::vector<std::uint32_t> orderedNodes = std::move(visitedNodes);
        std::sort(orderedNodes.begin(), orderedNodes.end());

        std::vector<const AutonomousTrigger*> orderedEvents;
        orderedEvents.reserve(static_cast<std::size_t>(result.retainedTriggerCount));
        for (std::size_t index = 0; index < autonomousTriggers.size(); ++index)
        {
            if (retainedTriggers[index] != 0)
                orderedEvents.push_back(&autonomousTriggers[index]);
        }
        std::stable_sort(
            orderedEvents.begin(),
            orderedEvents.end(),
            [](const AutonomousTrigger* left, const AutonomousTrigger* right) {
                return left->instruction < right->instruction;
            }
        );

        // A closure can reach a selected operation through a table slot,
        // return value, or copied register long after NEWCLOSURE executed. In
        // those cases the selected edge no longer carries the original
        // LocationKind::Closure location, but it does retain the exact
        // formatted closure identity in its immutable value/snapshot record.
        // Correlate that identity back to its prototype definition before
        // assigning generated names.
        std::unordered_map<std::string_view, std::vector<std::uint32_t>>
            closureLocationsByValue;
        closureLocationsByValue.reserve(autonomousClosureDefinitions.size());
        for (const auto& [sourceLocation, definition] : autonomousClosureDefinitions)
        {
            (void)definition;
            if (sourceLocation == 0 || sourceLocation >= locations.size())
                continue;
            const LocationKey& key = locations[sourceLocation];
            if (key.textId == 0 || key.textId >= strings.size())
                continue;
            closureLocationsByValue[strings[key.textId]].push_back(sourceLocation);
        }

        std::unordered_set<std::uint32_t> selectedClosureLocations;
        std::vector<std::string> selectedFunctionValues;
        std::unordered_set<std::string> selectedFunctionValueSet;
        auto selectClosureValue = [&](std::string_view value) {
            const auto found = closureLocationsByValue.find(value);
            if (found == closureLocationsByValue.end())
                return;
            selectedClosureLocations.insert(found->second.begin(), found->second.end());
        };
        auto noteSelectedFunctionValue = [&](std::string_view value) {
            if (value.starts_with("function:") &&
                selectedFunctionValueSet.emplace(value).second)
            {
                selectedFunctionValues.emplace_back(value);
            }
            selectClosureValue(value);
        };
        auto selectClosureValueId = [&](std::uint32_t valueId) {
            if (valueId != 0 && valueId < strings.size())
                noteSelectedFunctionValue(strings[valueId]);
        };
        for (const std::uint32_t nodeId : orderedNodes)
        {
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            selectClosureValueId(node.valueId);
            forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                if (autonomousClosureDefinitions.contains(source.location))
                    selectedClosureLocations.insert(source.location);
                if (source.location != 0 && source.location < locations.size())
                {
                    const LocationKey& key = locations[source.location];
                    selectClosureValueId(key.textId);
                    if (const auto terminal = autonomousTerminalValues.find(source.location);
                        terminal != autonomousTerminalValues.end())
                    {
                        noteSelectedFunctionValue(terminal->second);
                    }
                }
                if (source.tableLoadIndex != 0 &&
                    source.tableLoadIndex < tableLoadSnapshots.size())
                {
                    selectClosureValueId(
                        tableLoadSnapshots.get(source.tableLoadIndex).valueId
                    );
                }
                if (source.sourceWriteNode != 0 &&
                    source.sourceWriteNode < registerWriteNodes.size())
                {
                    selectClosureValueId(
                        registerWriteNodes.get(source.sourceWriteNode).valueId
                    );
                }
            });
        }
        for (std::size_t index = 0; index < autonomousTriggers.size(); ++index)
        {
            if (retainedTriggers[index] == 0)
                continue;
            const AutonomousTrigger& trigger = autonomousTriggers[index];
            noteSelectedFunctionValue(trigger.calleeObservedValue);
            for (const AutonomousOperand& argument : trigger.arguments)
                noteSelectedFunctionValue(argument.observedValue);
        }

        struct SelectedClosurePrototype
        {
            std::uint64_t firstInstruction = std::numeric_limits<std::uint64_t>::max();
            std::uint32_t prototypeIndex = std::numeric_limits<std::uint32_t>::max();
            std::uint8_t parameterCount = 0;
            bool vararg = false;
            std::vector<std::uint32_t> parentPrototypeIndices;
            std::vector<std::uint32_t> sourceLocations;
        };
        std::unordered_map<std::uint64_t, SelectedClosurePrototype> closurePrototypes;
        auto addClosurePrototype = [&](std::uint32_t sourceLocation,
                                       const AutonomousClosureDefinition& definition) {
            const std::uint64_t key = definition.prototypeIndex !=
                    std::numeric_limits<std::uint32_t>::max()
                ? definition.prototypeIndex
                : (std::uint64_t{1} << 63u) | sourceLocation;
            SelectedClosurePrototype& selected = closurePrototypes[key];
            if (definition.firstInstruction < selected.firstInstruction)
            {
                selected.firstInstruction = definition.firstInstruction;
                selected.prototypeIndex = definition.prototypeIndex;
                selected.parameterCount = definition.parameterCount;
                selected.vararg = definition.vararg;
            }
            if (std::find(
                    selected.parentPrototypeIndices.begin(),
                    selected.parentPrototypeIndices.end(),
                    definition.parentPrototypeIndex
                ) == selected.parentPrototypeIndices.end())
            {
                selected.parentPrototypeIndices.push_back(definition.parentPrototypeIndex);
            }
            if (std::find(
                    selected.sourceLocations.begin(),
                    selected.sourceLocations.end(),
                    sourceLocation
                ) == selected.sourceLocations.end())
            {
                selected.sourceLocations.push_back(sourceLocation);
            }
        };
        for (const std::uint32_t sourceLocation : selectedClosureLocations)
        {
            const auto found = autonomousClosureDefinitions.find(sourceLocation);
            if (found != autonomousClosureDefinitions.end())
                addClosurePrototype(sourceLocation, found->second);
        }
        // A selected function must have a real body in the dynamic carrier
        // even when its closure value reached the root only through an opaque
        // table/call boundary. Pull its executed NEWCLOSURE metadata into the
        // same prototype record instead of leaving an empty placeholder.
        for (const auto& [sourceLocation, definition] : autonomousClosureDefinitions)
        {
            if (definition.prototypeIndex != std::numeric_limits<std::uint32_t>::max() &&
                survivingFunctions.contains(definition.prototypeIndex))
            {
                addClosurePrototype(sourceLocation, definition);
            }
        }

        std::unordered_map<std::uint32_t, int> prototypeDepth;
        for (const auto& [key, definition] : closurePrototypes)
        {
            (void)key;
            if (definition.prototypeIndex != std::numeric_limits<std::uint32_t>::max())
                prototypeDepth.emplace(definition.prototypeIndex, std::numeric_limits<int>::max());
        }
        for (std::size_t pass = 0; pass <= closurePrototypes.size(); ++pass)
        {
            bool changed = false;
            for (const auto& [key, definition] : closurePrototypes)
            {
                (void)key;
                if (definition.prototypeIndex == std::numeric_limits<std::uint32_t>::max())
                    continue;
                int shallowestParentDepth = std::numeric_limits<int>::max();
                for (const std::uint32_t parentPrototypeIndex : definition.parentPrototypeIndices)
                {
                    int parentDepth = 0;
                    if (const auto parent = prototypeDepth.find(parentPrototypeIndex);
                        parent != prototypeDepth.end())
                    {
                        if (parent->second == std::numeric_limits<int>::max())
                            continue;
                        parentDepth = parent->second;
                    }
                    shallowestParentDepth = std::min(shallowestParentDepth, parentDepth);
                }
                if (shallowestParentDepth == std::numeric_limits<int>::max())
                    continue;
                int& depth = prototypeDepth[definition.prototypeIndex];
                if (shallowestParentDepth + 1 < depth)
                {
                    depth = shallowestParentDepth + 1;
                    changed = true;
                }
            }
            if (!changed)
                break;
        }

        std::vector<SelectedClosurePrototype*> orderedClosurePrototypes;
        orderedClosurePrototypes.reserve(closurePrototypes.size());
        for (auto& [key, definition] : closurePrototypes)
        {
            (void)key;
            orderedClosurePrototypes.push_back(&definition);
        }
        std::sort(
            orderedClosurePrototypes.begin(),
            orderedClosurePrototypes.end(),
            [](const SelectedClosurePrototype* left, const SelectedClosurePrototype* right) {
                return left->firstInstruction < right->firstInstruction;
            }
        );
        std::unordered_map<std::uint32_t, std::string> closureNames;
        std::unordered_map<std::string_view, std::string> closureValueNames;
        std::unordered_map<std::uint32_t, std::string> closurePrototypeNames;
        std::unordered_map<std::uint32_t, std::uint8_t> closurePrototypeParameterCounts;
        std::vector<std::pair<std::string, const SelectedClosurePrototype*>> closureDeclarations;
        std::size_t generatedClosureIndex = 0;
        for (const SelectedClosurePrototype* definition : orderedClosurePrototypes)
        {
            int depth = 1;
            if (const auto found = prototypeDepth.find(definition->prototypeIndex);
                found != prototypeDepth.end() && found->second != std::numeric_limits<int>::max())
            {
                depth = found->second;
            }
            std::string name;
            for (int inner = 1; inner < depth; ++inner)
                name += "inner_";
            name += "generated_" + std::to_string(++generatedClosureIndex);
            if (definition->prototypeIndex != std::numeric_limits<std::uint32_t>::max())
            {
                closurePrototypeNames[definition->prototypeIndex] = name;
                closurePrototypeParameterCounts[definition->prototypeIndex] =
                    definition->parameterCount;
            }
            for (const std::uint32_t location : definition->sourceLocations)
            {
                closureNames[location] = name;
                if (location != 0 && location < locations.size())
                {
                    const LocationKey& key = locations[location];
                    if (key.textId != 0 && key.textId < strings.size())
                        closureValueNames.try_emplace(strings[key.textId], name);
                }
            }
            closureDeclarations.emplace_back(std::move(name), definition);
        }

        std::unordered_map<std::string_view, std::string> functionValueExpressions;
        functionValueExpressions.reserve(selectedFunctionValues.size());
        for (const auto& [value, name] : closureValueNames)
            functionValueExpressions.emplace(value, name);

        std::vector<std::string> externalFunctionDeclarations;
        std::size_t externalCIndex = 0;
        std::size_t externalLuauIndex = 0;
        for (const std::string& value : selectedFunctionValues)
        {
            if (functionValueExpressions.contains(value))
                continue;
            if (const auto native = autonomousNativeValuePaths.find(value);
                native != autonomousNativeValuePaths.end())
            {
                functionValueExpressions.emplace(value, native->second);
                continue;
            }

            const bool cClosure = value.find("C-function@") != std::string::npos;
            const std::string name = cClosure
                ? "external_c_" + std::to_string(++externalCIndex)
                : "external_luau_" + std::to_string(++externalLuauIndex);
            functionValueExpressions.emplace(value, name);
            externalFunctionDeclarations.push_back(name);
        }
        auto functionValueExpression = [&](std::string_view value) {
            const auto found = functionValueExpressions.find(value);
            return found == functionValueExpressions.end()
                ? std::string{}
                : found->second;
        };

        const bool denseLastUse = orderedNodes.size() > writeNodeCount / 4u;
        std::vector<std::uint64_t> denseLastUses;
        std::unordered_map<std::uint32_t, std::uint64_t> sparseLastUses;
        if (denseLastUse)
            denseLastUses.resize(static_cast<std::size_t>(writeNodeCount), 0);
        else
            sparseLastUses.reserve(orderedNodes.size());
        auto lastUseOf = [&](std::uint32_t nodeId) -> std::uint64_t {
            if (denseLastUse)
                return nodeId < denseLastUses.size() ? denseLastUses[nodeId] : 0;
            const auto found = sparseLastUses.find(nodeId);
            return found == sparseLastUses.end() ? 0 : found->second;
        };
        auto noteUse = [&](std::uint32_t nodeId, std::uint64_t instruction) {
            if (nodeAllowed(nodeId))
            {
                if (denseLastUse)
                    denseLastUses[nodeId] = std::max(denseLastUses[nodeId], instruction);
                else
                {
                    auto [found, inserted] = sparseLastUses.try_emplace(nodeId, instruction);
                    if (!inserted)
                        found->second = std::max(found->second, instruction);
                }
            }
        };
        for (std::uint32_t nodeId : orderedNodes)
        {
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                noteUse(source.sourceWriteNode, node.instruction);
            });
        }
        // Observation roots extend the exact values they consume through the
        // emitted autonomous diagnostic program.
        for (const AutonomousTrigger* triggerPointer : orderedEvents)
        {
            const AutonomousTrigger& trigger = *triggerPointer;
            noteUse(trigger.calleeWriteNode, trigger.instruction);
            noteUse(trigger.receiverWriteNode, trigger.instruction);
            noteUse(trigger.keyWriteNode, trigger.instruction);
            for (const AutonomousOperand& argument : trigger.arguments)
                noteUse(argument.writeNode, trigger.instruction);
        }
        for (const AutonomousLuaCallEvent* call : retainedLuaCalls)
        {
            noteUse(call->calleeWriteNode, call->instruction);
            for (const AutonomousOperand& argument : call->arguments)
                noteUse(argument.writeNode, call->instruction);
        }
        for (auto iterator = orderedNodes.rbegin(); iterator != orderedNodes.rend(); ++iterator)
        {
            const RegisterWriteNode node = registerWriteNodes.get(*iterator);
            if (operationName(node.operationLocation) != "TABLE_SET" || node.sourceCount == 0)
                continue;
            const std::uint64_t use = std::max(
                node.instruction,
                lastUseOf(*iterator)
            );
            noteUse(registerWriteSourceAt(node, 0).sourceWriteNode, use);
        }

        std::unordered_map<std::uint32_t, std::string> expressions;
        struct StaticEventSite
        {
            std::uint32_t functionIndex = std::numeric_limits<std::uint32_t>::max();
            std::uint32_t programCounter = std::numeric_limits<std::uint32_t>::max();
            std::uint32_t variant = 0;
            std::uint8_t kind = 0;
            std::uint64_t occurrence = 0;

            bool operator==(const StaticEventSite&) const = default;
        };
        struct StaticEventSiteHash
        {
            std::size_t operator()(const StaticEventSite& site) const noexcept
            {
                std::size_t seed = site.functionIndex;
                seed ^= static_cast<std::size_t>(site.programCounter) +
                    0x9e3779b97f4a7c15ull + (seed << 6u) + (seed >> 2u);
                seed ^= static_cast<std::size_t>(site.variant) +
                    0x9e3779b97f4a7c15ull + (seed << 6u) + (seed >> 2u);
                seed ^= static_cast<std::size_t>(site.kind) +
                    0x9e3779b97f4a7c15ull + (seed << 6u) + (seed >> 2u);
                seed ^= static_cast<std::size_t>(site.occurrence) +
                    0x9e3779b97f4a7c15ull + (seed << 6u) + (seed >> 2u);
                return seed;
            }
        };
        struct FunctionFrameKey
        {
            std::uint32_t functionIndex = std::numeric_limits<std::uint32_t>::max();
            std::uint32_t frameSerial = 0;

            bool operator==(const FunctionFrameKey&) const = default;
        };
        struct FunctionFrameKeyHash
        {
            std::size_t operator()(const FunctionFrameKey& key) const noexcept
            {
                return static_cast<std::size_t>(
                    (static_cast<std::uint64_t>(key.functionIndex) << 32u) |
                    key.frameSerial
                );
            }
        };

        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> functionFrames;
        auto noteFunctionFrame = [&](std::uint32_t functionIndex, std::uint32_t frameSerial) {
            if (functionIndex == std::numeric_limits<std::uint32_t>::max() || frameSerial == 0)
                return;
            functionFrames[functionIndex].push_back(frameSerial);
        };
        for (const std::uint32_t nodeId : orderedNodes)
        {
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            noteFunctionFrame(node.functionIndex, node.frameSerial);
        }
        for (const AutonomousTrigger* trigger : orderedEvents)
            noteFunctionFrame(trigger->functionIndex, trigger->frameSerial);
        for (const AutonomousLuaCallEvent* call : retainedLuaCalls)
        {
            noteFunctionFrame(call->functionIndex, call->frameSerial);
            noteFunctionFrame(call->childFunctionIndex, call->childFrameSerial);
        }
        for (auto& [functionIndex, frames] : functionFrames)
        {
            (void)functionIndex;
            std::sort(frames.begin(), frames.end());
            frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
        }

        // A normal closure is most useful as one function body per concrete
        // invocation: it preserves later-frame values without replaying every
        // observation on every call. A VM dispatcher can create millions of
        // frames, however, and Luau has a finite closure table. Keep a bounded
        // number of exact frame specializations and aggregate high-cardinality
        // prototypes into one dynamic body that is invoked once.
        constexpr std::size_t kMaxFrameSpecializations = 4096;
        constexpr std::size_t kMaxFramesPerSpecializedPrototype = 64;
        std::vector<std::pair<std::size_t, std::uint32_t>> specializationCandidates;
        for (const auto& [functionIndex, frames] : functionFrames)
        {
            if (functionIndex != autonomousEntryFunctionIndex && frames.size() > 1)
                specializationCandidates.emplace_back(frames.size() - 1, functionIndex);
        }
        std::sort(specializationCandidates.begin(), specializationCandidates.end());
        std::size_t specializationCount = 0;
        std::unordered_set<std::uint32_t> aggregatedFunctionFrames;
        for (const auto& [extraFrames, functionIndex] : specializationCandidates)
        {
            const std::size_t frameCount = extraFrames + 1;
            if (frameCount <= kMaxFramesPerSpecializedPrototype &&
                specializationCount + extraFrames <= kMaxFrameSpecializations)
            {
                specializationCount += extraFrames;
            }
            else
                aggregatedFunctionFrames.insert(functionIndex);
        }
        auto outputFrameSerial = [&](std::uint32_t functionIndex,
                                     std::uint32_t frameSerial) {
            if (!aggregatedFunctionFrames.contains(functionIndex))
                return frameSerial;
            const auto frames = functionFrames.find(functionIndex);
            return frames == functionFrames.end() || frames->second.empty()
                ? frameSerial
                : frames->second.front();
        };

        std::unordered_map<FunctionFrameKey, std::string, FunctionFrameKeyHash>
            functionFrameNames;
        for (const auto& [functionIndex, frames] : functionFrames)
        {
            if (functionIndex == autonomousEntryFunctionIndex || frames.empty())
                continue;
            const auto baseName = closurePrototypeNames.find(functionIndex);
            const std::string base = baseName == closurePrototypeNames.end()
                ? "generated_prototype_" + std::to_string(functionIndex)
                : baseName->second;
            const std::size_t emittedFrameCount = aggregatedFunctionFrames.contains(functionIndex)
                ? 1
                : frames.size();
            for (std::size_t frameIndex = 0; frameIndex < emittedFrameCount; ++frameIndex)
            {
                functionFrameNames.emplace(
                    FunctionFrameKey{functionIndex, frames[frameIndex]},
                    frameIndex == 0
                        ? base
                        : "ar." + base + "_frame_" + std::to_string(frameIndex + 1)
                );
            }
        }
        auto staticEventSite = [](const AutonomousTrigger& trigger) {
            return StaticEventSite{
                trigger.functionIndex,
                trigger.programCounter,
                0,
                static_cast<std::uint8_t>(trigger.kind),
                trigger.instruction,
            };
        };
        auto staticLuaCallSite = [](const AutonomousLuaCallEvent& call) {
            return StaticEventSite{
                call.functionIndex,
                call.programCounter,
                call.childFunctionIndex,
                0x80u,
                call.instruction,
            };
        };
        const std::vector<const AutonomousTrigger*>& emissionEvents = orderedEvents;
        const std::vector<const AutonomousLuaCallEvent*>& emissionLuaCalls = retainedLuaCalls;
        std::unordered_map<StaticEventSite, std::vector<std::string>, StaticEventSiteHash>
            canonicalEventResults;
        std::unordered_map<std::uint32_t, std::string> canonicalEventResultNodes;
        std::unordered_set<StaticEventSite, StaticEventSiteHash> emittedEventSites;
        std::unordered_set<StaticEventSite, StaticEventSiteHash> emittedLuaCallSites;

        for (const AutonomousTrigger* triggerPointer : emissionEvents)
        {
            const AutonomousTrigger& trigger = *triggerPointer;
            const StaticEventSite site = staticEventSite(trigger);
            bool anyResultUsed = false;
            for (const std::uint32_t nodeId : trigger.resultWriteNodes)
                anyResultUsed = anyResultUsed || nodeAllowed(nodeId);
            if (!anyResultUsed)
                continue;

            std::vector<std::string>& names = canonicalEventResults[site];
            if (names.size() < trigger.resultWriteNodes.size())
            {
                for (std::size_t index = names.size();
                     index < trigger.resultWriteNodes.size(); ++index)
                {
                    names.push_back(
                        "ar.call_f" + std::to_string(trigger.functionIndex) +
                        "_p" + std::to_string(trigger.programCounter) +
                        "_i" + std::to_string(trigger.instruction) +
                        "_r" + std::to_string(index + 1)
                    );
                }
            }
            for (std::size_t index = 0;
                 index < trigger.resultWriteNodes.size() && index < names.size(); ++index)
            {
                const std::uint32_t nodeId = trigger.resultWriteNodes[index];
                if (nodeId != 0)
                    canonicalEventResultNodes[nodeId] = names[index];
            }
        }
        std::unordered_map<std::uint32_t, std::string> activeVariables;
        std::unordered_map<std::uint32_t, std::size_t> anonymousSlots;
        std::unordered_map<std::string, std::uint32_t> activeNamedLocations;
        std::unordered_map<std::string, std::size_t> activeNamedCounts;
        std::vector<std::size_t> freeSlots;
        using Expiration = std::pair<std::uint64_t, std::uint32_t>;
        std::priority_queue<Expiration, std::vector<Expiration>, std::greater<Expiration>> expirations;
        std::size_t slotCount = 0;
        std::unordered_map<FunctionFrameKey, std::ostringstream, FunctionFrameKeyHash>
            functionBodies;
        std::ostringstream unownedBody;
        std::ostringstream* body = &unownedBody;
        auto selectBody = [&](std::uint32_t functionIndex,
                              std::uint32_t frameSerial) -> std::ostringstream& {
            if (functionIndex == std::numeric_limits<std::uint32_t>::max())
                return unownedBody;
            return functionBodies[FunctionFrameKey{
                functionIndex,
                outputFrameSerial(functionIndex, frameSerial),
            }];
        };
        auto expirationInstruction = [&](std::uint32_t nodeId, std::uint64_t fallback) {
            const std::uint64_t use = lastUseOf(nodeId);
            return use == 0 ? fallback : use;
        };
        auto variable = [&](std::uint32_t nodeId) {
            if (const auto found = activeVariables.find(nodeId); found != activeVariables.end())
                return found->second;

            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            std::string preferred = node.debugNameId != 0 && node.debugNameId < strings.size()
                ? strings[node.debugNameId]
                : std::string{};
            if (autonomousIdentifier(preferred))
            {
                if (autonomousReservedLocal(preferred))
                    preferred += "_local";
                std::string candidate = "ar." + preferred;
                std::size_t suffix = 1;
                while (true)
                {
                    const auto active = activeNamedLocations.find(candidate);
                    if (active == activeNamedLocations.end() || active->second == node.destination)
                        break;
                    candidate = "ar." + preferred + "_" + std::to_string(++suffix);
                }
                activeNamedLocations[candidate] = node.destination;
                ++activeNamedCounts[candidate];
                activeVariables[nodeId] = candidate;
                expirations.emplace(
                    expirationInstruction(nodeId, node.instruction),
                    nodeId
                );
                return candidate;
            }

            std::size_t slot = 0;
            if (!freeSlots.empty())
            {
                slot = freeSlots.back();
                freeSlots.pop_back();
            }
            else
                slot = ++slotCount;
            const std::string name = "ar.v" + std::to_string(slot);
            activeVariables[nodeId] = name;
            anonymousSlots[nodeId] = slot;
            expirations.emplace(
                expirationInstruction(nodeId, node.instruction),
                nodeId
            );
            return name;
        };
        auto releaseExpired = [&](std::uint64_t instruction) {
            while (!expirations.empty() && expirations.top().first <= instruction)
            {
                const std::uint32_t nodeId = expirations.top().second;
                expirations.pop();
                expressions.erase(nodeId);
                if (!activeVariables.contains(nodeId))
                    continue;
                if (const auto slot = anonymousSlots.find(nodeId);
                    slot != anonymousSlots.end())
                {
                    anonymousSlots.erase(slot);
                }
                else if (const auto active = activeVariables.find(nodeId);
                    active != activeVariables.end())
                {
                    const std::string name = active->second;
                    if (auto count = activeNamedCounts.find(name);
                        count != activeNamedCounts.end() && --count->second == 0)
                    {
                        activeNamedCounts.erase(count);
                        activeNamedLocations.erase(name);
                    }
                }
                activeVariables.erase(nodeId);
            }
        };
        auto locationValue = [&](std::uint32_t location) {
            if (location == 0 || location >= locations.size())
                return std::string{"nil"};
            if (const auto closure = closureNames.find(location); closure != closureNames.end())
                return closure->second;
            const LocationKey& key = locations[location];
            const std::string text = key.textId < strings.size() ? strings[key.textId] : std::string{};
            if (const std::string function = functionValueExpression(text); !function.empty())
                return function;
            if (key.kind == LocationKind::Global && !text.empty())
                return text;
            if (const auto value = autonomousTerminalValues.find(location);
                value != autonomousTerminalValues.end())
            {
                if (const std::string function = functionValueExpression(value->second);
                    !function.empty())
                    return function;
                return autonomousValueExpression(value->second);
            }
            if (key.kind == LocationKind::Constant)
            {
                const std::size_t separator = text.find('=');
                if (separator != std::string::npos)
                    return autonomousValueExpression(std::string_view(text).substr(separator + 1));
            }
            if (key.kind == LocationKind::Literal || key.kind == LocationKind::Closure)
                return autonomousValueExpression(text);
            return std::string{"nil"};
        };
        auto closureNameForNode = [&](std::uint32_t nodeId) {
            std::string name;
            if (nodeId == 0 || nodeId >= registerWriteNodes.size())
                return name;
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            if (node.valueId != 0 && node.valueId < strings.size())
            {
                if (const std::string function = functionValueExpression(strings[node.valueId]);
                    !function.empty())
                    return function;
            }
            forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                if (!name.empty())
                    return;
                if (const auto closure = closureNames.find(source.location);
                    closure != closureNames.end())
                {
                    name = closure->second;
                    return;
                }
                if (source.tableLoadIndex != 0 &&
                    source.tableLoadIndex < tableLoadSnapshots.size())
                {
                    const StoredTableLoadSnapshot load =
                        tableLoadSnapshots.get(source.tableLoadIndex);
                    if (load.valueId != 0 && load.valueId < strings.size())
                    {
                        name = functionValueExpression(strings[load.valueId]);
                    }
                }
            });
            return name;
        };
        auto sourceExpression = [&](const RegisterWriteSource& source) {
            if (source.sourceWriteNode != 0)
            {
                if (const auto canonical = canonicalEventResultNodes.find(source.sourceWriteNode);
                    canonical != canonicalEventResultNodes.end())
                {
                    return canonical->second;
                }
                if (const auto found = expressions.find(source.sourceWriteNode); found != expressions.end())
                    return found->second;
                if (const std::string closure = closureNameForNode(source.sourceWriteNode);
                    !closure.empty())
                {
                    return closure;
                }
                if (source.sourceWriteNode < registerWriteNodes.size())
                {
                    const std::uint32_t valueId = registerWriteNodes.get(source.sourceWriteNode).valueId;
                    if (valueId != 0 && valueId < strings.size())
                        return autonomousValueExpression(strings[valueId]);
                }
                return locationValue(source.location);
            }
            if (source.tableLoadIndex != 0)
            {
                const StoredTableLoadSnapshot load = tableLoadSnapshots.get(source.tableLoadIndex);
                if (load.valueId != 0 && load.valueId < strings.size())
                {
                    if (const std::string function = functionValueExpression(strings[load.valueId]);
                        !function.empty())
                        return function;
                }
                if (const std::string_view nativePath = storedString(load.nativePathId); !nativePath.empty())
                    return std::string(nativePath);
                return autonomousValueExpression(storedString(load.valueId));
            }
            return locationValue(source.location);
        };
        auto joinExpressions = [](const std::vector<std::string>& values, std::string_view separator) {
            std::ostringstream stream;
            for (std::size_t index = 0; index < values.size(); ++index)
            {
                if (index != 0)
                    stream << separator;
                stream << values[index];
            }
            return stream.str();
        };
        auto emitAssignment = [&](const std::vector<std::string>& names,
                                  const std::string& expression) {
            if (names.empty())
                return;
            *body << joinExpressions(names, ", ") << " = " << expression << '\n';
        };
        auto operationExpression = [&](std::string_view operation,
                                       const std::vector<std::string>& sources) {
            if (sources.empty())
                return std::string{"nil"};
            auto binary = [&](std::string_view symbol, bool reverse = false) {
                if (sources.size() < 2)
                    return sources.front();
                return "(" + (reverse ? sources[1] : sources[0]) + " " +
                    std::string(symbol) + " " + (reverse ? sources[0] : sources[1]) + ")";
            };
            if (operation == "ADD" || operation == "ADDK" || operation == "FORNLOOP_ADD") return binary("+");
            if (operation == "SUB" || operation == "SUBK") return binary("-");
            if (operation == "SUBRK") return binary("-", true);
            if (operation == "MUL" || operation == "MULK") return binary("*");
            if (operation == "DIV" || operation == "DIVK") return binary("/");
            if (operation == "DIVRK") return binary("/", true);
            if (operation == "MOD" || operation == "MODK") return binary("%");
            if (operation == "POW" || operation == "POWK") return binary("^");
            if (operation == "IDIV" || operation == "IDIVK") return binary("//");
            if (operation == "AND" || operation == "ANDK") return binary("and");
            if (operation == "OR" || operation == "ORK") return binary("or");
            if (operation == "CONCAT") return joinExpressions(sources, " .. ");
            if (operation == "TABLE_GET" && sources.size() >= 3)
            {
                // A receiver branch beyond the requested depth is represented
                // only by its concrete table fingerprint ("{}").  Such a
                // temporary cannot reproduce the observed slot and is not a
                // useful lvalue; retain the exact slot-value lineage instead.
                if (sources[1] == "{}" || sources[1] == "nil")
                    return sources[0];
                return sources[1] + "[" + sources[2] + "]";
            }
            if (operation == "NOT") return "not (" + sources.front() + ")";
            if (operation == "MINUS") return "-(" + sources.front() + ")";
            if (operation == "LENGTH") return "#(" + sources.front() + ")";
            return sources.front();
        };
        auto nodeExpression = [&](std::uint32_t nodeId) {
            const RegisterWriteNode node = registerWriteNodes.get(nodeId);
            std::vector<std::string> sources;
            sources.reserve(node.sourceCount);
            forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                sources.push_back(sourceExpression(source));
            });
            if (sources.empty())
            {
                const std::uint32_t valueId = node.valueId;
                if (valueId != 0 && valueId < strings.size())
                {
                    if (const std::string function = functionValueExpression(strings[valueId]);
                        !function.empty())
                        sources.push_back(function);
                    else
                        sources.push_back(autonomousValueExpression(strings[valueId]));
                }
            }
            return operationExpression(operationName(node.operationLocation), sources);
        };
        auto observedPrimitiveExpression = [&](std::string_view observedValue)
            -> std::optional<std::string> {
            const std::size_t separator = observedValue.find(':');
            if (separator == std::string_view::npos)
                return std::nullopt;
            const std::string_view type = observedValue.substr(0, separator);
            if (type == "nil" || type == "boolean" || type == "integer" ||
                type == "number" || type == "string" || type == "vector")
            {
                return autonomousValueExpression(observedValue);
            }
            return std::nullopt;
        };
        auto resolveOperand = [&](std::uint32_t nodeId, std::string_view fallback,
                                  std::string_view observedValue = std::string_view{},
                                  bool preferObservedPrimitive = false) {
            if (preferObservedPrimitive && !observedValue.empty())
            {
                if (const std::optional<std::string> observed =
                        observedPrimitiveExpression(observedValue))
                {
                    return *observed;
                }
            }
            if (nodeId != 0)
            {
                if (const auto canonical = canonicalEventResultNodes.find(nodeId);
                    canonical != canonicalEventResultNodes.end())
                {
                    return canonical->second;
                }
                if (const auto found = expressions.find(nodeId); found != expressions.end())
                    return found->second;
            }
            if (!observedValue.empty())
            {
                if (const std::string function = functionValueExpression(observedValue);
                    !function.empty())
                    return function;
                return autonomousValueExpression(observedValue);
            }
            return fallback.empty() ? std::string{"nil"} : std::string(fallback);
        };
        auto memberAccess = [&](std::string_view receiver, const AutonomousTrigger& trigger) {
            if (!trigger.memberIsLiteral)
            {
                const std::string key = resolveOperand(trigger.keyWriteNode, trigger.member);
                return std::string(receiver) + "[" + key + "]";
            }
            if (autonomousIdentifier(trigger.member))
                return std::string(receiver) + "." + trigger.member;
            const bool numeric = !trigger.member.empty() &&
                std::all_of(trigger.member.begin(), trigger.member.end(), [](unsigned char ch) {
                    return std::isdigit(ch);
                });
            if (numeric)
                return std::string(receiver) + "[" + trigger.member + "]";
            return std::string(receiver) + "[\"" + escapeText(trigger.member) + "\"]";
        };
        auto callable = [](std::string expression) {
            const bool simple = !expression.empty() &&
                std::all_of(expression.begin(), expression.end(), [](unsigned char ch) {
                    return std::isalnum(ch) || ch == '_' || ch == '.';
                });
            return simple ? expression : "(" + expression + ")";
        };
        auto emitResults = [&](const AutonomousTrigger& trigger, const std::string& expression) {
            const StaticEventSite site = staticEventSite(trigger);
            const bool firstStaticExecution = emittedEventSites.insert(site).second;
            const auto canonical = canonicalEventResults.find(site);
            const std::vector<std::string> results = canonical == canonicalEventResults.end()
                ? std::vector<std::string>{}
                : canonical->second;
            for (std::size_t index = 0;
                 index < trigger.resultWriteNodes.size() && index < results.size(); ++index)
            {
                const std::uint32_t nodeId = trigger.resultWriteNodes[index];
                if (nodeId != 0)
                    expressions[nodeId] = results[index];
            }
            if (!firstStaticExecution)
                return;
            if (results.empty())
            {
                // A statement beginning with a parenthesized callee is
                // ambiguous immediately after another call in Luau source.
                if (!expression.empty() && expression.front() == '(')
                    *body << ';';
                *body << expression << '\n';
            }
            else
                emitAssignment(results, expression);
        };
        auto emitEvent = [&](const AutonomousTrigger& trigger) {
            body = &selectBody(trigger.functionIndex, trigger.frameSerial);
            const bool concreteDynamicArguments =
                aggregatedFunctionFrames.contains(trigger.functionIndex);
            if (trigger.kind == AutonomousTriggerKind::InstanceIndexRead)
            {
                const std::string receiver = resolveOperand(
                    trigger.receiverWriteNode,
                    trigger.receiverExpression
                );
                emitResults(trigger, memberAccess(receiver, trigger));
                return;
            }
            if (trigger.kind == AutonomousTriggerKind::InstanceIndexWrite)
            {
                if (!emittedEventSites.insert(staticEventSite(trigger)).second)
                    return;
                const std::string receiver = resolveOperand(
                    trigger.receiverWriteNode,
                    trigger.receiverExpression
                );
                const std::string value = trigger.arguments.empty()
                    ? std::string{"nil"}
                    : resolveOperand(
                        trigger.arguments.front().writeNode,
                        trigger.arguments.front().fallbackExpression,
                        trigger.arguments.front().observedValue,
                        concreteDynamicArguments
                    );
                *body << memberAccess(receiver, trigger) << " = " << value << '\n';
                return;
            }

            std::vector<std::string> arguments;
            arguments.reserve(trigger.arguments.size());
            for (const AutonomousOperand& operand : trigger.arguments)
            {
                arguments.push_back(resolveOperand(
                    operand.writeNode,
                    operand.fallbackExpression,
                    operand.observedValue,
                    concreteDynamicArguments
                ));
            }
            if (trigger.kind == AutonomousTriggerKind::InstanceNamecall)
            {
                const std::string receiver = resolveOperand(
                    trigger.receiverWriteNode,
                    trigger.receiverExpression
                );
                std::string call;
                if (autonomousIdentifier(trigger.member))
                    call = receiver + ":" + trigger.member + "(" + joinExpressions(arguments, ", ") + ")";
                else
                {
                    arguments.insert(arguments.begin(), receiver);
                    call = receiver + "[\"" + escapeText(trigger.member) + "\"](" +
                        joinExpressions(arguments, ", ") + ")";
                }
                emitResults(trigger, call);
                return;
            }

            std::string callee = trigger.calleeExpression;
            if (callee.empty())
            {
                callee = resolveOperand(
                    trigger.calleeWriteNode,
                    "external_c_unresolved",
                    trigger.calleeObservedValue
                );
            }
            emitResults(trigger, callable(std::move(callee)) + "(" + joinExpressions(arguments, ", ") + ")");
        };
        bool usedUnresolvedLuaCallee = false;
        std::unordered_set<std::uint32_t> emittedAggregatedLuaCalls;
        auto emitLuaCall = [&](const AutonomousLuaCallEvent& call) {
            body = &selectBody(call.functionIndex, call.frameSerial);
            if (!emittedLuaCallSites.insert(staticLuaCallSite(call)).second)
                return;
            if (aggregatedFunctionFrames.contains(call.childFunctionIndex) &&
                !emittedAggregatedLuaCalls.insert(call.childFunctionIndex).second)
            {
                return;
            }
            std::vector<std::string> arguments;
            arguments.reserve(call.arguments.size());
            for (const AutonomousOperand& operand : call.arguments)
            {
                arguments.push_back(resolveOperand(
                    operand.writeNode,
                    operand.fallbackExpression,
                    operand.observedValue
                ));
            }

            std::string callee;
            if (call.childFrameSerial != 0)
            {
                if (const auto specialized = functionFrameNames.find(
                        FunctionFrameKey{
                            call.childFunctionIndex,
                            outputFrameSerial(
                                call.childFunctionIndex,
                                call.childFrameSerial
                            ),
                        });
                    specialized != functionFrameNames.end())
                {
                    callee = specialized->second;
                }
            }
            if (callee.empty() && call.calleeWriteNode != 0)
            {
                if (const auto active = expressions.find(call.calleeWriteNode);
                    active != expressions.end())
                {
                    callee = active->second;
                }
            }
            if (callee.empty())
                callee = closureNameForNode(call.calleeWriteNode);
            if (callee.empty())
            {
                if (const auto named = closurePrototypeNames.find(call.childFunctionIndex);
                    named != closurePrototypeNames.end())
                {
                    callee = named->second;
                }
            }
            if (callee.empty())
            {
                usedUnresolvedLuaCallee = true;
                callee = "external_luau_unresolved";
            }
            *body << callable(std::move(callee)) << '('
                  << joinExpressions(arguments, ", ") << ")\n";
        };

        std::size_t nodeCursor = 0;
        std::size_t eventCursor = 0;
        std::size_t luaCallCursor = 0;
        for (const std::uint64_t instruction : result.allowedInstructions)
        {
            // A Lua CALL produces the register writes finalized at this same
            // execution number. Emit the invocation first so its reconstructed
            // body establishes those values before the caller copies them.
            while (luaCallCursor < emissionLuaCalls.size() &&
                emissionLuaCalls[luaCallCursor]->instruction <= instruction)
            {
                const AutonomousLuaCallEvent* call = emissionLuaCalls[luaCallCursor++];
                if (call->instruction == instruction)
                    emitLuaCall(*call);
            }
            while (nodeCursor < orderedNodes.size())
            {
                const std::uint32_t nodeId = orderedNodes[nodeCursor];
                const RegisterWriteNode node = registerWriteNodes.get(nodeId);
                if (node.instruction > instruction)
                    break;
                ++nodeCursor;
                if (node.instruction < instruction || isEventResult(nodeId))
                    continue;
                if (node.kind == 3 && node.destination != 0 &&
                    node.destination < locations.size())
                {
                    const LocationKey& destination = locations[node.destination];
                    const auto parameterCount =
                        closurePrototypeParameterCounts.find(node.functionIndex);
                    if (destination.kind == LocationKind::Register &&
                        destination.index >= 0 && parameterCount !=
                            closurePrototypeParameterCounts.end() &&
                        destination.index < parameterCount->second)
                    {
                        bool usedConcreteParameter = false;
                        if (aggregatedFunctionFrames.contains(node.functionIndex) &&
                            node.valueId != 0 && node.valueId < strings.size())
                        {
                            const std::string_view observed = strings[node.valueId];
                            const std::size_t separator = observed.find(':');
                            const std::string_view type = separator == std::string_view::npos
                                ? std::string_view{}
                                : observed.substr(0, separator);
                            if (type == "nil" || type == "boolean" || type == "integer" ||
                                type == "number" || type == "string" || type == "vector")
                            {
                                expressions[nodeId] = autonomousValueExpression(observed);
                                usedConcreteParameter = true;
                            }
                        }
                        if (!usedConcreteParameter)
                        {
                            expressions[nodeId] =
                                "arg" + std::to_string(destination.index + 1);
                        }
                        expirations.emplace(
                            expirationInstruction(nodeId, node.instruction), nodeId);
                        continue;
                    }
                }
                const std::string operation = operationName(node.operationLocation);
                if (operation == "TABLE_SET" && node.sourceCount >= 3)
                {
                    std::string table = "nil";
                    std::string key = "nil";
                    std::string value = "nil";
                    bool primaryReceiverSeen = false;
                    body = &selectBody(node.functionIndex, node.frameSerial);
                    forEachRegisterWriteSource(node, [&](const RegisterWriteSource& source) {
                        const std::string expression = sourceExpression(source);
                        if (source.kind == 22)
                            key = expression;
                        else if (source.kind == 23)
                            value = expression;
                        else if (source.kind == 21 && !primaryReceiverSeen)
                        {
                            table = expression;
                            primaryReceiverSeen = true;
                        }
                        else if (source.kind == 24 && !primaryReceiverSeen)
                            table = expression;
                    });
                    *body << table << '[' << key << "] = " << value << '\n';
                    expressions[nodeId] = table;
                    expirations.emplace(
                        expirationInstruction(nodeId, node.instruction),
                        nodeId
                    );
                    continue;
                }
                body = &selectBody(node.functionIndex, node.frameSerial);
                const std::string expression = nodeExpression(nodeId);
                const std::string name = variable(nodeId);
                expressions[nodeId] = name;
                emitAssignment({name}, expression);
            }
            while (eventCursor < emissionEvents.size() &&
                emissionEvents[eventCursor]->instruction <= instruction)
            {
                const AutonomousTrigger* trigger = emissionEvents[eventCursor++];
                if (trigger->instruction == instruction)
                    emitEvent(*trigger);
            }
            releaseExpired(instruction);
        }

        std::unordered_map<std::uint32_t, const SelectedClosurePrototype*>
            declarationsByPrototype;
        for (const auto& [name, definition] : closureDeclarations)
        {
            (void)name;
            if (definition->prototypeIndex != std::numeric_limits<std::uint32_t>::max())
                declarationsByPrototype[definition->prototypeIndex] = definition;
        }

        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> nestedDeclarations;
        std::vector<std::uint32_t> topLevelDeclarations;
        for (const auto& [name, definition] : closureDeclarations)
        {
            (void)name;
            if (definition->prototypeIndex == std::numeric_limits<std::uint32_t>::max())
                continue;
            std::vector<std::uint32_t> viableParents;
            for (const std::uint32_t parent : definition->parentPrototypeIndices)
            {
                if (parent == autonomousEntryFunctionIndex ||
                    declarationsByPrototype.contains(parent))
                {
                    if (std::find(viableParents.begin(), viableParents.end(), parent) ==
                        viableParents.end())
                    {
                        viableParents.push_back(parent);
                    }
                }
            }
            if (viableParents.size() == 1 &&
                viableParents.front() != definition->prototypeIndex)
            {
                nestedDeclarations[viableParents.front()].push_back(
                    definition->prototypeIndex);
            }
            else
                topLevelDeclarations.push_back(definition->prototypeIndex);
        }

        auto declarationOrder = [&](std::uint32_t prototype) {
            const auto found = declarationsByPrototype.find(prototype);
            return found == declarationsByPrototype.end()
                ? std::numeric_limits<std::uint64_t>::max()
                : found->second->firstInstruction;
        };
        auto sortDeclarations = [&](std::vector<std::uint32_t>& declarations) {
            std::sort(
                declarations.begin(),
                declarations.end(),
                [&](std::uint32_t left, std::uint32_t right) {
                    return declarationOrder(left) < declarationOrder(right);
                }
            );
        };
        sortDeclarations(topLevelDeclarations);
        for (auto& [owner, declarations] : nestedDeclarations)
        {
            (void)owner;
            sortDeclarations(declarations);
        }

        std::ostringstream source;
        source << "local ar = {}\n";
        for (const std::string& name : externalFunctionDeclarations)
            source << "local function " << name << "(...) return nil end\n";
        source << "local function external_c_unresolved(...) return nil end\n";
        if (usedUnresolvedLuaCallee)
            source << "local function external_luau_unresolved(...) return nil end\n";

        std::unordered_set<std::uint32_t> nestedPrototypeSet;
        for (const auto& [owner, children] : nestedDeclarations)
        {
            if (owner == autonomousEntryFunctionIndex)
                continue;
            nestedPrototypeSet.insert(children.begin(), children.end());
        }
        std::vector<std::string> forwardFunctionNames;
        for (const std::uint32_t prototype : nestedPrototypeSet)
        {
            if (const auto name = closurePrototypeNames.find(prototype);
                name != closurePrototypeNames.end())
            {
                forwardFunctionNames.push_back(name->second);
            }
        }
        std::sort(forwardFunctionNames.begin(), forwardFunctionNames.end());
        forwardFunctionNames.erase(
            std::unique(forwardFunctionNames.begin(), forwardFunctionNames.end()),
            forwardFunctionNames.end()
        );
        if (!forwardFunctionNames.empty())
        {
            source << "local " << joinExpressions(forwardFunctionNames, ", ") << '\n';
        }

        auto functionBodyFor = [&](std::uint32_t prototype,
                                   std::uint32_t frameSerial) -> std::ostringstream* {
            const auto found = functionBodies.find(
                FunctionFrameKey{prototype, frameSerial}
            );
            return found == functionBodies.end() ? nullptr : &found->second;
        };
        auto firstFunctionFrame = [&](std::uint32_t prototype) {
            const auto found = functionFrames.find(prototype);
            return found == functionFrames.end() || found->second.empty()
                ? std::uint32_t{0}
                : found->second.front();
        };
        auto emitFunctionParameters = [&](std::uint32_t parameterCount, bool vararg) {
            for (std::uint32_t parameter = 0; parameter < parameterCount; ++parameter)
            {
                if (parameter != 0)
                    source << ", ";
                source << "arg" << parameter + 1;
            }
            if (vararg)
            {
                if (parameterCount != 0)
                    source << ", ";
                source << "...";
            }
        };

        std::unordered_set<std::uint32_t> emittedDeclarations;
        std::function<void(std::uint32_t)> emitFunctionDeclaration;
        emitFunctionDeclaration = [&](std::uint32_t prototype) {
            if (!emittedDeclarations.insert(prototype).second)
                return;
            const auto definitionFound = declarationsByPrototype.find(prototype);
            const auto nameFound = closurePrototypeNames.find(prototype);
            if (definitionFound == declarationsByPrototype.end() ||
                nameFound == closurePrototypeNames.end())
            {
                return;
            }
            const SelectedClosurePrototype& definition = *definitionFound->second;
            const bool nested = nestedPrototypeSet.contains(prototype);
            source << (nested ? nameFound->second + " = function(" :
                                "local function " + nameFound->second + '(');
            emitFunctionParameters(definition.parameterCount, definition.vararg);
            source << ")\n";
            if (const auto children = nestedDeclarations.find(prototype);
                children != nestedDeclarations.end())
            {
                for (const std::uint32_t child : children->second)
                    emitFunctionDeclaration(child);
            }
            bool emittedBody = false;
            if (std::ostringstream* functionBody = functionBodyFor(
                    prototype, firstFunctionFrame(prototype));
                functionBody && functionBody->tellp() != std::streampos(0))
            {
                source << functionBody->view();
                emittedBody = true;
            }
            if (!emittedBody && !nestedDeclarations.contains(prototype))
                source << "return\n";
            source << "end\n";
        };

        for (const std::uint32_t prototype : topLevelDeclarations)
            emitFunctionDeclaration(prototype);
        if (const auto entryChildren = nestedDeclarations.find(autonomousEntryFunctionIndex);
            entryChildren != nestedDeclarations.end())
        {
            for (const std::uint32_t child : entryChildren->second)
                emitFunctionDeclaration(child);
        }
        // Defensive fallback for a closure whose parent metadata was partial:
        // publish it at file scope rather than silently dropping its body.
        for (const auto& [prototype, definition] : declarationsByPrototype)
        {
            (void)definition;
            emitFunctionDeclaration(prototype);
        }

        std::vector<std::uint32_t> unmatchedPrototypes;
        for (const auto& [key, functionBody] : functionBodies)
        {
            (void)functionBody;
            if (key.functionIndex != autonomousEntryFunctionIndex &&
                !declarationsByPrototype.contains(key.functionIndex))
            {
                unmatchedPrototypes.push_back(key.functionIndex);
            }
        }
        std::sort(unmatchedPrototypes.begin(), unmatchedPrototypes.end());
        unmatchedPrototypes.erase(
            std::unique(unmatchedPrototypes.begin(), unmatchedPrototypes.end()),
            unmatchedPrototypes.end()
        );
        for (const std::uint32_t prototype : unmatchedPrototypes)
        {
            const std::uint32_t frameSerial = firstFunctionFrame(prototype);
            const auto named = functionFrameNames.find(
                FunctionFrameKey{prototype, frameSerial}
            );
            const std::string name = named == functionFrameNames.end()
                ? "generated_prototype_" + std::to_string(prototype)
                : named->second;
            const auto parameterCount = closurePrototypeParameterCounts.find(prototype);
            source << "local function " << name << '(';
            if (parameterCount == closurePrototypeParameterCounts.end())
                source << "...";
            else
                emitFunctionParameters(parameterCount->second, false);
            source << ")\n";
            if (std::ostringstream* functionBody = functionBodyFor(prototype, frameSerial))
                source << functionBody->view();
            source << "end\n";
        }

        std::vector<std::pair<FunctionFrameKey, std::string>> extraFrames;
        for (const auto& [key, name] : functionFrameNames)
        {
            const auto frames = functionFrames.find(key.functionIndex);
            if (frames != functionFrames.end() && !frames->second.empty() &&
                key.frameSerial != frames->second.front())
            {
                extraFrames.emplace_back(key, name);
            }
        }
        std::sort(
            extraFrames.begin(), extraFrames.end(),
            [](const auto& left, const auto& right) {
                if (left.first.functionIndex != right.first.functionIndex)
                    return left.first.functionIndex < right.first.functionIndex;
                return left.first.frameSerial < right.first.frameSerial;
            }
        );
        for (const auto& [key, name] : extraFrames)
        {
            const auto definition = declarationsByPrototype.find(key.functionIndex);
            const auto parameterCount = closurePrototypeParameterCounts.find(key.functionIndex);
            source << name << " = function(";
            if (definition != declarationsByPrototype.end())
            {
                emitFunctionParameters(
                    definition->second->parameterCount,
                    definition->second->vararg
                );
            }
            else if (parameterCount == closurePrototypeParameterCounts.end())
                source << "...";
            else
                emitFunctionParameters(parameterCount->second, false);
            source << ")\n";
            if (std::ostringstream* functionBody = functionBodyFor(
                    key.functionIndex, key.frameSerial))
            {
                source << functionBody->view();
            }
            source << "end\n";
        }

        if (const auto entryFrames = functionFrames.find(autonomousEntryFunctionIndex);
            entryFrames != functionFrames.end())
        {
            for (const std::uint32_t frameSerial : entryFrames->second)
            {
                if (std::ostringstream* entryBody = functionBodyFor(
                        autonomousEntryFunctionIndex, frameSerial))
                {
                    source << entryBody->view();
                }
            }
        }
        source << unownedBody.view();

        result.source = source.str();

        // Keep the selected original bytecode as a structural audit view, but
        // do not substitute it for the concrete survivor. A virtualized
        // dispatcher can execute one static PC with hundreds of different
        // decoded values; decompiling that sparse dispatcher loses the exact
        // C-closure calls and strings recovered by the immutable write graph.
        result.survivingFunctionCount = survivingFunctions.size();
        const std::span<const std::uint8_t> originalBytecode{
            reinterpret_cast<const std::uint8_t*>(compiledBytecode.data()),
            compiledBytecode.size(),
        };
        LuauBytecodeSliceResult sliced = sliceLuauBytecodeByLocations(
            originalBytecode,
            orderedStructuredLocations,
            observedBranches,
            true
        );
        if (!sliced.ok)
        {
            result.error = "unable to retain the structured autonomous bytecode: " +
                sliced.error;
            return result;
        }
        result.structuredBytecode = std::move(sliced.bytecode);

        Luau::CompileOptions compileOptions;
        compileOptions.optimizationLevel = 0;
        compileOptions.debugLevel = 2;
        std::string survivor = Luau::compile(result.source, compileOptions);
        if (survivor.empty() || survivor.front() == '\0')
        {
            result.error = survivor.size() > 1
                ? "unable to lower the function-scoped autonomous write graph to Luau bytecode: " +
                    survivor.substr(1)
                : "unable to lower the function-scoped autonomous write graph to Luau bytecode";
            return result;
        }
        result.survivingBytecode.assign(survivor.begin(), survivor.end());
        result.ok = true;
        return result;
    }

    [[nodiscard]] SegmentedDecompileSnapshot makeSegmentedDecompileSnapshot(
        std::size_t instructionCursor, std::size_t callCursor) const
    {
        SegmentedDecompileSnapshot snapshot;
        snapshot.luauVersion = CUSTOM_LUAU_SOURCE_VERSION;
        snapshot.flags = publishedFlags.load(std::memory_order_acquire);
        snapshot.status = publishedStatus.load(std::memory_order_acquire);
        snapshot.totalExecutedInstructions = publishedInstructionCount.load(std::memory_order_acquire);
        snapshot.includeComments = config.includeDecompilerComments;
        {
            std::lock_guard lock(decompileSnapshotMutex);
            snapshot.compiledBytecode.assign(compiledBytecode.begin(), compiledBytecode.end());
            snapshot.chunkName = chunk;
            snapshot.executionError = finalError;
        }
        {
            std::lock_guard lock(segmentedDecompileMutex);
            instructionCursor = std::min(instructionCursor, segmentedInstructions.size());
            callCursor = std::min(callCursor, segmentedCalls.size());
            snapshot.instructions.assign(segmentedInstructions.begin() + static_cast<std::ptrdiff_t>(instructionCursor), segmentedInstructions.end());
            snapshot.calls.assign(segmentedCalls.begin() + static_cast<std::ptrdiff_t>(callCursor), segmentedCalls.end());
            snapshot.nextInstructionCursor = segmentedInstructions.size();
            snapshot.nextCallCursor = segmentedCalls.size();
        }
        return snapshot;
    }

    void recordReassemblyInstruction(ThreadTrace& trace, const FrameTrace& frame, int depth,
        const PendingInstruction& pending, bool confirmed)
    {
        if (!config.writeReassembly && !config.captureReassembly && !config.writePureReassembly)
            return;

        if (config.writeReassembly || config.captureReassembly)
        {
            ReassemblyInstruction record;
            record.instructionNumber = instructions;
            record.threadId = static_cast<std::uint32_t>(trace.id);
            record.frameSerial = frame.serial;
            record.protoId = internString(protoName(frame.proto));
            record.sourceId = internString(pending.source);
            record.rawInstruction = pending.instruction;
            record.auxiliary = pending.auxiliary;
            record.depth = depth;
            record.pc = pending.pc;
            record.line = pending.line;
            record.confirmed = confirmed ? 1 : 0;
            reassemblyInstructions.push_back(record);
        }

        if (config.writePureReassembly)
            pureReassemblyInstructions.push_back(formatLuauAssemblyInstruction(pending.instruction, pending.auxiliary));
    }

    template<typename T>
    static void writeBinary(std::ofstream& stream, const T& value)
    {
        stream.write(reinterpret_cast<const char*>(&value), static_cast<std::streamsize>(sizeof(T)));
    }

    static void writeBinaryString(std::ofstream& stream, std::string_view value)
    {
        const std::uint32_t size = static_cast<std::uint32_t>(std::min<std::size_t>(value.size(), 0xffffffffu));
        writeBinary(stream, size);
        stream.write(value.data(), static_cast<std::streamsize>(size));
    }

    template<typename T>
    static void appendBinary(std::vector<std::uint8_t>& outputBytes, const T& value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        const auto* begin = reinterpret_cast<const std::uint8_t*>(&value);
        outputBytes.insert(outputBytes.end(), begin, begin + sizeof(T));
    }

    static void appendBinaryString(std::vector<std::uint8_t>& outputBytes, std::string_view value)
    {
        const std::uint32_t size = static_cast<std::uint32_t>(std::min<std::size_t>(value.size(), 0xffffffffu));
        appendBinary(outputBytes, size);
        const auto* begin = reinterpret_cast<const std::uint8_t*>(value.data());
        outputBytes.insert(outputBytes.end(), begin, begin + size);
    }

    [[nodiscard]] std::vector<std::uint8_t> serializeReassembly() const
    {
        if (!config.writeReassembly && !config.captureReassembly)
            return {};

        std::vector<std::uint8_t> outputBytes;
        outputBytes.reserve(compiledBytecode.size() + reassemblyInstructions.size() * sizeof(ReassemblyInstruction) + 1024);
        const std::array<std::uint8_t, 8> magic{'C','L','R','B','I','N','1',0};
        outputBytes.insert(outputBytes.end(), magic.begin(), magic.end());
        const std::uint32_t formatVersion = 1;
        std::uint32_t flags = 0;
        if (config.logAllInstructions) flags |= 1u << 0;
        if (wasTruncated) flags |= 1u << 1;
        if (finalTimedOut) flags |= 1u << 2;
        if (callbackFailed) flags |= 1u << 3;
        appendBinary(outputBytes, formatVersion);
        appendBinary(outputBytes, flags);
        appendBinary(outputBytes, finalStatus);
        const std::uint32_t reserved = 0;
        appendBinary(outputBytes, reserved);
        const std::uint64_t bytecodeSize = compiledBytecode.size();
        const std::uint64_t recordCount = reassemblyInstructions.size();
        const std::uint64_t stringCount = strings.size();
        appendBinary(outputBytes, bytecodeSize);
        appendBinary(outputBytes, recordCount);
        appendBinary(outputBytes, stringCount);
        appendBinaryString(outputBytes, CUSTOM_LUAU_SOURCE_VERSION);
        appendBinaryString(outputBytes, chunk);
        appendBinaryString(outputBytes, finalError);
        const auto* bytecodeBegin = reinterpret_cast<const std::uint8_t*>(compiledBytecode.data());
        outputBytes.insert(outputBytes.end(), bytecodeBegin, bytecodeBegin + compiledBytecode.size());
        for (const std::string& text : strings)
            appendBinaryString(outputBytes, text);
        for (const ReassemblyInstruction& record : reassemblyInstructions)
            appendBinary(outputBytes, record);
        return outputBytes;
    }

    [[nodiscard]] std::vector<std::uint8_t> serializeDecompileSnapshot() const
    {
        if (!config.captureReassembly && !config.writeReassembly)
            return {};

        std::lock_guard lock(decompileSnapshotMutex);
        std::vector<std::uint8_t> outputBytes;
        outputBytes.reserve(compiledBytecode.size() + chunk.size() + finalError.size() + 128);
        const std::array<std::uint8_t, 8> magic{'C','L','R','B','I','N','1',0};
        outputBytes.insert(outputBytes.end(), magic.begin(), magic.end());
        const std::uint32_t formatVersion = 1;
        const std::uint32_t flags = publishedFlags.load(std::memory_order_acquire);
        const std::int32_t status = publishedStatus.load(std::memory_order_acquire);
        const std::uint32_t reserved = 0;
        const std::uint64_t bytecodeSize = compiledBytecode.size();
        const std::uint64_t recordCount = publishedInstructionCount.load(std::memory_order_acquire);
        const std::uint64_t stringCount = 0;
        appendBinary(outputBytes, formatVersion);
        appendBinary(outputBytes, flags);
        appendBinary(outputBytes, status);
        appendBinary(outputBytes, reserved);
        appendBinary(outputBytes, bytecodeSize);
        appendBinary(outputBytes, recordCount);
        appendBinary(outputBytes, stringCount);
        appendBinaryString(outputBytes, CUSTOM_LUAU_SOURCE_VERSION);
        appendBinaryString(outputBytes, chunk);
        appendBinaryString(outputBytes, finalError);
        const auto* bytecodeBegin = reinterpret_cast<const std::uint8_t*>(compiledBytecode.data());
        outputBytes.insert(outputBytes.end(), bytecodeBegin, bytecodeBegin + compiledBytecode.size());
        return outputBytes;
    }

    void writeReassemblyFile()
    {
        if (!config.writeReassembly)
            return;

        const std::filesystem::path path = config.reassemblyOutputPath;
        if (!path.parent_path().empty())
        {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
        }

        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        if (!stream)
            return;
        const std::vector<std::uint8_t> bytes = serializeReassembly();
        stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    void writePureReassemblyFile()
    {
        if (!config.writePureReassembly)
            return;

        const std::filesystem::path path = config.pureReassemblyOutputPath;
        if (!path.parent_path().empty())
        {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
        }

        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        if (!stream)
            return;

        for (const std::string& instruction : pureReassemblyInstructions)
            stream << instruction << '\n';
    }

    void recordBacktrace(lua_State* thread, ThreadTrace& trace, const FrameTrace& frame, int depth,
        const PendingInstruction& pending, const std::vector<std::string>& postValues,
        const std::vector<TransferRecord>& transfers, const std::vector<CallRecord>& calls, bool confirmed)
    {
        if (!config.writeBacktrace)
            return;

        BacktraceInstruction record;
        record.sequence = backtraceInstructions.size();
        record.instructionNumber = instructions;
        record.rawInstruction = pending.instruction;
        record.auxiliary = pending.auxiliary;
        record.threadId = static_cast<std::uint32_t>(trace.id);
        record.frameSerial = frame.serial;
        record.protoId = internString(protoName(frame.proto));
        record.sourceId = internString(pending.source);
        record.namecallId = thread && thread->namecall ? internString(stringFromTString(thread->namecall)) : 0;
        record.depth = static_cast<std::uint16_t>(std::max(0, depth));
        record.pc = pending.pc;
        record.line = pending.line;
        record.confirmed = confirmed ? 1 : 0;
        const auto stackSlots = stackSlotIndex(thread, thread ? thread->top : nullptr, true);
        const auto activeBase = stackSlotIndex(thread, thread ? thread->base : nullptr, false);
        record.stackSlots = stackSlots ? static_cast<std::int32_t>(*stackSlots) : -1;
        record.activeBase = activeBase ? static_cast<std::int32_t>(*activeBase) : -1;

        record.registerOffset = static_cast<std::uint32_t>(backtraceRegisters.size());
        const int registerCount = frame.proto ? frame.proto->maxstacksize : 0;
        for (int reg = 0; reg < registerCount; ++reg)
        {
            BacktraceRegisterState state;
            state.reg = static_cast<std::uint16_t>(reg);
            const std::string value = reg < static_cast<int>(postValues.size()) ? postValues[reg] : "<unavailable>";
            state.valueId = internString(value);
            if (reg < static_cast<int>(frame.symbols.size()) && !frame.symbols[reg].empty())
            {
                state.symbolId = internString(frame.symbols[reg].text);
                state.valuePath = frame.symbols[reg].valuePath;
                if (frame.symbols[reg].pure) state.flags |= 1;
                if (frame.symbols[reg].persistent) state.flags |= 2;
                if (frame.symbols[reg].globalFunction) state.flags |= 4;
                if (frame.symbols[reg].vregDerived) state.flags |= 8;
                if (frame.symbols[reg].instanceDerived) state.flags |= 16;
            }
            const std::uint32_t regLocation = registerLocation(trace, frame, depth, reg);
            state.destinationHistory = destinationHistories[regLocation];
            state.writeNode = registerWriteVersion(regLocation);
            backtraceRegisters.push_back(state);
        }
        record.registerCount = static_cast<std::uint16_t>(registerCount);

        record.transferOffset = static_cast<std::uint32_t>(backtraceTransfers.size());
        backtraceTransfers.insert(backtraceTransfers.end(), transfers.begin(), transfers.end());
        record.transferCount = static_cast<std::uint16_t>(std::min<std::size_t>(transfers.size(), 65535));

        record.callOffset = static_cast<std::uint32_t>(backtraceCalls.size());
        backtraceCalls.insert(backtraceCalls.end(), calls.begin(), calls.end());
        record.callCount = static_cast<std::uint16_t>(std::min<std::size_t>(calls.size(), 65535));
        backtraceInstructions.push_back(record);
    }

    void writeBacktraceFile()
    {
        if (!config.writeBacktrace)
            return;
        const std::filesystem::path path = config.backtraceOutputPath;
        if (!path.parent_path().empty())
        {
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);
        }
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        if (!stream)
            return;

        stream << "Custom Luau control-flow backtrace\n"
               << "format_version: 2\n"
               << "luau_source_version: " << CUSTOM_LUAU_SOURCE_VERSION << '\n'
               << "chunk: \"" << escapeText(chunk, 500) << "\"\n"
               << "instruction_count: " << backtraceInstructions.size() << "\n"
               << "storage: numeric location/path/history nodes expanded only during export\n\n";

        for (const BacktraceInstruction& instruction : backtraceInstructions)
        {
            const std::string& proto = instruction.protoId < strings.size() ? strings[instruction.protoId] : strings[0];
            const std::string& source = instruction.sourceId < strings.size() ? strings[instruction.sourceId] : strings[0];
            stream << "instruction[" << instruction.sequence << "]:\n"
                   << "  execution: " << instruction.instructionNumber
                   << " confirmed=" << (instruction.confirmed ? "true" : "false") << '\n'
                   << "  context: T" << instruction.threadId << " frame=" << instruction.frameSerial
                   << " depth=" << instruction.depth << " pc=" << instruction.pc
                   << " line=" << instruction.line << " stack_slots=" << instruction.stackSlots
                   << " active_base=" << instruction.activeBase << '\n'
                   << "  proto: \"" << escapeText(proto, 200) << "\"\n"
                   << "  source: \"" << escapeText(source, 300) << "\"\n"
                   << "  bytecode: " << opcodeText(instruction.rawInstruction)
                   << " AUX=0x" << std::hex << instruction.auxiliary << std::dec << '\n';
            if (instruction.namecallId && instruction.namecallId < strings.size())
                stream << "  namecall: \"" << escapeText(strings[instruction.namecallId], 160) << "\"\n";

            stream << "  writes:\n";
            if (instruction.transferCount == 0)
                stream << "    none\n";
            for (std::uint32_t i = 0; i < instruction.transferCount; ++i)
            {
                const TransferRecord& transfer = backtraceTransfers[instruction.transferOffset + i];
                stream << "    " << locationText(transfer.destination) << " <= " << locationText(transfer.source) << '\n'
                       << "      destination_chain: " << locationText(transfer.destination) << ": "
                       << (isRegisterLocation(transfer.destination)
                            ? registerVersionHistoryText(transfer.destination, transfer.destinationWriteNode)
                            : historyText(transfer.destinationHistory)) << '\n'
                       << "      write_node: " << transfer.destinationWriteNode
                       << " source_write_node: " << transfer.sourceWriteNode << '\n'
                       << "      value_path: " << pathText(transfer.valuePath) << '\n';
            }

            stream << "  calls:\n";
            if (instruction.callCount == 0)
                stream << "    none\n";
            for (std::uint32_t i = 0; i < instruction.callCount; ++i)
            {
                const CallRecord& call = backtraceCalls[instruction.callOffset + i];
                stream << "    " << (call.globalCall ? "GLOBAL_FUNCTION_CALL" : "CALL")
                       << " function=" << locationText(call.functionLocation)
                       << " value=\"" << escapeText(call.functionValueId < strings.size() ? strings[call.functionValueId] : strings[0], 200) << "\"\n"
                       << "      function_path: " << pathText(call.functionPath) << '\n';
                for (std::uint32_t arg = 0; arg < call.argumentCount; ++arg)
                {
                    const CallArgumentRecord& argument = backtraceCallArguments[call.argumentOffset + arg];
                    stream << "      arg[" << (arg + 1) << "] R" << argument.reg
                           << " value=\"" << escapeText(argument.valueId < strings.size() ? strings[argument.valueId] : strings[0], 200) << "\"\n"
                           << "        register_chain: R" << argument.reg << ": "
                           << registerVersionHistoryText(argument.registerLocation, argument.writeNode) << '\n'
                           << "        current_write: " << argument.writeNode << '\n'
                           << "        resolved_origin: "
                           << resolvedOriginText(argument.writeNode) << '\n'
                           << "        value_path: " << pathText(argument.valuePath) << '\n';
                }
            }

            stream << "  registers_after:\n";
            for (std::uint32_t i = 0; i < instruction.registerCount; ++i)
            {
                const BacktraceRegisterState& state = backtraceRegisters[instruction.registerOffset + i];
                const std::uint32_t regLocation = internLocation({LocationKind::Register, instruction.threadId,
                    instruction.frameSerial, instruction.depth, state.reg, 0, 0});
                stream << "    R" << state.reg << " = \""
                       << escapeText(state.valueId < strings.size() ? strings[state.valueId] : strings[0], 180) << "\"";
                if (state.symbolId && state.symbolId < strings.size())
                    stream << " symbol=" << strings[state.symbolId]
                           << " pure=" << ((state.flags & 1) ? "true" : "false")
                           << " persistent=" << ((state.flags & 2) ? "true" : "false")
                           << " global_function=" << ((state.flags & 4) ? "true" : "false")
                           << " vreg=" << ((state.flags & 8) ? "true" : "false")
                           << " instance=" << ((state.flags & 16) ? "true" : "false");
                stream << '\n'
                       << "      destination_chain: " << locationText(regLocation) << ": "
                       << registerVersionHistoryText(regLocation, state.writeNode) << '\n'
                       << "      current_write: " << state.writeNode << '\n'
                       << "      value_path: " << pathText(state.valuePath) << '\n';
            }
            stream << '\n';
        }
    }

    void commitOutputs(bool force)
    {
        const auto now = std::chrono::steady_clock::now();
        if (!force && now < nextOutputCommit)
            return;

        commitTextOutput();
        writeBacktraceFile();
        writeReassemblyFile();
        writePureReassemblyFile();
        nextOutputCommit = now + std::chrono::seconds(5);
    }

    void appendOriginDiscoveries(DeferredTextStream& semantic, const std::vector<OriginDiscovery>& discoveries,
        std::vector<std::uint64_t>& supplementalDefinitionIds)
    {
        int maximumArgument = 0;
        for (const OriginDiscovery& discovery : discoveries)
            maximumArgument = std::max(maximumArgument, discovery.argumentIndex);
        std::vector<std::size_t> counts(static_cast<std::size_t>(maximumArgument + 1), 0);
        for (const OriginDiscovery& discovery : discoveries)
            ++counts[static_cast<std::size_t>(discovery.argumentIndex)];
        for (int argument = 1; argument <= maximumArgument; ++argument)
            if (counts[static_cast<std::size_t>(argument)] != 0)
                semantic << " origin_arg" << argument << "_count=" << counts[static_cast<std::size_t>(argument)];

        std::unordered_map<int, std::size_t> ordinal;
        for (const OriginDiscovery& discovery : discoveries)
        {
            const std::size_t index = ++ordinal[discovery.argumentIndex];
            semantic << " origin_arg" << discovery.argumentIndex << '[' << index << "]=R"
                     << discovery.registerIndex << "<-" << discovery.slotLabel
                     << "@I" << discovery.historyInstruction << "[write=" << discovery.writeNode << ']';
            if (discovery.symbolId != 0)
            {
                supplementalDefinitionIds.push_back(discovery.symbolId);
                semantic << "{S" << discovery.symbolId;
                if (discovery.created) semantic << ",new";
                if (discovery.attachedToArgument) semantic << ",attached";
                semantic << '}';
            }
            semantic << " path=\"" << escapeText(discovery.originPath, 500) << '"';
        }
    }

    void finalizeInstruction(lua_State* thread, ThreadTrace& trace, int depth, FrameTrace& frame,
        const std::vector<ValueFingerprint>& postIdentities, bool confirmed,
        bool postStateAvailable = true, int observedNextPc = -1)
    {
        if (!frame.pending.valid || !frame.proto)
            return;

        PendingInstruction pending = std::move(frame.pending);
        frame.pending = {};
        ++instructions;
        if (config.autonomousBranchDepth > 0 && frame.proto->bytecodeid >= 0)
            autonomousExecutedFunctions.insert(static_cast<std::uint32_t>(frame.proto->bytecodeid));
        publishedInstructionCount.store(instructions, std::memory_order_release);

        const int opcode = LUAU_INSN_OP(pending.instruction);
        const int a = LUAU_INSN_A(pending.instruction);
        const int b = LUAU_INSN_B(pending.instruction);
        const int c = LUAU_INSN_C(pending.instruction);
        const int registerCount = frame.proto->maxstacksize;
        auto valid = [&](int reg) { return reg >= 0 && reg < registerCount; };

        if (config.autonomousBranchDepth > 0 && frame.proto->bytecodeid >= 0 &&
            pending.pc >= 0 && pending.pc < frame.proto->sizecode)
        {
            const std::uint64_t encodedLocation =
                (static_cast<std::uint64_t>(
                    static_cast<std::uint32_t>(frame.proto->bytecodeid)) << 32u) |
                static_cast<std::uint32_t>(pending.pc);
            if (isAutonomousStructuralOpcode(opcode))
                autonomousStructuralLocations.insert(encodedLocation);

            if (confirmed && observedNextPc >= 0 &&
                isAutonomousConditionalOpcode(opcode))
            {
                const int fallthrough = pending.pc + Luau::getOpLength(
                    static_cast<LuauOpcode>(opcode));
                const int target = Luau::getJumpTarget(pending.instruction, pending.pc);
                std::uint8_t& outcomes = autonomousObservedBranches[encodedLocation];
                if (observedNextPc == fallthrough)
                    outcomes |= 1u;
                if (target >= 0 && observedNextPc == target)
                    outcomes |= 2u;
            }
        }

        appendRecent(trace, pending.instruction, depth, pending.pc);

        std::vector<Symbol> regularBeforeSymbols;
        if (!config.autonomousAnalysisOnly)
            regularBeforeSymbols = frame.symbols;
        std::vector<Symbol>& beforeSymbols = config.autonomousAnalysisOnly
            ? frame.beforeSymbolScratch
            : regularBeforeSymbols;
        if (config.autonomousAnalysisOnly)
        {
            for (int reg : frame.beforeSymbolScratchUsed)
            {
                if (reg >= 0 && reg < static_cast<int>(beforeSymbols.size()))
                    beforeSymbols[reg] = {};
            }
            frame.beforeSymbolScratchUsed.clear();
            beforeSymbols.resize(frame.symbols.size());
        }

        std::bitset<256> capturedBeforeSymbols;
        auto captureBeforeSymbol = [&](int reg) {
            if (!config.autonomousAnalysisOnly || !valid(reg) ||
                capturedBeforeSymbols.test(static_cast<std::size_t>(reg)))
            {
                return;
            }
            capturedBeforeSymbols.set(static_cast<std::size_t>(reg));
            frame.beforeSymbolScratchUsed.push_back(reg);
            beforeSymbols[reg] = frame.symbols[reg];
        };
        for (int reg : pending.usage.reads)
            captureBeforeSymbol(reg);
        for (int reg : pending.usage.writes)
            captureBeforeSymbol(reg);
        auto setBeforeSymbol = [&](int reg, const Symbol& symbol) {
            if (!valid(reg))
                return;
            captureBeforeSymbol(reg);
            beforeSymbols[reg] = symbol;
        };

        std::vector<TransferRecord> transfers;
        std::vector<CallRecord> calls;
        DeferredTextStream semantic(!config.autonomousAnalysisOnly);
        std::vector<std::uint64_t> supplementalDefinitionIds;
        std::vector<std::string> fullSymbolizationAnnotations;
        bool semanticInteresting = false;
        std::bitset<256> explicitlyAssigned;

        bool hasOutputReinforcementRead = false;
        bool allOutputReinforcementReadsAccepted = true;
        std::uint64_t minimumOutputReferences = std::numeric_limits<std::uint64_t>::max();
        auto observeOutputReinforcementRead = [&](Symbol& symbol, bool tableEntry = false) {
            if (config.vregOutputReinforcement == 0 || symbol.empty() ||
                (!tableEntry && !symbol.vregDerived))
                return;
            hasOutputReinforcementRead = true;
            noteOutputReference(symbol);
            minimumOutputReferences = std::min(minimumOutputReferences, symbol.outputReferences);
            if (symbol.outputReferences < config.vregOutputReinforcement)
                allOutputReinforcementReadsAccepted = false;
        };
        if (config.vregOutputReinforcement != 0)
        {
            for (int reg : pending.usage.reads)
            {
                if (!valid(reg))
                    continue;
                observeOutputReinforcementRead(frame.symbols[reg]);
                setBeforeSymbol(reg, frame.symbols[reg]);
            }
        }
        const auto outputReinforcedNow = [&] {
            return config.vregOutputReinforcement == 0 ||
                (hasOutputReinforcementRead && allOutputReinforcementReadsAccepted);
        };
        const Symbol emptyBeforeSymbol;
        auto beforeSymbol = [&](int reg) -> const Symbol& {
            return valid(reg) ? beforeSymbols[reg] : emptyBeforeSymbol;
        };
        auto assign = [&](int reg, Symbol symbol) {
            if (valid(reg))
            {
                frame.symbols[reg] = std::move(symbol);
                explicitlyAssigned.set(static_cast<std::size_t>(reg));
            }
        };
        auto clear = [&](int reg) {
            if (valid(reg))
            {
                frame.symbols[reg] = {};
                explicitlyAssigned.set(static_cast<std::size_t>(reg));
            }
        };
        auto regLoc = [&](int reg) { return registerLocation(trace, frame, depth, reg); };
        constexpr std::uint32_t unresolvedWriteVersion =
            std::numeric_limits<std::uint32_t>::max();
        std::vector<std::uint32_t>& writeVersionsBefore = frame.writeVersionScratch;
        writeVersionsBefore.resize(static_cast<std::size_t>(std::max(0, registerCount)));
        std::fill(writeVersionsBefore.begin(), writeVersionsBefore.end(), unresolvedWriteVersion);
        auto captureWriteVersionBefore = [&](int reg) {
            if (!valid(reg))
                return;
            std::uint32_t& version =
                writeVersionsBefore[static_cast<std::size_t>(reg)];
            if (version == unresolvedWriteVersion)
                version = registerWriteVersion(regLoc(reg));
        };
        // These are the only registers this instruction can consult or
        // replace. Capture their exact versions before any transfer below can
        // update currentRegisterWrite; resolving them lazily after a write
        // would accidentally point an input edge back at the new destination.
        for (int reg : pending.usage.reads)
            captureWriteVersionBefore(reg);
        for (int reg : pending.usage.writes)
            captureWriteVersionBefore(reg);
        auto preId = [&](int reg) -> ValueFingerprint {
            return valid(reg) && reg < static_cast<int>(pending.preIdentities.size()) ? pending.preIdentities[reg] : ValueFingerprint{};
        };
        auto exactRegisterWriteBefore = [&](int reg) -> std::uint32_t {
            if (!valid(reg))
                return 0;
            std::uint32_t& version =
                writeVersionsBefore[static_cast<std::size_t>(reg)];
            if (version == unresolvedWriteVersion)
            {
                // Opcode-specific operands should be represented in Usage.
                // Retain a defensive lookup for malformed/extended bytecode,
                // while keeping all normal reads anchored above.
                version = registerWriteVersion(regLoc(reg));
            }
            return version;
        };
        if (config.autonomousBranchDepth > 0 && frame.proto->bytecodeid >= 0 &&
            pending.pc >= 0 && pending.pc < frame.proto->sizecode &&
            isAutonomousStructuralOpcode(opcode))
        {
            const std::uint64_t encodedLocation =
                (static_cast<std::uint64_t>(
                    static_cast<std::uint32_t>(frame.proto->bytecodeid)) << 32u) |
                static_cast<std::uint32_t>(pending.pc);
            std::vector<AutonomousStructuralOperandVersion>& operands =
                autonomousStructuralOperands[encodedLocation];
            for (int reg : pending.usage.reads)
            {
                if (!valid(reg))
                    continue;
                const std::uint32_t writeNode = exactRegisterWriteBefore(reg);
                if (writeNode == 0)
                    continue;
                const auto found = std::find_if(
                    operands.begin(), operands.end(), [&](const auto& operand) {
                        return operand.registerIndex == static_cast<std::uint16_t>(reg);
                    });
                if (found == operands.end())
                {
                    operands.push_back({
                        static_cast<std::uint16_t>(reg), writeNode, writeNode});
                }
                else
                    found->latestWriteNode = writeNode;
            }
        }
        if (config.virtualMachineAnalysisOnly && confirmed && observedNextPc >= 0 &&
            isAutonomousConditionalOpcode(opcode))
        {
            VmBranchRecord branch;
            branch.instruction = instructions;
            branch.frameSerial = frame.serial;
            if (frame.proto->bytecodeid >= 0 && pending.pc >= 0)
            {
                branch.functionIndex = static_cast<std::uint32_t>(
                    frame.proto->bytecodeid);
                branch.programCounter = static_cast<std::uint32_t>(pending.pc);
            }
            branch.opcode = static_cast<std::uint8_t>(opcode);
            const int jumpTargetPc = Luau::getJumpTarget(pending.instruction, pending.pc);
            branch.jumped = observedNextPc == jumpTargetPc ? 1 : 0;
            branch.negated = LUAU_INSN_AUX_NOT(pending.auxiliary) ? 1 : 0;
            if (valid(a))
                branch.firstWriteNode = exactRegisterWriteBefore(a);
            if (opcode == LOP_JUMPIFEQ || opcode == LOP_JUMPIFLE ||
                opcode == LOP_JUMPIFLT || opcode == LOP_JUMPIFNOTEQ ||
                opcode == LOP_JUMPIFNOTLE || opcode == LOP_JUMPIFNOTLT)
            {
                const int other = static_cast<int>(pending.auxiliary & 0xffu);
                if (valid(other))
                    branch.secondWriteNode = exactRegisterWriteBefore(other);
            }
            else if (opcode == LOP_JUMPXEQKNIL)
                branch.constantValueId = internString("nil:nil");
            else if (opcode == LOP_JUMPXEQKB)
            {
                branch.constantValueId = internString(
                    LUAU_INSN_AUX_KB(pending.auxiliary)
                        ? "boolean:true"
                        : "boolean:false"
                );
            }
            else if ((opcode == LOP_JUMPXEQKN || opcode == LOP_JUMPXEQKS) &&
                static_cast<int>(LUAU_INSN_AUX_KV(pending.auxiliary)) < frame.proto->sizek)
            {
                branch.constantValueId = internString(formatValue(
                    &frame.proto->k[LUAU_INSN_AUX_KV(pending.auxiliary)]
                ));
            }
            vmBranches.push_back(branch);
        }
        auto sourceWriteBefore = [&](std::uint32_t location) -> std::uint32_t {
            if (location != 0 && location < locations.size())
            {
                const LocationKey& key = locations[location];
                if (key.kind == LocationKind::Register && key.thread == static_cast<std::uint32_t>(trace.id) &&
                    key.frame == frame.serial && key.depth == depth && key.index >= 0 && key.index < registerCount)
                    return exactRegisterWriteBefore(key.index);
            }
            return registerWriteVersion(location);
        };
        auto postId = [&](int reg) -> ValueFingerprint {
            return valid(reg) && reg < static_cast<int>(postIdentities.size()) ? postIdentities[reg] : preId(reg);
        };
        auto postValue = [&](int reg) -> std::string {
            if (confirmed && postStateAvailable)
                return valueAfter(thread, thread ? thread->ci : nullptr, reg);
            return valueBefore(pending, reg);
        };
        auto postRaw = [&](int reg) -> const TValue* {
            return confirmed && postStateAvailable
                ? rawValueAfter(thread, thread ? thread->ci : nullptr, reg)
                : nullptr;
        };
        auto autonomousOperand = [&](int reg) {
            AutonomousOperand operand;
            if (valid(reg))
            {
                operand.writeNode = exactRegisterWriteBefore(reg);
                operand.observedValue = valueBefore(pending, reg);
                operand.fallbackExpression = autonomousValueExpression(operand.observedValue);
            }
            return operand;
        };
        auto autonomousReceiverExpression = [&](int reg) {
            if (valid(reg) && !beforeSymbols[reg].nativePath.empty())
                return beforeSymbols[reg].nativePath;
            return valid(reg)
                ? autonomousValueExpression(valueBefore(pending, reg))
                : std::string{"nil"};
        };
        auto recordSimple = [&](int destinationReg, std::uint32_t sourceLocation, std::uint32_t path,
            std::uint8_t kind, std::uint32_t operationLocation = 0,
            const TableLoadSnapshot* tableLoad = nullptr,
            bool structuralOperand = false) -> std::uint32_t {
            if (valid(destinationReg))
                return recordTransfer(transfers, regLoc(destinationReg), sourceLocation, path, kind,
                    tableLoad, operationLocation, sourceWriteBefore(sourceLocation),
                    structuralOperand);
            return 0;
        };
        auto recordLuaPostCallSlots = [&](int callBase, int resultCount, int callPc) {
            if (config.autonomousBranchDepth <= 0 || pending.luaPostCallSlots.empty())
                return;

            for (std::size_t childRegister = 0;
                 childRegister < pending.luaPostCallSlots.size();
                 ++childRegister)
            {
                const int parentRegister = callBase + 1 + static_cast<int>(childRegister);
                if (!valid(parentRegister) ||
                    (parentRegister >= callBase && parentRegister < callBase + resultCount) ||
                    preId(parentRegister) == postId(parentRegister))
                {
                    continue;
                }

                // Capture the caller's exact pre-call version before replacing
                // it with the child frame's final aliased stack-slot version.
                (void)exactRegisterWriteBefore(parentRegister);
                const VersionedWriteSource& source =
                    pending.luaPostCallSlots[childRegister];
                const std::uint32_t operation = textLocation(
                    LocationKind::Operation,
                    "LUA_POST_CALL_SLOT[R" + std::to_string(parentRegister) +
                        "<-childR" + std::to_string(childRegister) + "]@I" +
                        std::to_string(instructions)
                );
                const std::uint32_t node = recordRegisterWrite(
                    regLoc(parentRegister),
                    source.location,
                    source.writeNode,
                    nullptr,
                    operation,
                    27,
                    true
                );
                rememberAutonomousNodeName(node, frame.proto, callPc, parentRegister, frame.serial);
                rememberAutonomousNodeValue(
                    node, postValue(parentRegister), postId(parentRegister));
                attachAutonomousTableState(node, postId(parentRegister));
                clear(parentRegister);
            }
        };
        auto recordAutonomousTableStore = [&](int tableReg,
            std::uint32_t slotLocation, std::uint32_t keyLocation,
            std::uint32_t keyWriteNode, int valueReg) {
            if (config.autonomousBranchDepth <= 0 || !valid(tableReg) || !valid(valueReg) ||
                preId(tableReg).type != LUA_TTABLE)
            {
                return;
            }
            const std::uint32_t tableLocation = regLoc(tableReg);
            const std::uint32_t operationLocation = textLocation(
                LocationKind::Operation,
                "TABLE_SET@I" + std::to_string(instructions)
            );
            const std::uint32_t exactReceiverWrite = exactRegisterWriteBefore(tableReg);
            const std::uint32_t previousTableState = autonomousTableState(preId(tableReg));
            std::uint32_t primaryLocation = tableLocation;
            std::uint32_t primaryWriteNode = exactReceiverWrite;
            if (previousTableState != 0 && previousTableState < registerWriteNodes.size())
            {
                const RegisterWriteNode previousState = registerWriteNodes.get(previousTableState);
                primaryLocation = previousState.destination;
                primaryWriteNode = previousTableState;
            }
            const std::uint32_t nodeId = recordRegisterWrite(
                tableLocation,
                primaryLocation,
                primaryWriteNode,
                nullptr,
                operationLocation,
                21,
                true
            );
            if (primaryLocation != tableLocation || primaryWriteNode != exactReceiverWrite)
            {
                recordRegisterWrite(
                    tableLocation,
                    tableLocation,
                    exactReceiverWrite,
                    nullptr,
                    operationLocation,
                    24,
                    false,
                    true
                );
            }
            recordRegisterWrite(
                tableLocation,
                keyLocation,
                keyWriteNode,
                nullptr,
                operationLocation,
                22,
                false,
                true
            );
            recordRegisterWrite(
                tableLocation,
                regLoc(valueReg),
                exactRegisterWriteBefore(valueReg),
                nullptr,
                operationLocation,
                23,
                false,
                true
            );
            rememberAutonomousNodeName(nodeId, frame.proto, pending.pc, tableReg, frame.serial);
            rememberAutonomousNodeValue(nodeId, postValue(tableReg), postId(tableReg));
            autonomousTableStates[preId(tableReg)] = nodeId;

            // Give every concrete table entry its own immutable write
            // history. A later GETTABLE can now point directly at the exact
            // value-producing SETTABLE version instead of depending on a
            // coarse table-wide mutation chain whose value edge may be lost
            // at finite branch depth.
            const std::uint32_t slotOperationLocation = textLocation(
                LocationKind::Operation,
                "TABLE_SLOT_VALUE@I" + std::to_string(instructions)
            );
            const std::uint32_t slotNode = recordRegisterWrite(
                slotLocation,
                regLoc(valueReg),
                exactRegisterWriteBefore(valueReg),
                nullptr,
                slotOperationLocation,
                23,
                true,
                true
            );
            recordRegisterWrite(
                slotLocation,
                tableLocation,
                nodeId,
                nullptr,
                slotOperationLocation,
                21
            );
            recordRegisterWrite(
                slotLocation,
                keyLocation,
                keyWriteNode,
                nullptr,
                slotOperationLocation,
                22,
                false,
                true
            );
            rememberAutonomousNodeValue(slotNode, postValue(valueReg), postId(valueReg));
        };
        auto markRelevantReg = [&](int reg) {
            if (valid(reg)) markRelevant(frame.symbols[reg]);
        };
        auto pairPromote = [&](std::string_view operation) {
            std::vector<int> promoted;
            if (!config.pairSymbolize)
                return promoted;

            const bool hasSymbolizedOperand = std::any_of(pending.usage.reads.begin(), pending.usage.reads.end(),
                [&](int reg) { return valid(reg) && !beforeSymbols[reg].empty(); });
            if (!hasSymbolizedOperand)
                return promoted;

            for (int reg : pending.usage.reads)
            {
                if (!valid(reg) || !beforeSymbols[reg].empty())
                    continue;
                const std::string label = std::string(operation) + ":R" + std::to_string(reg) +
                    "@I" + std::to_string(instructions);
                const std::uint32_t pairLoc = textLocation(LocationKind::Pair, label,
                    static_cast<std::uint32_t>(reg));
                Symbol pair = makeRoot("pair:" + std::string(operation) + ":R" + std::to_string(reg),
                    valueBefore(pending, reg), preId(reg), false, false, false,
                    pairLoc, regLoc(reg));
                setBeforeSymbol(reg, pair);
                frame.symbols[reg] = pair;
                promoted.push_back(reg);
                ++pairSymbolsCreated;
            }
            return promoted;
        };
        auto symbolizeTriggerOperands = [&](std::string_view eventName, std::string_view operation,
            const std::vector<int>& operandRegisters, int resultRegister) {
            std::vector<OriginDiscovery> allDiscoveries;
            std::ostringstream annotation;
            annotation << eventName << ' ' << operation << " I" << instructions;
            int argumentIndex = 0;
            int promotedCount = 0;

            for (int reg : operandRegisters)
            {
                ++argumentIndex;
                if (!valid(reg))
                    continue;

                std::vector<OriginDiscovery> discoveries = symbolizeArgumentOrigins(
                    trace,
                    frame,
                    depth,
                    argumentIndex,
                    reg,
                    preId(reg),
                    beforeSymbols
                );

                std::vector<Symbol> tableOrigins;
                for (OriginDiscovery& discovery : discoveries)
                {
                    if (discovery.symbolId == 0)
                        continue;
                    auto catalog = symbolCatalog.find(discovery.symbolId);
                    if (catalog == symbolCatalog.end())
                        continue;
                    if (std::none_of(tableOrigins.begin(), tableOrigins.end(), [&](const Symbol& candidate) {
                            return candidate.id == catalog->second.id;
                        }))
                    {
                        tableOrigins.push_back(catalog->second);
                    }
                    discovery.attachedToArgument = true;
                }

                Symbol promoted = beforeSymbol(reg);
                const std::string triggerLabel = std::string(eventName) + ':' +
                    std::string(operation) + ":R" + std::to_string(reg) +
                    "@I" + std::to_string(instructions);
                const std::uint32_t triggerLocation = textLocation(
                    LocationKind::Operation,
                    triggerLabel,
                    static_cast<std::uint32_t>(reg)
                );

                if (!tableOrigins.empty())
                {
                    std::vector<Symbol> inputs;
                    if (!promoted.empty())
                        inputs.push_back(promoted);
                    for (const Symbol& origin : tableOrigins)
                    {
                        if (std::none_of(inputs.begin(), inputs.end(), [&](const Symbol& candidate) {
                                return candidate.id == origin.id;
                            }))
                        {
                            inputs.push_back(origin);
                        }
                    }
                    promoted = makeDerived(
                        std::string(eventName) + ':' + std::string(operation) + ":arg" +
                            std::to_string(argumentIndex),
                        inputs,
                        valueBefore(pending, reg),
                        preId(reg),
                        triggerLocation,
                        regLoc(reg),
                        true
                    );
                }
                else if (promoted.empty())
                {
                    const std::uint32_t originLocation = !discoveries.empty() &&
                            discoveries.front().originLocation != 0
                        ? discoveries.front().originLocation
                        : triggerLocation;
                    promoted = makeRoot(
                        std::string(eventName) + ':' + std::string(operation) + ":arg" +
                            std::to_string(argumentIndex),
                        valueBefore(pending, reg),
                        preId(reg),
                        false,
                        false,
                        false,
                        originLocation,
                        regLoc(reg)
                    );
                }

                if (!promoted.empty())
                {
                    promoted.lastRelevantUse = instructions;
                    setBeforeSymbol(reg, promoted);
                    frame.symbols[reg] = promoted;
                    catalogSymbol(promoted);
                    observeOutputReinforcementRead(frame.symbols[reg]);
                    setBeforeSymbol(reg, frame.symbols[reg]);
                    ++promotedCount;
                }

                annotation << " arg" << argumentIndex << "=R" << reg
                           << " value=\"" << escapeText(valueBefore(pending, reg), 300) << '"';
                if (!promoted.empty())
                    annotation << " symbol=S" << promoted.id;
                if (!discoveries.empty())
                {
                    annotation << " origins=";
                    for (std::size_t index = 0; index < discoveries.size(); ++index)
                    {
                        if (index != 0)
                            annotation << ',';
                        annotation << discoveries[index].slotLabel;
                    }
                }
                allDiscoveries.insert(
                    allDiscoveries.end(),
                    std::make_move_iterator(discoveries.begin()),
                    std::make_move_iterator(discoveries.end())
                );
            }

            if (promotedCount == 0)
                return;

            if (valid(resultRegister))
            {
                annotation << " result=R" << resultRegister
                           << " value=\"" << escapeText(postValue(resultRegister), 300) << '"';
            }
            semantic << (semantic.tellp() != std::streampos(0) ? " " : "")
                     << eventName << ' ' << operation << " args=" << promotedCount;
            for (int reg : operandRegisters)
            {
                if (valid(reg) && !beforeSymbols[reg].empty())
                    semantic << " R" << reg << "{S" << beforeSymbols[reg].id << '}';
            }
            if (valid(resultRegister))
            {
                semantic << " result=R" << resultRegister
                         << " value=\"" << escapeText(postValue(resultRegister), 300) << '"';
            }
            appendOriginDiscoveries(semantic, allDiscoveries, supplementalDefinitionIds);
            fullSymbolizationAnnotations.push_back(annotation.str());
            semanticInteresting = true;
        };
        auto operationTransferPure = [&](int operation, const std::vector<Symbol>& inputs) {
            if (inputs.empty() || std::any_of(inputs.begin(), inputs.end(), [](const Symbol& input) {
                    return input.empty() || !input.pure;
                }))
                return false;

            const auto isNumber = [](int type) { return type == LUA_TNUMBER || type == LUA_TINTEGER; };
            const auto isStringOrNumber = [&](int type) { return type == LUA_TSTRING || isNumber(type); };
            const auto allReadTypes = [&](const auto& predicate) {
                return std::all_of(pending.usage.reads.begin(), pending.usage.reads.end(), [&](int reg) {
                    return valid(reg) && predicate(preId(reg).type);
                });
            };

            switch (operation)
            {
            case LOP_NOT:
            case LOP_AND: case LOP_OR: case LOP_ANDK: case LOP_ORK:
                return true;
            case LOP_ADD: case LOP_SUB: case LOP_MUL: case LOP_DIV: case LOP_MOD: case LOP_POW: case LOP_IDIV:
            case LOP_ADDK: case LOP_SUBK: case LOP_MULK: case LOP_DIVK: case LOP_MODK: case LOP_POWK: case LOP_IDIVK:
            case LOP_SUBRK: case LOP_DIVRK: case LOP_MINUS:
                return allReadTypes(isNumber) && isNumber(postId(a).type);
            case LOP_LENGTH:
                return allReadTypes([](int type) { return type == LUA_TSTRING; });
            case LOP_CONCAT:
                return allReadTypes(isStringOrNumber) && postId(a).type == LUA_TSTRING;
            default:
                return false;
            }
        };

        switch (opcode)
        {
        case LOP_GETGLOBAL:
        {
            const std::string name = constantString(frame.proto, static_cast<int>(pending.auxiliary));
            const std::uint32_t sourceLoc = textLocation(LocationKind::Global, name);
            const std::uint32_t destination = regLoc(a);
            Symbol symbol;
            const bool instanceValue = isRobloxInstanceValue(postRaw(a));
            if (nativeGlobalMatches(name, postId(a)) || instanceValue)
            {
                const std::string value = postValue(a);
                symbol = makeRoot("global:" + name, value, postId(a), ignored(name), true,
                    value.rfind("function:", 0) == 0, sourceLoc, destination, name, instanceValue);
                assign(a, symbol);
                semantic << (instanceValue ? "ROBLOX_INSTANCE_GLOBAL_READ" : "NATIVE_GLOBAL_READ")
                         << " \"" << escapeText(name) << "\" -> R" << a;
                semanticInteresting = !symbol.suppressed;
            }
            else if (config.symbolizeVariableCreation != 0)
            {
                auto createdGlobal = globalSlots.find(name);
                if (createdGlobal != globalSlots.end() &&
                    createdGlobal->second.variableCreationOnly &&
                    !variableCreationAlive(createdGlobal->second))
                {
                    globalSlots.erase(createdGlobal);
                    createdGlobal = globalSlots.end();
                    ++variableCreationSymbolsExpired;
                }
                if (createdGlobal != globalSlots.end() &&
                    createdGlobal->second.originalIdentity == postId(a))
                {
                    symbol = createdGlobal->second;
                    symbol.persistent = false;
                    symbol.bornInstruction = instructions;
                    symbol.lastTransferInstruction = instructions;
                    symbol.lastRelevantUse = instructions;
                    symbol.valuePath = appendPath(symbol.valuePath, destination);
                    markVariableCreation(symbol, symbol.variableCreationOnly);
                    assign(a, symbol);
                    semantic << "VARIABLE_GLOBAL_READ \"" << escapeText(name) << "\" -> R" << a;
                    semanticInteresting = true;
                }
                else
                {
                    clear(a);
                    semantic << "SCRIPT_GLOBAL_READ_IGNORED \"" << escapeText(name) << "\" -> R" << a;
                }
            }
            else
            {
                clear(a);
                semantic << "SCRIPT_GLOBAL_READ_IGNORED \"" << escapeText(name) << "\" -> R" << a;
            }
            rememberAutonomousTerminalValue(sourceLoc, postValue(a));
            recordSimple(a, sourceLoc, !symbol.empty() ? symbol.valuePath : 0, 1);
            break;
        }
        case LOP_GETIMPORT:
        {
            const std::string path = decodeImportPath(frame.proto, pending.auxiliary);
            const std::uint32_t sourceLoc = textLocation(LocationKind::Global, path);
            const std::uint32_t destination = regLoc(a);
            const std::string value = postValue(a);
            Symbol symbol;
            const bool instanceValue = isRobloxInstanceValue(postRaw(a));
            if (nativeGlobalMatches(path, postId(a)) || instanceValue)
            {
                symbol = makeRoot("import:" + path, value, postId(a), ignoredPath(path), true,
                    value.rfind("function:", 0) == 0, sourceLoc, destination, path, instanceValue);
                assign(a, symbol);
                semantic << (instanceValue ? "ROBLOX_INSTANCE_IMPORT" : "NATIVE_GLOBAL_IMPORT")
                         << " \"" << escapeText(path) << "\" -> R" << a;
                semanticInteresting = !symbol.suppressed;
            }
            else
            {
                clear(a);
                semantic << "SCRIPT_IMPORT_IGNORED \"" << escapeText(path) << "\" -> R" << a;
            }
            rememberAutonomousTerminalValue(sourceLoc, postValue(a));
            recordSimple(a, sourceLoc, !symbol.empty() ? symbol.valuePath : 0, 1);
            break;
        }
        case LOP_SETGLOBAL:
        {
            const std::string name = constantString(frame.proto, static_cast<int>(pending.auxiliary));
            const std::uint32_t destination = textLocation(LocationKind::Global, name);
            const std::uint32_t source = regLoc(a);
            const bool nativeName = !nativeEnvironmentCaptured || nativeGlobals.find(name) != nativeGlobals.end();
            if (nativeName)
                markRelevantReg(a);
            if (config.symbolizeVariableCreation != 0)
            {
                Symbol stored = beforeSymbol(a);
                if (stored.empty())
                {
                    stored = makeRoot(
                        "variable-global:" + name,
                        valueBefore(pending, a),
                        preId(a),
                        false,
                        false,
                        false,
                        source,
                        destination
                    );
                }
                else
                {
                    stored.valuePath = appendPath(stored.valuePath, destination);
                    stored.lastTransferInstruction = instructions;
                    stored.lastRelevantUse = instructions;
                }
                stored.persistent = false;
                // Script-global tracking exists only because field 15 enabled
                // it, even when the source register already had unrelated
                // native/vreg lineage. The global slot itself therefore expires
                // at the configured creation lifetime.
                markVariableCreation(stored, true);
                globalSlots[name] = stored;
                supplementalDefinitionIds.push_back(stored.id);
                ++variableCreationSymbols;
                fullSymbolizationAnnotations.push_back(
                    "VARIABLE_CREATION I" + std::to_string(instructions) +
                    " SETGLOBAL lifetime=" + std::to_string(config.symbolizeVariableCreation) +
                    " global=" + name + " value=\"" +
                    escapeText(valueBefore(pending, a), 300) + "\" symbol=S" +
                    std::to_string(stored.id)
                );
                semantic << "VARIABLE_GLOBAL_CREATION \"" << escapeText(name)
                         << "\" from R" << a << " symbol=S" << stored.id
                         << " lifetime=" << config.symbolizeVariableCreation;
                semanticInteresting = true;
            }
            else
            {
                // Script assignments never become new global symbolic roots
                // unless field 15 explicitly enables short-lived creation
                // symbolization.
                globalSlots.erase(name);
            }
            const std::uint32_t globalWriteNode = recordTransfer(
                transfers,
                destination,
                source,
                beforeSymbol(a).valuePath,
                2
            );
            rememberAutonomousNodeName(globalWriteNode, frame.proto, pending.pc, a, frame.serial);
            if (config.symbolizeVariableCreation == 0)
            {
                semantic << (nativeName ? "NATIVE_GLOBAL_WRITE" : "SCRIPT_GLOBAL_WRITE_IGNORED")
                         << " \"" << escapeText(name) << "\" from R" << a;
                semanticInteresting = nativeName && symbolUnsuppressed(beforeSymbol(a));
            }
            break;
        }
        case LOP_MOVE:
        {
            std::string rejection;
            Symbol clone = directClone(beforeSymbol(b), regLoc(a), true, &rejection);
            if (!clone.empty())
            {
                assign(a, clone);
                ++transfersAccepted;
            }
            else
            {
                clear(a);
                if (!beforeSymbol(b).empty()) ++transfersRejected;
            }
            const std::uint32_t path = !clone.empty() ? clone.valuePath : appendPath(appendPath(0, regLoc(b)), regLoc(a));
            recordSimple(a, regLoc(b), path, 3);
            if (!beforeSymbol(b).empty())
            {
                semantic << "DIRECT_TRANSFER R" << b << " -> R" << a;
                if (!rejection.empty()) semantic << " rejected=" << rejection;
                semanticInteresting = symbolUnsuppressed(beforeSymbol(b));
            }
            break;
        }
        case LOP_GETUPVAL:
        {
            const std::string key = upvalueKey(thread ? thread->ci : nullptr, b);
            const std::uint32_t sourceLoc = textLocation(LocationKind::Upvalue, key);
            auto iterator = upvalueSlots.find(key);
            if (iterator != upvalueSlots.end() && iterator->second.variableCreationOnly &&
                !variableCreationAlive(iterator->second))
            {
                upvalueSlots.erase(iterator);
                iterator = upvalueSlots.end();
                ++variableCreationSymbolsExpired;
            }
            if (iterator != upvalueSlots.end())
            {
                Symbol clone = iterator->second;
                if (clone.vregDerived)
                    markAsRegisterVreg(clone);
                else
                    beginOutputLifetime(clone);
                clone.persistent = false;
                clone.bornInstruction = instructions;
                clone.lastTransferInstruction = instructions;
                clone.lastRelevantUse = instructions;
                clone.valuePath = appendPath(clone.valuePath, regLoc(a));
                assign(a, clone);
                recordSimple(a, sourceLoc, clone.valuePath, 4);
                semanticInteresting = symbolUnsuppressed(clone);
            }
            else
            {
                clear(a);
                recordSimple(a, sourceLoc, appendPath(appendPath(0, sourceLoc), regLoc(a)), 4);
            }
            rememberAutonomousTerminalValue(sourceLoc, postValue(a));
            semantic << "UPVALUE_READ U" << b << " -> R" << a;
            break;
        }
        case LOP_SETUPVAL:
        {
            const std::string key = upvalueKey(thread ? thread->ci : nullptr, b);
            const std::uint32_t destination = textLocation(LocationKind::Upvalue, key);
            markRelevantReg(a);
            std::string rejection;
            Symbol stored = persistentClone(beforeSymbol(a), destination, &rejection);
            if (stored.empty() && config.symbolizeVariableCreation != 0)
            {
                stored = makeRoot(
                    "variable-upvalue:" + key,
                    valueBefore(pending, a),
                    preId(a),
                    false,
                    false,
                    false,
                    regLoc(a),
                    destination
                );
                markVariableCreation(stored, true);
                supplementalDefinitionIds.push_back(stored.id);
                ++variableCreationSymbols;
                fullSymbolizationAnnotations.push_back(
                    "VARIABLE_CREATION I" + std::to_string(instructions) +
                    " SETUPVAL lifetime=" + std::to_string(config.symbolizeVariableCreation) +
                    " upvalue=" + key + " value=\"" +
                    escapeText(valueBefore(pending, a), 300) + "\" symbol=S" +
                    std::to_string(stored.id)
                );
            }
            else if (!stored.empty() && config.symbolizeVariableCreation != 0)
            {
                markVariableCreation(stored, stored.variableCreationOnly);
            }
            if (!stored.empty()) upvalueSlots[key] = stored; else upvalueSlots.erase(key);
            const std::uint32_t upvalueWriteNode = recordTransfer(
                transfers,
                destination,
                regLoc(a),
                !stored.empty() ? stored.valuePath : appendPath(appendPath(0, regLoc(a)), destination),
                5
            );
            rememberAutonomousNodeName(upvalueWriteNode, frame.proto, pending.pc, a, frame.serial);
            semantic << "UPVALUE_WRITE U" << b << " from R" << a;
            if (!stored.empty() && config.symbolizeVariableCreation != 0)
                semantic << " variable_creation=S" << stored.id
                         << " lifetime=" << config.symbolizeVariableCreation;
            if (!rejection.empty()) semantic << " transfer_rejected=" << rejection;
            semanticInteresting = symbolUnsuppressed(beforeSymbol(a)) ||
                (!stored.empty() && config.symbolizeVariableCreation != 0);
            break;
        }
        case LOP_GETTABLEKS: case LOP_GETUDATAKS: case LOP_GETTABLEN: case LOP_GETTABLE:
        {
            const int tableReg = b;
            if (config.virtualMachineAnalysisOnly && preId(tableReg).type == LUA_TTABLE)
            {
                ValueFingerprint keyIdentity;
                std::string keyValue;
                std::uint32_t keyWriteNode = 0;
                bool keyIsInteger = false;
                std::int64_t integerKey = 0;
                if (opcode == LOP_GETTABLEN)
                {
                    keyIdentity = {LUA_TINTEGER, static_cast<std::uint64_t>(c + 1), 0};
                    keyValue = "integer:" + std::to_string(c + 1);
                }
                else if (opcode == LOP_GETTABLE && valid(c))
                {
                    keyIdentity = canonicalVmTableKey(preId(c));
                    keyValue = valueBefore(pending, c);
                    keyWriteNode = exactRegisterWriteBefore(c);
                }
                else
                {
                    const int constantIndex = opcode == LOP_GETUDATAKS
                        ? static_cast<int>(pending.auxiliary & 0xffffu)
                        : static_cast<int>(pending.auxiliary);
                    if (constantIndex >= 0 && constantIndex < frame.proto->sizek)
                    {
                        keyIdentity = canonicalVmTableKey(
                            fingerprintValue(&frame.proto->k[constantIndex]));
                        keyValue = formatValue(&frame.proto->k[constantIndex]);
                    }
                }
                if (const std::optional<std::int64_t> numeric =
                        fingerprintInteger(keyIdentity))
                {
                    keyIsInteger = true;
                    integerKey = *numeric;
                    keyIdentity = canonicalVmTableKey(keyIdentity);
                }

                const VmTableSlotKey slot{preId(tableReg), keyIdentity};
                const auto prior = vmLatestTableSlotWrites.find(slot);
                const std::uint32_t exactSource = prior == vmLatestTableSlotWrites.end()
                    ? 0
                    : prior->second;
                std::uint32_t sourceLocation = regLoc(tableReg);
                if (exactSource != 0 && exactSource < registerWriteNodes.size())
                    sourceLocation = registerWriteNodes.get(exactSource).destination;
                const std::uint32_t operation = textLocation(
                    LocationKind::Operation, "TABLE_GET");
                const std::uint32_t tableReadWriteNode = recordRegisterWrite(
                    regLoc(a), sourceLocation, exactSource, nullptr, operation, 6, true);
                recordRegisterWrite(
                    regLoc(a), regLoc(tableReg), exactRegisterWriteBefore(tableReg),
                    nullptr, operation, 6, false, true);
                if (keyWriteNode != 0)
                {
                    recordRegisterWrite(
                        regLoc(a), regLoc(c), keyWriteNode,
                        nullptr, operation, 6, false, true);
                }
                rememberAutonomousNodeName(
                    tableReadWriteNode, frame.proto, pending.pc, a, frame.serial);
                rememberAutonomousNodeValue(
                    tableReadWriteNode, postValue(a), postId(a));
                clear(a);

                VmTableAccess access;
                access.instruction = instructions;
                access.frameSerial = frame.serial;
                access.tableIdentity = preId(tableReg);
                access.valueIdentity = postId(a);
                access.keyIdentity = keyIdentity;
                access.valueWriteNode = tableReadWriteNode;
                access.receiverWriteNode = exactRegisterWriteBefore(tableReg);
                access.keyWriteNode = keyWriteNode;
                access.exactSourceWriteNode = exactSource;
                access.kind = static_cast<std::uint8_t>(VmTableAccessKind::Read);
                access.keyIsInteger = keyIsInteger ? 1 : 0;
                access.integerKey = integerKey;
                access.keyTextId = keyIsInteger ? 0 : internString(keyValue);
                access.valueTextId = postId(a).type == LUA_TSTRING ||
                        postId(a).type == LUA_TFUNCTION || postId(a).type == LUA_TVECTOR
                    ? internString(postValue(a))
                    : 0;
                vmTableAccesses.push_back(access);
                break;
            }
            std::string key;
            if (opcode == LOP_GETTABLEKS || opcode == LOP_GETUDATAKS)
                key = constantString(frame.proto, opcode == LOP_GETUDATAKS ? static_cast<int>(pending.auxiliary & 0xffffu) : static_cast<int>(pending.auxiliary));
            else if (opcode == LOP_GETTABLEN)
                key = std::to_string(c + 1);
            else
                key = valueBefore(pending, c);
            const std::string slotKey = tableSlotKey(pending, tableReg, key);
            const std::string slotLabel = tableSlotLabel(pending, tableReg, key);
            const std::uint32_t slotLoc = textLocation(LocationKind::TableSlot, slotLabel);
            Symbol symbol;
            auto iterator = accessTableVreg(slotKey);
            if (iterator != tableSlots.end())
            {
                observeOutputReinforcementRead(iterator->second, true);
                symbol = iterator->second;
                symbol.persistent = true;
                markAsRegisterVreg(symbol);
                symbol.bornInstruction = instructions;
                symbol.lastTransferInstruction = instructions;
                symbol.lastRelevantUse = instructions;
                symbol.valuePath = appendPath(symbol.valuePath, regLoc(a));
            }
            else if (!beforeSymbol(tableReg).empty())
            {
                const Symbol& tableSymbol = beforeSymbols[tableReg];
                const std::string nativeSlotPath = tableSymbol.nativePath.empty()
                    ? std::string{}
                    : tableSymbol.nativePath + "." + key;
                const bool nativeSlot = !nativeSlotPath.empty() && nativeGlobalMatches(nativeSlotPath, postId(a));
                const bool instanceResult = isRobloxInstanceValue(postRaw(a));
                const bool instanceAccess = tableSymbol.instanceDerived;
                if (tableSymbol.nativePath.empty() || nativeSlot || instanceAccess)
                {
                    const std::string resultValue = postValue(a);
                    const bool callable = resultValue.rfind("function:", 0) == 0;
                    symbol = makeRoot(tableSymbol.text + ".slot", postValue(a), postId(a),
                        tableSymbol.suppressed, tableSymbol.globalDerived,
                        callable && (nativeSlot || instanceAccess),
                        slotLoc, regLoc(a), nativeSlotPath, instanceResult);
                    symbol.valuePath = appendPath(appendPath(tableSymbol.valuePath, slotLoc), regLoc(a));
                    symbol.persistent = true;
                    markAsRegisterVreg(symbol);
                    catalogSymbol(symbol);
                    markRelevantReg(tableReg);
                }
            }
            if (!symbol.empty())
            {
                catalogSymbol(symbol);
                assign(a, symbol);
            }
            else clear(a);
            const TableLoadSnapshot originLoad{
                slotKey,
                slotLabel,
                postValue(a),
                postId(a),
                slotLoc,
                !symbol.empty() && symbol.suppressed,
                !symbol.empty() && symbol.globalFunction,
                !symbol.empty() && symbol.instanceDerived,
                !symbol.empty() ? symbol.nativePath : std::string{},
            };
            const std::uint32_t tableGetOperation = textLocation(
                LocationKind::Operation,
                "TABLE_GET@I" + std::to_string(instructions)
            );
            const std::uint32_t tableReadWriteNode = recordTransfer(transfers, regLoc(a), slotLoc,
                !symbol.empty() ? symbol.valuePath : appendPath(appendPath(0, slotLoc), regLoc(a)),
                6, &originLoad, tableGetOperation, sourceWriteBefore(slotLoc));
            rememberAutonomousTerminalValue(slotLoc, originLoad.value);
            if (config.autonomousBranchDepth > 0)
            {
                recordRegisterWrite(
                    regLoc(a),
                    regLoc(tableReg),
                    exactRegisterWriteBefore(tableReg),
                    nullptr,
                    0,
                    6,
                    false,
                    true
                );
                if (opcode == LOP_GETTABLE && valid(c))
                {
                    recordRegisterWrite(
                        regLoc(a),
                        regLoc(c),
                        exactRegisterWriteBefore(c),
                        nullptr,
                        0,
                        6,
                        false,
                        true
                    );
                }
                else
                {
                    const std::uint32_t keyLoc = textLocation(
                        LocationKind::Literal,
                        "table-key=" + key
                    );
                    rememberAutonomousTerminalValue(
                        keyLoc,
                        opcode == LOP_GETTABLEN
                            ? "integer:" + key
                            : "string:\"" + escapeText(key) + "\""
                    );
                    recordRegisterWrite(regLoc(a), keyLoc, 0, nullptr, 0, 6);
                }
            }
            if (config.virtualMachineAnalysisOnly && preId(tableReg).type == LUA_TTABLE)
            {
                VmTableAccess access;
                access.instruction = instructions;
                access.frameSerial = frame.serial;
                access.tableIdentity = preId(tableReg);
                access.valueIdentity = postId(a);
                access.keyIdentity = opcode == LOP_GETTABLE && valid(c)
                    ? canonicalVmTableKey(preId(c))
                    : ValueFingerprint{};
                access.valueWriteNode = tableReadWriteNode;
                access.receiverWriteNode = exactRegisterWriteBefore(tableReg);
                access.kind = static_cast<std::uint8_t>(VmTableAccessKind::Read);
                std::string keyValue;
                if (opcode == LOP_GETTABLEN)
                {
                    access.keyIsInteger = 1;
                    access.integerKey = c + 1;
                    keyValue = "integer:" + std::to_string(c + 1);
                }
                else if (opcode == LOP_GETTABLE && valid(c))
                {
                    access.keyWriteNode = exactRegisterWriteBefore(c);
                    if (const auto numeric = fingerprintInteger(preId(c)))
                    {
                        access.keyIsInteger = 1;
                        access.integerKey = *numeric;
                    }
                    keyValue = valueBefore(pending, c);
                }
                else
                    keyValue = "string:\"" + escapeText(key) + "\"";
                access.keyTextId = internString(keyValue);
                access.valueTextId = internString(postValue(a));
                vmTableAccesses.push_back(access);
            }
            if (config.autonomousBranchDepth > 0 && beforeSymbol(tableReg).instanceDerived)
            {
                AutonomousTrigger trigger;
                trigger.kind = AutonomousTriggerKind::InstanceIndexRead;
                trigger.instruction = instructions;
                trigger.frameSerial = frame.serial;
                if (frame.proto->bytecodeid >= 0 && pending.pc >= 0)
                {
                    trigger.functionIndex = static_cast<std::uint32_t>(frame.proto->bytecodeid);
                    trigger.programCounter = static_cast<std::uint32_t>(pending.pc);
                }
                trigger.receiverWriteNode = exactRegisterWriteBefore(tableReg);
                trigger.receiverExpression = autonomousReceiverExpression(tableReg);
                trigger.member = key;
                trigger.memberIsLiteral = opcode != LOP_GETTABLE;
                if (opcode == LOP_GETTABLE && valid(c))
                    trigger.keyWriteNode = exactRegisterWriteBefore(c);
                trigger.resultWriteNodes.push_back(registerWriteVersion(regLoc(a)));
                autonomousTriggers.push_back(std::move(trigger));
            }
            semantic << (beforeSymbol(tableReg).instanceDerived ? "INSTANCE_INDEX_READ " : "TABLE_READ ")
                     << slotLabel << " -> R" << a;
            semanticInteresting = symbolUnsuppressed(symbol) || symbolUnsuppressed(beforeSymbol(tableReg));
            break;
        }
        case LOP_SETTABLEKS: case LOP_SETUDATAKS: case LOP_SETTABLEN: case LOP_SETTABLE:
        {
            const int sourceReg = a;
            const int tableReg = b;
            if (config.virtualMachineAnalysisOnly && preId(tableReg).type == LUA_TTABLE)
            {
                ValueFingerprint keyIdentity;
                std::string keyValue;
                std::uint32_t keyWriteNode = 0;
                bool keyIsInteger = false;
                std::int64_t integerKey = 0;
                if (opcode == LOP_SETTABLEN)
                {
                    keyIdentity = {LUA_TINTEGER, static_cast<std::uint64_t>(c + 1), 0};
                    keyValue = "integer:" + std::to_string(c + 1);
                }
                else if (opcode == LOP_SETTABLE && valid(c))
                {
                    keyIdentity = canonicalVmTableKey(preId(c));
                    keyValue = valueBefore(pending, c);
                    keyWriteNode = exactRegisterWriteBefore(c);
                }
                else
                {
                    const int constantIndex = opcode == LOP_SETUDATAKS
                        ? static_cast<int>(pending.auxiliary & 0xffffu)
                        : static_cast<int>(pending.auxiliary);
                    if (constantIndex >= 0 && constantIndex < frame.proto->sizek)
                    {
                        keyIdentity = canonicalVmTableKey(
                            fingerprintValue(&frame.proto->k[constantIndex]));
                        keyValue = formatValue(&frame.proto->k[constantIndex]);
                    }
                }
                if (const std::optional<std::int64_t> numeric =
                        fingerprintInteger(keyIdentity))
                {
                    keyIsInteger = true;
                    integerKey = *numeric;
                    keyIdentity = canonicalVmTableKey(keyIdentity);
                }

                const std::uint32_t valueWriteNode = exactRegisterWriteBefore(sourceReg);
                if (valueWriteNode != 0)
                    vmLatestTableSlotWrites[{preId(tableReg), keyIdentity}] = valueWriteNode;

                VmTableAccess access;
                access.instruction = instructions;
                access.frameSerial = frame.serial;
                access.tableIdentity = preId(tableReg);
                access.valueIdentity = preId(sourceReg);
                access.keyIdentity = keyIdentity;
                access.valueWriteNode = valueWriteNode;
                access.receiverWriteNode = exactRegisterWriteBefore(tableReg);
                access.keyWriteNode = keyWriteNode;
                access.kind = static_cast<std::uint8_t>(VmTableAccessKind::Write);
                access.keyIsInteger = keyIsInteger ? 1 : 0;
                access.integerKey = integerKey;
                access.keyTextId = keyIsInteger ? 0 : internString(keyValue);
                access.valueTextId = preId(sourceReg).type == LUA_TSTRING ||
                        preId(sourceReg).type == LUA_TFUNCTION || preId(sourceReg).type == LUA_TVECTOR
                    ? internString(valueBefore(pending, sourceReg))
                    : 0;
                if (preId(sourceReg).type == LUA_TFUNCTION)
                {
                    recordVmClosureCaptures(
                        postRaw(sourceReg), preId(sourceReg), frame.serial);
                }
                vmTableAccesses.push_back(access);
                break;
            }
            std::string key;
            if (opcode == LOP_SETTABLEKS || opcode == LOP_SETUDATAKS)
                key = constantString(frame.proto, opcode == LOP_SETUDATAKS ? static_cast<int>(pending.auxiliary & 0xffffu) : static_cast<int>(pending.auxiliary));
            else if (opcode == LOP_SETTABLEN)
                key = std::to_string(c + 1);
            else
                key = valueBefore(pending, c);
            const std::string slotKey = tableSlotKey(pending, tableReg, key);
            const std::string slotLabel = tableSlotLabel(pending, tableReg, key);
            const std::uint32_t destination = textLocation(LocationKind::TableSlot, slotLabel);
            markRelevantReg(sourceReg);
            markRelevantReg(tableReg);
            std::string rejection;
            Symbol stored;
            if (beforeSymbol(tableReg).nativePath.empty() || beforeSymbol(tableReg).instanceDerived)
                stored = persistentClone(beforeSymbol(sourceReg), destination, &rejection);
            else
                rejection = "native-table-script-slot";
            if (stored.empty() && config.symbolizeVariableCreation != 0 &&
                (beforeSymbol(tableReg).nativePath.empty() || beforeSymbol(tableReg).instanceDerived))
            {
                stored = makeRoot(
                    "variable-table-slot:" + slotLabel,
                    valueBefore(pending, sourceReg),
                    preId(sourceReg),
                    false,
                    false,
                    false,
                    regLoc(sourceReg),
                    destination
                );
                markVariableCreation(stored, true);
                supplementalDefinitionIds.push_back(stored.id);
                ++variableCreationSymbols;
                fullSymbolizationAnnotations.push_back(
                    "VARIABLE_CREATION I" + std::to_string(instructions) +
                    " " + std::string(opcodeName(opcode)) +
                    " lifetime=" + std::to_string(config.symbolizeVariableCreation) +
                    " table_entry=" + slotLabel + " value=\"" +
                    escapeText(valueBefore(pending, sourceReg), 300) + "\" symbol=S" +
                    std::to_string(stored.id)
                );
            }
            else if (!stored.empty() && config.symbolizeVariableCreation != 0)
            {
                markVariableCreation(stored, stored.variableCreationOnly);
            }
            if (!stored.empty())
            {
                markAsTableVreg(stored);
                tableSlots[slotKey] = stored;
                ++transfersAccepted;
            }
            else
            {
                tableSlots.erase(slotKey);
                if (!beforeSymbol(sourceReg).empty()) ++transfersRejected;
            }
            recordTransfer(transfers, destination, regLoc(sourceReg),
                !stored.empty() ? stored.valuePath : appendPath(appendPath(0, regLoc(sourceReg)), destination), 7);
            if (config.autonomousBranchDepth > 0)
            {
                std::uint32_t keyLocation = 0;
                std::uint32_t keyWriteNode = 0;
                if (opcode == LOP_SETTABLE && valid(c))
                {
                    keyLocation = regLoc(c);
                    keyWriteNode = exactRegisterWriteBefore(c);
                }
                else
                {
                    keyLocation = textLocation(
                        LocationKind::Literal,
                        "table-key=" + key
                    );
                    rememberAutonomousTerminalValue(
                        keyLocation,
                        opcode == LOP_SETTABLEN
                            ? "integer:" + key
                            : "string:\"" + escapeText(key) + "\""
                    );
                }
                recordAutonomousTableStore(
                    tableReg,
                    destination,
                    keyLocation,
                    keyWriteNode,
                    sourceReg
                );
            }
            if (config.virtualMachineAnalysisOnly && preId(tableReg).type == LUA_TTABLE)
            {
                VmTableAccess access;
                access.instruction = instructions;
                access.frameSerial = frame.serial;
                access.tableIdentity = preId(tableReg);
                access.valueIdentity = preId(sourceReg);
                access.keyIdentity = opcode == LOP_SETTABLE && valid(c)
                    ? canonicalVmTableKey(preId(c))
                    : ValueFingerprint{};
                access.valueWriteNode = exactRegisterWriteBefore(sourceReg);
                access.receiverWriteNode = exactRegisterWriteBefore(tableReg);
                access.kind = static_cast<std::uint8_t>(VmTableAccessKind::Write);
                std::string keyValue;
                if (opcode == LOP_SETTABLEN)
                {
                    access.keyIsInteger = 1;
                    access.integerKey = c + 1;
                    keyValue = "integer:" + std::to_string(c + 1);
                }
                else if (opcode == LOP_SETTABLE && valid(c))
                {
                    access.keyWriteNode = exactRegisterWriteBefore(c);
                    if (const auto numeric = fingerprintInteger(preId(c)))
                    {
                        access.keyIsInteger = 1;
                        access.integerKey = *numeric;
                    }
                    keyValue = valueBefore(pending, c);
                }
                else
                    keyValue = "string:\"" + escapeText(key) + "\"";
                access.keyTextId = internString(keyValue);
                access.valueTextId = internString(postValue(sourceReg));
                vmTableAccesses.push_back(access);
            }
            if (config.autonomousBranchDepth > 0 && beforeSymbol(tableReg).instanceDerived)
            {
                AutonomousTrigger trigger;
                trigger.kind = AutonomousTriggerKind::InstanceIndexWrite;
                trigger.instruction = instructions;
                trigger.frameSerial = frame.serial;
                if (frame.proto->bytecodeid >= 0 && pending.pc >= 0)
                {
                    trigger.functionIndex = static_cast<std::uint32_t>(frame.proto->bytecodeid);
                    trigger.programCounter = static_cast<std::uint32_t>(pending.pc);
                }
                trigger.receiverWriteNode = exactRegisterWriteBefore(tableReg);
                trigger.receiverExpression = autonomousReceiverExpression(tableReg);
                trigger.member = key;
                trigger.memberIsLiteral = opcode != LOP_SETTABLE;
                if (opcode == LOP_SETTABLE && valid(c))
                    trigger.keyWriteNode = exactRegisterWriteBefore(c);
                trigger.arguments.push_back(autonomousOperand(sourceReg));
                autonomousTriggers.push_back(std::move(trigger));
            }
            semantic << (beforeSymbol(tableReg).instanceDerived ? "INSTANCE_INDEX_WRITE " : "TABLE_WRITE ")
                     << slotLabel << " from R" << sourceReg;
            if (!stored.empty() && config.symbolizeVariableCreation != 0)
                semantic << " variable_creation=S" << stored.id
                         << " lifetime=" << config.symbolizeVariableCreation;
            if (!rejection.empty()) semantic << " transfer_rejected=" << rejection;
            semanticInteresting = symbolUnsuppressed(beforeSymbol(sourceReg)) ||
                symbolUnsuppressed(beforeSymbol(tableReg)) ||
                (config.symbolizeVariableCreation != 0 && !stored.empty());
            break;
        }
        case LOP_SETLIST:
        {
            const int tableReg = a;
            const int firstValueReg = b;
            const int valueCount = c == 0
                ? std::max(0, pending.preActiveSlots - firstValueReg)
                : c - 1;
            const std::uint32_t startIndex = pending.auxiliary;
            if (config.virtualMachineAnalysisOnly && preId(tableReg).type == LUA_TTABLE)
            {
                for (int index = 0;
                     index < valueCount && valid(firstValueReg + index);
                     ++index)
                {
                    const int sourceReg = firstValueReg + index;
                    const std::int64_t key = static_cast<std::int64_t>(startIndex) + index;
                    const ValueFingerprint keyIdentity{
                        LUA_TINTEGER, static_cast<std::uint64_t>(key), 0};
                    const std::uint32_t valueWriteNode = exactRegisterWriteBefore(sourceReg);
                    if (valueWriteNode != 0)
                        vmLatestTableSlotWrites[{preId(tableReg), keyIdentity}] = valueWriteNode;

                    VmTableAccess access;
                    access.instruction = instructions;
                    access.frameSerial = frame.serial;
                    access.tableIdentity = preId(tableReg);
                    access.valueIdentity = preId(sourceReg);
                    access.keyIdentity = keyIdentity;
                    access.integerKey = key;
                    access.valueWriteNode = valueWriteNode;
                    access.receiverWriteNode = exactRegisterWriteBefore(tableReg);
                    access.kind = static_cast<std::uint8_t>(VmTableAccessKind::Write);
                    access.keyIsInteger = 1;
                    access.valueTextId = preId(sourceReg).type == LUA_TSTRING ||
                            preId(sourceReg).type == LUA_TFUNCTION ||
                            preId(sourceReg).type == LUA_TVECTOR
                        ? internString(valueBefore(pending, sourceReg))
                        : 0;
                    vmTableAccesses.push_back(access);
                }
                break;
            }
            markRelevantReg(tableReg);
            bool anySymbol = symbolUnsuppressed(beforeSymbol(tableReg));
            semantic << "LIST_WRITE R" << tableReg << " start=" << startIndex << " count=" << valueCount;

            for (int index = 0; index < valueCount && valid(firstValueReg + index); ++index)
            {
                const int sourceReg = firstValueReg + index;
                markRelevantReg(sourceReg);
                const std::string key = std::to_string(static_cast<std::uint64_t>(startIndex) + static_cast<std::uint64_t>(index));
                const std::string slotKey = tableSlotKey(pending, tableReg, key);
                const std::string slotLabel = tableSlotLabel(pending, tableReg, key);
                const std::uint32_t destination = textLocation(LocationKind::TableSlot, slotLabel);
                std::string rejection;
                Symbol stored;
                if (beforeSymbol(tableReg).nativePath.empty())
                    stored = persistentClone(beforeSymbol(sourceReg), destination, &rejection);
                else
                    rejection = "native-table-script-slot";
                if (stored.empty() && config.symbolizeVariableCreation != 0 &&
                    beforeSymbol(tableReg).nativePath.empty())
                {
                    stored = makeRoot(
                        "variable-table-slot:" + slotLabel,
                        valueBefore(pending, sourceReg),
                        preId(sourceReg),
                        false,
                        false,
                        false,
                        regLoc(sourceReg),
                        destination
                    );
                    markVariableCreation(stored, true);
                    supplementalDefinitionIds.push_back(stored.id);
                    ++variableCreationSymbols;
                    fullSymbolizationAnnotations.push_back(
                        "VARIABLE_CREATION I" + std::to_string(instructions) +
                        " SETLIST lifetime=" + std::to_string(config.symbolizeVariableCreation) +
                        " table_entry=" + slotLabel + " value=\"" +
                        escapeText(valueBefore(pending, sourceReg), 300) + "\" symbol=S" +
                        std::to_string(stored.id)
                    );
                }
                else if (!stored.empty() && config.symbolizeVariableCreation != 0)
                {
                    markVariableCreation(stored, stored.variableCreationOnly);
                }
                if (!stored.empty())
                {
                    markAsTableVreg(stored);
                    tableSlots[slotKey] = stored;
                    ++transfersAccepted;
                }
                else
                {
                    tableSlots.erase(slotKey);
                    if (!beforeSymbol(sourceReg).empty())
                        ++transfersRejected;
                }
                recordTransfer(transfers, destination, regLoc(sourceReg),
                    !stored.empty() ? stored.valuePath : appendPath(appendPath(0, regLoc(sourceReg)), destination), 17);
                if (config.autonomousBranchDepth > 0)
                {
                    const std::uint32_t keyLocation = textLocation(
                        LocationKind::Literal,
                        "table-key=" + key
                    );
                    rememberAutonomousTerminalValue(
                        keyLocation,
                        "integer:" + key
                    );
                    recordAutonomousTableStore(
                        tableReg,
                        destination,
                        keyLocation,
                        0,
                        sourceReg
                    );
                }
                anySymbol = anySymbol || symbolUnsuppressed(beforeSymbol(sourceReg));
                anySymbol = anySymbol ||
                    (config.symbolizeVariableCreation != 0 && !stored.empty());
                if (!rejection.empty())
                    semantic << " R" << sourceReg << " rejected=" << rejection;
            }
            semanticInteresting = anySymbol;
            break;
        }
        case LOP_NAMECALL: case LOP_NAMECALLUDATA:
        {
            const std::string method = constantString(frame.proto, static_cast<int>(pending.auxiliary & 0xffffu));
            const std::uint32_t methodLoc = textLocation(LocationKind::Method, method);
            if (!beforeSymbol(b).empty())
            {
                markRelevantReg(b);
                const std::string nativeMethodPath = beforeSymbol(b).nativePath.empty()
                    ? std::string{}
                    : beforeSymbol(b).nativePath + "." + method;
                const bool instanceNamecall = beforeSymbol(b).instanceDerived;
                const bool allowed = beforeSymbol(b).nativePath.empty() || instanceNamecall ||
                    nativeGlobalMatches(nativeMethodPath, postId(a));
                if (allowed)
                {
                    Symbol function = makeRoot(beforeSymbol(b).text + ":" + method, postValue(a), postId(a),
                        beforeSymbol(b).suppressed, beforeSymbol(b).globalDerived,
                        instanceNamecall || (!nativeMethodPath.empty() && nativeGlobalMatches(nativeMethodPath, postId(a))),
                        methodLoc, regLoc(a), nativeMethodPath);
                    function.valuePath = appendPath(appendPath(beforeSymbol(b).valuePath, methodLoc), regLoc(a));
                    assign(a, function);
                    std::string rejection;
                    Symbol self = directClone(beforeSymbol(b), regLoc(a + 1), true, &rejection);
                    if (!self.empty()) assign(a + 1, self); else clear(a + 1);
                    recordSimple(a, methodLoc, function.valuePath, 8);
                    recordSimple(a + 1, regLoc(b), !self.empty() ? self.valuePath : 0, 3);
                    semanticInteresting = !function.suppressed;
                }
                else
                {
                    clear(a); clear(a + 1);
                    recordSimple(a, methodLoc, 0, 8);
                    recordSimple(a + 1, regLoc(b), 0, 3);
                }
            }
            else
            {
                clear(a); clear(a + 1);
                recordSimple(a, methodLoc, 0, 8);
                recordSimple(a + 1, regLoc(b), 0, 3);
            }
            if (valid(b))
                recordSimple(a, regLoc(b), 0, 8);
            if (config.autonomousBranchDepth > 0 && !pending.luaReturnSources.empty())
            {
                const int callPc = pending.pc + Luau::getOpLength(
                    static_cast<LuauOpcode>(opcode)
                );
                if (callPc >= 0 && callPc < frame.proto->sizecode)
                {
                    const std::uint32_t callInstruction = frame.proto->code[callPc];
                    const int callOpcode = LUAU_INSN_OP(callInstruction);
                    if (callOpcode == LOP_CALL || callOpcode == LOP_CALLFB)
                    {
                        const int callBase = LUAU_INSN_A(callInstruction);
                        const int encodedResults = LUAU_INSN_C(callInstruction);
                        const int resultCount = encodedResults == 0
                            ? static_cast<int>(pending.luaReturnSources.size())
                            : std::max(0, encodedResults - 1);
                        const std::uint32_t returnOperation = textLocation(
                            LocationKind::Operation,
                            "FUSED_LUA_RETURN line=" + std::to_string(pending.luaReturnLine) +
                                " returnI=" + std::to_string(pending.luaReturnInstruction) +
                                "@I" + std::to_string(instructions)
                        );
                        const std::string methodSlotLabel = tableSlotLabel(pending, b, method);
                        const std::uint32_t methodSlotLocation = textLocation(
                            LocationKind::TableSlot,
                            methodSlotLabel
                        );
                        const std::uint32_t methodSlotWrite = registerWriteVersion(
                            methodSlotLocation
                        );
                        for (int index = 0; index < resultCount && valid(callBase + index); ++index)
                        {
                            const int resultRegister = callBase + index;
                            std::uint32_t resultNode = 0;
                            if (index < static_cast<int>(pending.luaReturnSources.size()))
                            {
                                const VersionedWriteSource& source =
                                    pending.luaReturnSources[static_cast<std::size_t>(index)];
                                resultNode = recordRegisterWrite(
                                    regLoc(resultRegister),
                                    source.location,
                                    source.writeNode,
                                    nullptr,
                                    returnOperation,
                                    9,
                                    true
                                );
                            }
                            else
                            {
                                const std::uint32_t nilLocation = textLocation(
                                    LocationKind::Literal,
                                    "nil:nil"
                                );
                                rememberAutonomousTerminalValue(nilLocation, "nil:nil");
                                resultNode = recordRegisterWrite(
                                    regLoc(resultRegister),
                                    nilLocation,
                                    0,
                                    nullptr,
                                    returnOperation,
                                    9,
                                    true
                                );
                            }
                            for (const VersionedWriteSource& argument : pending.luaReturnArguments)
                            {
                                recordRegisterWrite(
                                    regLoc(resultRegister),
                                    argument.location,
                                    argument.writeNode,
                                    nullptr,
                                    returnOperation,
                                    9
                                );
                            }
                            if (methodSlotWrite != 0)
                            {
                                recordRegisterWrite(
                                    regLoc(resultRegister),
                                    methodSlotLocation,
                                    methodSlotWrite,
                                    nullptr,
                                    returnOperation,
                                    9
                                );
                            }
                            rememberAutonomousNodeName(
                                resultNode,
                                frame.proto,
                                callPc,
                                resultRegister,
                                frame.serial
                            );
                            rememberAutonomousNodeValue(
                                resultNode, postValue(resultRegister), postId(resultRegister));
                        }
                        recordLuaPostCallSlots(callBase, resultCount, callPc);
                    }
                }
            }
            // The VM can execute a Lua NAMECALL and its following CALL as one
            // fused operation. In that case the child frame is entered while
            // NAMECALL is still the parent's pending instruction, so no later
            // CALL debug step exists to create the Lua-call connection event.
            // seedParameters records the exact child prototype/frame on this
            // pending NAMECALL; materialize the skipped CALL here even for a
            // void callee. Without it, the selected child body is emitted but
            // never invoked, so table mutations that feed a native root replay
            // as nil.
            if (config.autonomousBranchDepth > 0 &&
                pending.luaCalleeFunctionIndex !=
                    std::numeric_limits<std::uint32_t>::max())
            {
                const int callPc = pending.pc + Luau::getOpLength(
                    static_cast<LuauOpcode>(opcode)
                );
                if (callPc >= 0 && callPc < frame.proto->sizecode)
                {
                    const std::uint32_t callInstruction = frame.proto->code[callPc];
                    const int callOpcode = LUAU_INSN_OP(callInstruction);
                    if (callOpcode == LOP_CALL || callOpcode == LOP_CALLFB)
                    {
                        const int callBase = LUAU_INSN_A(callInstruction);
                        const int encodedArguments = LUAU_INSN_B(callInstruction);
                        const int argumentCount = encodedArguments == 0
                            ? std::max(0, pending.preActiveSlots - callBase - 1)
                            : std::max(0, encodedArguments - 1);

                        ++instructions;
                        publishedInstructionCount.store(
                            instructions,
                            std::memory_order_release
                        );
                        appendRecent(trace, callInstruction, depth, callPc);

                        const std::uint32_t parentFunction = frame.proto->bytecodeid >= 0
                            ? static_cast<std::uint32_t>(frame.proto->bytecodeid)
                            : std::numeric_limits<std::uint32_t>::max();
                        if (retainVmLuaCallSite(
                                parentFunction, static_cast<std::uint32_t>(callPc)))
                        {
                            AutonomousLuaCallEvent event;
                            event.instruction = instructions;
                            event.frameSerial = frame.serial;
                            event.functionIndex = parentFunction;
                            event.programCounter = static_cast<std::uint32_t>(callPc);
                            event.childFunctionIndex = pending.luaCalleeFunctionIndex;
                            event.childFrameSerial = pending.luaCalleeFrameSerial;
                            event.calleeWriteNode = registerWriteVersion(regLoc(callBase));

                            if (argumentCount > 0)
                            {
                                AutonomousOperand self;
                                // NAMECALL synthesizes A+1 from its receiver B. The
                                // fused child begins before the parent's NAMECALL
                                // post-state is committed, so B is the exact
                                // unambiguous version for the implicit self value.
                                self.writeNode = exactRegisterWriteBefore(b);
                                self.observedValue = valueBefore(pending, b);
                                self.fallbackExpression =
                                    autonomousValueExpression(self.observedValue);
                                event.arguments.push_back(std::move(self));
                            }
                            for (int index = 1; index < argumentCount; ++index)
                            {
                                const int argumentRegister = callBase + 1 + index;
                                if (valid(argumentRegister))
                                    event.arguments.push_back(autonomousOperand(argumentRegister));
                            }
                            autonomousLuaCalls.push_back(std::move(event));
                        }
                        semantic << " FUSED_LUA_CALL_EXECUTED args=" << argumentCount;
                    }
                }
            }
            if (config.autonomousBranchDepth > 0 && beforeSymbol(b).instanceDerived)
            {
                const std::uint32_t functionWriteNode = registerWriteVersion(regLoc(a));
                autonomousNamecalls[functionWriteNode] = AutonomousNamecallResolution{
                    instructions,
                    exactRegisterWriteBefore(b),
                    autonomousReceiverExpression(b),
                    method,
                };

                const int callPc = pending.pc + Luau::getOpLength(
                    static_cast<LuauOpcode>(opcode)
                );
                int observedPc = pending.pc;
                if (thread && thread->ci && thread->ci->savedpc &&
                    frame.proto == frameProto(thread->ci))
                {
                    observedPc = static_cast<int>(thread->ci->savedpc - frame.proto->code) - 1;
                }
                if (confirmed && postStateAvailable && callPc >= 0 &&
                    callPc < frame.proto->sizecode && observedPc > callPc)
                {
                    const std::uint32_t callInstruction = frame.proto->code[callPc];
                    const int callOpcode = LUAU_INSN_OP(callInstruction);
                    if (callOpcode == LOP_CALL || callOpcode == LOP_CALLFB)
                    {
                        const int callBase = LUAU_INSN_A(callInstruction);
                        const int encodedArguments = LUAU_INSN_B(callInstruction);
                        const int encodedReturns = LUAU_INSN_C(callInstruction);
                        const int argumentCount = encodedArguments == 0
                            ? std::max(0, pending.preActiveSlots - callBase - 1)
                            : std::max(0, encodedArguments - 1);
                        const int postSlots = activeFrameSlots(thread, thread->ci);
                        const DynamicResultObservation dynamicResults = encodedReturns == 0
                            ? dynamicResultCount(
                                pending,
                                postIdentities,
                                callBase,
                                registerCount,
                                postSlots
                            )
                            : DynamicResultObservation{};
                        const int resultCount = encodedReturns == 0
                            ? dynamicResults.count
                            : std::max(0, encodedReturns - 1);

                        ++instructions;
                        publishedInstructionCount.store(instructions, std::memory_order_release);
                        appendRecent(trace, callInstruction, depth, callPc);

                        AutonomousTrigger trigger;
                        trigger.kind = AutonomousTriggerKind::InstanceNamecall;
                        trigger.instruction = instructions;
                        trigger.frameSerial = frame.serial;
                        if (frame.proto->bytecodeid >= 0 && callPc >= 0)
                        {
                            trigger.functionIndex = static_cast<std::uint32_t>(frame.proto->bytecodeid);
                            trigger.programCounter = static_cast<std::uint32_t>(callPc);
                        }
                        trigger.receiverWriteNode = exactRegisterWriteBefore(b);
                        trigger.receiverExpression = autonomousReceiverExpression(b);
                        trigger.member = method;
                        for (int index = 1; index < argumentCount; ++index)
                        {
                            const int argumentRegister = callBase + 1 + index;
                            if (valid(argumentRegister))
                                trigger.arguments.push_back(autonomousOperand(argumentRegister));
                        }

                        for (int index = 0; index < resultCount && valid(callBase + index); ++index)
                        {
                            const int resultRegister = callBase + index;
                            addUnique(pending.usage.writes, resultRegister, registerCount);
                            const std::uint32_t returnLocation = textLocation(
                                LocationKind::CallReturn,
                                "NAMECALL:" + method + ":I" + std::to_string(instructions) +
                                    ":" + std::to_string(index + 1),
                                static_cast<std::uint32_t>(index + 1)
                            );
                            const bool instanceResult = isRobloxInstanceValue(postRaw(resultRegister));
                            const std::string resultPath = beforeSymbol(b).nativePath.empty()
                                ? std::string{}
                                : beforeSymbol(b).nativePath + ":" + method + "()";
                            Symbol result = makeRoot(
                                "namecallret:" + method,
                                postValue(resultRegister),
                                postId(resultRegister),
                                beforeSymbol(b).suppressed,
                                true,
                                postValue(resultRegister).rfind("function:C-function", 0) == 0,
                                returnLocation,
                                regLoc(resultRegister),
                                resultPath,
                                instanceResult
                            );
                            result.valuePath = appendPath(
                                appendPath(beforeSymbol(b).valuePath, returnLocation),
                                regLoc(resultRegister)
                            );
                            assign(resultRegister, result);
                            rememberAutonomousTerminalValue(returnLocation, postValue(resultRegister));
                            recordSimple(resultRegister, returnLocation, result.valuePath, 9);
                            trigger.resultWriteNodes.push_back(
                                registerWriteVersion(regLoc(resultRegister))
                            );
                        }
                        if (resultCount == 0)
                            clear(callBase);
                        autonomousTriggers.push_back(std::move(trigger));
                        semantic << " INSTANCE_NAMECALL_EXECUTED args=" << argumentCount
                                 << " returns=" << resultCount;
                    }
                }
            }
            semantic << (beforeSymbol(b).instanceDerived ? "INSTANCE_NAMECALL_RESOLVE R" : "METHOD_RESOLVE R")
                     << b << ":" << escapeText(method) << " -> R" << a;
            break;
        }
        case LOP_CALL: case LOP_CALLFB:
        {
            const int availableCapturedArguments = std::max(
                0,
                static_cast<int>(pending.preValues.size()) - a - 1
            );
            const int argc = std::min(
                b == 0 ? std::max(0, pending.preActiveSlots - a - 1) : std::max(0, b - 1),
                availableCapturedArguments
            );
            const int postSlots = confirmed && postStateAvailable
                ? activeFrameSlots(thread, thread ? thread->ci : nullptr)
                : pending.preActiveSlots;
            const DynamicResultObservation dynamicResults = c == 0 && confirmed && postStateAvailable
                ? dynamicResultCount(pending, postIdentities, a, registerCount, postSlots)
                : DynamicResultObservation{};
            const int retc = c == 0 ? dynamicResults.count : c - 1;
            const int hintedRetc = c == 0
                ? (dynamicResults.reliable ? dynamicResults.count : -1)
                : c - 1;

            // The pre-instruction decoder cannot know a dynamic result count.
            // Replace its write range with the genuine post-call result range so
            // untouched arguments never appear as call return writes.
            pending.usage.writes.clear();
            for (int index = 0; index < retc; ++index)
                addUnique(pending.usage.writes, a + index, registerCount);

            Symbol function = beforeSymbol(a);
            const bool lineageNativeCall = !function.empty() && function.globalFunction;
            // Only an exact captured host identity is safe to emit as a direct
            // native path. A C closure returned by coroutine.wrap or another
            // factory may carry provenance such as "coroutine.wrap()", but
            // replaying that expression is not the same closure. Those calls
            // resolve through their exact register write/external identity.
            std::string resolvedFunctionExpression = nativePathForIdentity(preId(a));
            const bool identityNativeCall = !lineageNativeCall && !resolvedFunctionExpression.empty();
            if (identityNativeCall)
            {
                // Promote captured host identity to a normal native root. This
                // keeps trace symbolization and call-result lineage working
                // even after an obfuscator's table-vreg entry has expired.
                const std::uint32_t nativeLocation =
                    textLocation(LocationKind::Global, resolvedFunctionExpression);
                function = makeRoot(
                    "native-identity:" + resolvedFunctionExpression,
                    valueBefore(pending, a),
                    preId(a),
                    ignoredPath(resolvedFunctionExpression),
                    true,
                    true,
                    nativeLocation,
                    regLoc(a),
                    resolvedFunctionExpression
                );
                setBeforeSymbol(a, function);
            }
            // Every concrete C closure is an autonomous observation root. A
            // stable global path improves emitted names, but must never be a
            // prerequisite: executor/Roblox callbacks and dynamically wrapped
            // host closures are often reachable only through tables.
            const bool nativeCall = pending.calleeIsCClosure;
            const bool instanceCall = nativeCall && argc > 0 && valid(a + 1) &&
                beforeSymbol(a + 1).instanceDerived;
            const bool retainNativeCallEvent =
                retainVmNativeCall(resolvedFunctionExpression);
            const bool deferVmNativeCall = config.virtualMachineAnalysisOnly &&
                nativeCall && !retainNativeCallEvent;
            std::optional<AutonomousTrigger> autonomousCall;
            if (config.autonomousBranchDepth > 0 && nativeCall &&
                (retainNativeCallEvent || deferVmNativeCall))
            {
                AutonomousTrigger trigger;
                trigger.kind = AutonomousTriggerKind::NativeCall;
                trigger.instruction = instructions;
                trigger.frameSerial = frame.serial;
                if (frame.proto->bytecodeid >= 0 && pending.pc >= 0)
                {
                    trigger.functionIndex = static_cast<std::uint32_t>(frame.proto->bytecodeid);
                    trigger.programCounter = static_cast<std::uint32_t>(pending.pc);
                }
                trigger.calleeWriteNode = exactRegisterWriteBefore(a);
                trigger.calleeExpression = resolvedFunctionExpression;
                trigger.calleeObservedValue = valueBefore(pending, a);

                const auto namecall = autonomousNamecalls.find(trigger.calleeWriteNode);
                int firstArgument = 0;
                if (instanceCall && namecall != autonomousNamecalls.end())
                {
                    trigger.kind = AutonomousTriggerKind::InstanceNamecall;
                    trigger.receiverWriteNode = namecall->second.receiverWriteNode;
                    trigger.receiverExpression = namecall->second.receiverExpression;
                    trigger.member = namecall->second.method;
                    firstArgument = 1;
                }
                for (int index = firstArgument; index < argc && valid(a + 1 + index); ++index)
                    trigger.arguments.push_back(autonomousOperand(a + 1 + index));
                autonomousCall = std::move(trigger);
            }
            std::optional<AutonomousLuaCallEvent> autonomousLuaCall;
            const std::uint32_t callFunctionIndex = frame.proto->bytecodeid >= 0
                ? static_cast<std::uint32_t>(frame.proto->bytecodeid)
                : std::numeric_limits<std::uint32_t>::max();
            if (config.autonomousBranchDepth > 0 && !nativeCall &&
                pending.luaCalleeFunctionIndex !=
                    std::numeric_limits<std::uint32_t>::max() &&
                retainVmLuaCallSite(
                    callFunctionIndex, static_cast<std::uint32_t>(pending.pc)))
            {
                AutonomousLuaCallEvent event;
                event.instruction = instructions;
                event.frameSerial = frame.serial;
                if (frame.proto->bytecodeid >= 0 && pending.pc >= 0)
                {
                    event.functionIndex =
                        static_cast<std::uint32_t>(frame.proto->bytecodeid);
                    event.programCounter = static_cast<std::uint32_t>(pending.pc);
                }
                event.childFunctionIndex = pending.luaCalleeFunctionIndex;
                event.childFrameSerial = pending.luaCalleeFrameSerial;
                event.calleeWriteNode = exactRegisterWriteBefore(a);
                for (int index = 0; index < argc && valid(a + 1 + index); ++index)
                    event.arguments.push_back(autonomousOperand(a + 1 + index));
                autonomousLuaCall = std::move(event);
            }
            recordRuntimeCallHint(frame, pending, argc, hintedRetc);
            if (identityNativeCall)
            {
                // Identity fallback is also a native-symbolization trigger.
                // The pre-step refresh could not recognize this call from
                // lineage alone, so reinforce its vreg operands here exactly
                // once after resolving the captured host function.
                for (int reg = a; reg <= a + argc && valid(reg); ++reg)
                {
                    reinforceRegisterVreg(frame.symbols[reg]);
                    setBeforeSymbol(reg, frame.symbols[reg]);
                }
                setBeforeSymbol(a, function);
            }
            if (!resolvedFunctionExpression.empty() && outputReinforcedNow())
            {
                recordSegmentedCall(
                    trace,
                    frame,
                    depth,
                    pending,
                    resolvedFunctionExpression,
                    a + 1,
                    argc,
                    retc,
                    instanceCall
                );
            }
            if (config.mathSymbolization && nativeCall &&
                isMathNativePath(resolvedFunctionExpression))
            {
                std::vector<int> mathArguments;
                for (int index = 0; index < argc && valid(a + 1 + index); ++index)
                    mathArguments.push_back(a + 1 + index);
                symbolizeTriggerOperands(
                    "MATH_SYMBOLIZATION",
                    resolvedFunctionExpression,
                    mathArguments,
                    retc > 0 ? a : -1
                );
                ++mathSymbolizationEvents;
            }
            std::vector<OriginDiscovery> originDiscoveries;
            if (nativeCall && !config.autonomousAnalysisOnly)
            {
                for (int index = 0; index < argc && valid(a + 1 + index); ++index)
                {
                    std::vector<OriginDiscovery> found = symbolizeArgumentOrigins(trace, frame, depth,
                        index + 1, a + 1 + index, preId(a + 1 + index), beforeSymbols);
                    originDiscoveries.insert(originDiscoveries.end(),
                        std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
                }
                markRelevantReg(a);
                for (int index = 0; index < argc; ++index)
                    markRelevantReg(a + 1 + index);
            }

            if (config.writeBacktrace)
            {
                CallRecord call;
                call.functionLocation = regLoc(a);
                call.functionValueId = internString(valueBefore(pending, a));
                call.functionPath = function.valuePath;
                call.globalCall = nativeCall ? 1 : 0;
                call.argumentOffset = static_cast<std::uint32_t>(backtraceCallArguments.size());
                for (int index = 0; index < argc && valid(a + 1 + index); ++index)
                {
                    const int reg = a + 1 + index;
                    CallArgumentRecord arg;
                    arg.reg = static_cast<std::uint16_t>(reg);
                    arg.registerLocation = regLoc(reg);
                    arg.valueId = internString(valueBefore(pending, reg));
                    // Parameters/arguments are history-only unless an explicit
                    // root already exists; the immutable write node is the
                    // authoritative origin source.
                    arg.valuePath = beforeSymbol(reg).valuePath;
                    arg.destinationHistory = destinationHistories[regLoc(reg)];
                    arg.writeNode = registerWriteVersion(regLoc(reg));
                    backtraceCallArguments.push_back(arg);
                }
                call.argumentCount = static_cast<std::uint16_t>(std::min(argc, 65535));
                calls.push_back(call);
            }

            std::vector<Symbol> observedInputs;
            if (!function.empty()) observedInputs.push_back(function);
            for (int index = 0; index < argc && valid(a + 1 + index); ++index)
                if (!beforeSymbol(a + 1 + index).empty()) observedInputs.push_back(beforeSymbol(a + 1 + index));

            for (int index = 0; index < retc && valid(a + index); ++index)
            {
                const int reg = a + index;
                const std::uint32_t returnLoc = textLocation(LocationKind::CallReturn,
                    "I" + std::to_string(instructions) + ":" + std::to_string(index + 1),
                    static_cast<std::uint32_t>(index + 1));
                Symbol result;
                if (nativeCall)
                {
                    const std::string resultValue = postValue(reg);
                    const bool instanceResult = isRobloxInstanceValue(postRaw(reg));
                    const std::string resultPath = function.nativePath.empty()
                        ? std::string{}
                        : function.nativePath + "()";
                    result = makeRoot("callret", resultValue, postId(reg), function.suppressed,
                        true, resultValue.rfind("function:C-function", 0) == 0,
                        returnLoc, regLoc(reg), resultPath, instanceResult);
                    result.valuePath = appendPath(appendPath(function.valuePath, returnLoc), regLoc(reg));
                    assign(reg, result);
                }
                else
                    clear(reg);
                if (!nativeCall)
                {
                    const std::uint32_t returnOperation = textLocation(
                        LocationKind::Operation,
                        "LUA_RETURN[" + std::to_string(index + 1) + "] line=" +
                            std::to_string(pending.luaReturnLine) + " returnI=" +
                            std::to_string(pending.luaReturnInstruction) + "@I" +
                            std::to_string(instructions)
                    );
                    if (index < static_cast<int>(pending.luaReturnSources.size()))
                    {
                        const VersionedWriteSource& source =
                            pending.luaReturnSources[static_cast<std::size_t>(index)];
                        recordTransfer(
                            transfers,
                            regLoc(reg),
                            source.location,
                            appendPath(appendPath(0, source.location), regLoc(reg)),
                            9,
                            nullptr,
                            returnOperation,
                            source.writeNode
                        );
                    }
                    else
                    {
                        recordRegisterWrite(
                            regLoc(reg), 0, 0, nullptr, returnOperation, 9
                        );
                    }
                    for (const VersionedWriteSource& argument : pending.luaReturnArguments)
                    {
                        recordRegisterWrite(
                            regLoc(reg),
                            argument.location,
                            argument.writeNode,
                            nullptr,
                            returnOperation,
                            9
                        );
                    }
                    // A Lua return value also depends on the closure selected
                    // by CALL. Without this edge the return expression can be
                    // retained while the NEWCLOSURE/DUPCLOSURE that defines
                    // its callee is removed from the surviving bytecode.
                    recordRegisterWrite(
                        regLoc(reg),
                        regLoc(a),
                        exactRegisterWriteBefore(a),
                        nullptr,
                        returnOperation,
                        9
                    );
                }
                else
                {
                    rememberAutonomousTerminalValue(returnLoc, postValue(reg));
                    recordSimple(reg, returnLoc,
                        !result.empty() ? result.valuePath : appendPath(appendPath(0, returnLoc), regLoc(reg)), 9);
                    if (!pending.unwindOutcomeSources.empty())
                    {
                        const std::uint32_t callbackOperation = textLocation(
                            LocationKind::Operation,
                            "NATIVE_CALLBACK_RESULT@I" + std::to_string(instructions)
                        );
                        for (const VersionedWriteSource& outcome : pending.unwindOutcomeSources)
                        {
                            recordRegisterWrite(
                                regLoc(reg),
                                outcome.location,
                                outcome.writeNode,
                                nullptr,
                                callbackOperation,
                                27
                            );
                        }
                    }
                }
                if (autonomousCall)
                {
                    autonomousCall->resultWriteNodes.push_back(registerWriteVersion(regLoc(reg)));
                }
                if (autonomousLuaCall)
                {
                    autonomousLuaCall->resultWriteNodes.push_back(
                        registerWriteVersion(regLoc(reg)));
                }
            }
            if (!nativeCall)
                recordLuaPostCallSlots(a, retc, pending.pc);
            if (autonomousCall)
            {
                if (deferVmNativeCall)
                {
                    VmNativeCallRecord record;
                    record.instruction = autonomousCall->instruction;
                    record.functionIndex = autonomousCall->functionIndex;
                    record.programCounter = autonomousCall->programCounter;
                    record.frameSerial = autonomousCall->frameSerial;
                    record.calleeWriteNode = autonomousCall->calleeWriteNode;
                    record.calleeExpressionId = internString(
                        autonomousCall->calleeExpression);
                    record.calleeObservedValueId = internString(
                        autonomousCall->calleeObservedValue);
                    record.argumentOffset = static_cast<std::uint32_t>(
                        vmNativeCallOperands.size());
                    record.resultOffset = static_cast<std::uint32_t>(
                        vmNativeCallResults.size());
                    record.argumentCount = static_cast<std::uint16_t>(
                        std::min<std::size_t>(autonomousCall->arguments.size(), 65535));
                    record.resultCount = static_cast<std::uint16_t>(
                        std::min<std::size_t>(autonomousCall->resultWriteNodes.size(), 65535));
                    for (std::size_t index = 0; index < record.argumentCount; ++index)
                    {
                        const AutonomousOperand& operand =
                            autonomousCall->arguments[index];
                        vmNativeCallOperands.push_back(VmNativeCallOperandRecord{
                            operand.writeNode,
                            internString(operand.fallbackExpression),
                            internString(operand.observedValue),
                        });
                    }
                    for (std::size_t index = 0; index < record.resultCount; ++index)
                    {
                        vmNativeCallResults.push_back(
                            autonomousCall->resultWriteNodes[index]);
                    }
                    vmNativeCalls.push_back(record);
                }
                else
                    autonomousTriggers.push_back(std::move(*autonomousCall));
            }
            if (autonomousLuaCall)
                autonomousLuaCalls.push_back(std::move(*autonomousLuaCall));

            semantic << (semantic.tellp() != std::streampos(0) ? " " : "")
                     << (instanceCall ? "INSTANCE_FUNCTION_CALL" :
                (identityNativeCall ? "NATIVE_IDENTITY_FUNCTION_CALL" :
                (nativeCall ? "GLOBAL_FUNCTION_CALL" : "CALL"))) << " R" << a
                     << " args=" << argc << " returns=" << retc;
            for (int index = 0; index < argc && valid(a + 1 + index); ++index)
            {
                const int reg = a + 1 + index;
                semantic << " arg" << (index + 1) << "=R" << reg;
                if (!beforeSymbol(reg).empty()) semantic << "{" << beforeSymbol(reg).text << '}';
                if (nativeCall)
                    semantic << " value=\"" << escapeText(valueBefore(pending, reg), 500) << '"';
            }
            appendOriginDiscoveries(semantic, originDiscoveries, supplementalDefinitionIds);
            semanticInteresting = nativeCall || std::any_of(observedInputs.begin(), observedInputs.end(), symbolUnsuppressed);
            break;
        }
        case LOP_FASTCALL: case LOP_FASTCALL1: case LOP_FASTCALL2: case LOP_FASTCALL2K: case LOP_FASTCALL3:
        {
            const std::string builtin = builtinName(a).empty() ? "builtin#" + std::to_string(a) : std::string(builtinName(a));
            const std::uint32_t functionLoc = textLocation(LocationKind::Global, builtin);

            int callPc = -1;
            const int expectedCallPc = pending.pc + c;
            if (expectedCallPc > pending.pc && expectedCallPc < frame.proto->sizecode)
            {
                const int expectedOpcode = LUAU_INSN_OP(frame.proto->code[expectedCallPc]);
                if (expectedOpcode == LOP_CALL || expectedOpcode == LOP_CALLFB)
                    callPc = expectedCallPc;
            }
            if (callPc < 0)
            {
                const int scanEnd = std::min(frame.proto->sizecode, pending.pc + std::max(3, c + 3));
                for (int candidate = pending.pc + 1; candidate < scanEnd; ++candidate)
                {
                    const int candidateOpcode = LUAU_INSN_OP(frame.proto->code[candidate]);
                    if (candidateOpcode == LOP_CALL || candidateOpcode == LOP_CALLFB)
                    {
                        callPc = candidate;
                        break;
                    }
                }
            }

            int callRegister = -1;
            int argumentCount = 0;
            int resultCount = 0;
            int hintedResultCount = -1;
            if (callPc >= 0)
            {
                const std::uint32_t callInstruction = frame.proto->code[callPc];
                callRegister = LUAU_INSN_A(callInstruction);
                const int callB = LUAU_INSN_B(callInstruction);
                const int callC = LUAU_INSN_C(callInstruction);
                argumentCount = callB == 0
                    ? std::max(0, pending.preActiveSlots - callRegister - 1)
                    : callB - 1;
                const int postSlots = confirmed && postStateAvailable
                    ? activeFrameSlots(thread, thread ? thread->ci : nullptr)
                    : pending.preActiveSlots;
                const DynamicResultObservation dynamicResults = callC == 0 && confirmed && postStateAvailable
                    ? dynamicResultCount(pending, postIdentities, callRegister, registerCount, postSlots)
                    : DynamicResultObservation{};
                resultCount = callC == 0 ? dynamicResults.count : callC - 1;
                hintedResultCount = callC == 0
                    ? (dynamicResults.reliable ? dynamicResults.count : -1)
                    : callC - 1;
                argumentCount = std::min(argumentCount, std::max(0, registerCount - callRegister - 1));
                resultCount = std::min(resultCount, std::max(0, registerCount - callRegister));
                if (hintedResultCount >= 0)
                    hintedResultCount = std::min(hintedResultCount, std::max(0, registerCount - callRegister));
            }

            std::vector<int> argumentRegs;
            if (opcode == LOP_FASTCALL)
            {
                for (int index = 0; index < argumentCount; ++index)
                    addUnique(argumentRegs, callRegister + 1 + index, registerCount);
            }
            else
            {
                addUnique(argumentRegs, b, registerCount);
                if (opcode == LOP_FASTCALL2)
                    addUnique(argumentRegs, static_cast<int>(pending.auxiliary & 0xffu), registerCount);
                else if (opcode == LOP_FASTCALL3)
                {
                    addUnique(argumentRegs, static_cast<int>(LUAU_INSN_AUX_A(pending.auxiliary)), registerCount);
                    addUnique(argumentRegs, static_cast<int>(LUAU_INSN_AUX_B(pending.auxiliary)), registerCount);
                }
            }
            for (int reg : argumentRegs)
            {
                addUnique(pending.usage.reads, reg, registerCount);
                markRelevantReg(reg);
                if (opcode == LOP_FASTCALL && valid(reg))
                {
                    reinforceRegisterVreg(frame.symbols[reg]);
                    observeOutputReinforcementRead(frame.symbols[reg]);
                    setBeforeSymbol(reg, frame.symbols[reg]);
                }
            }

            int nextHeaderPc = pending.pc + 1;
            if (thread && thread->ci && thread->ci->savedpc && frame.proto->code)
                nextHeaderPc = static_cast<int>(thread->ci->savedpc - frame.proto->code) - 1;
            const bool optimized = callPc >= 0 && nextHeaderPc > callPc;
            std::vector<OriginDiscovery> originDiscoveries;
            if (optimized && config.mathSymbolization && isMathNativePath(builtin))
            {
                symbolizeTriggerOperands(
                    "MATH_SYMBOLIZATION",
                    builtin,
                    argumentRegs,
                    resultCount > 0 ? callRegister : -1
                );
                ++mathSymbolizationEvents;
            }

            // An optimized FASTCALL skips its fallback CALL instruction, so
            // the regular CALL handler never gets an execution trap for that
            // bytecode PC.  Attach the sparse observation to the fallback CALL
            // descriptor that the static decompiler actually emits.  This is
            // still only a refinement: unobserved or ambiguous widths remain
            // unknown and cannot erase static analysis.
            if (optimized && callPc >= 0 &&
                (config.captureReassembly || config.captureFullDecompilation ||
                 config.captureSegmentedDecompilation))
            {
                PendingInstruction callPending = pending;
                callPending.pc = callPc;
                callPending.instruction = frame.proto->code[callPc];
                recordRuntimeCallHint(frame, callPending, argumentCount, hintedResultCount);
            }

            if (optimized && !config.autonomousAnalysisOnly)
            {
                int argumentIndex = 1;
                for (int reg : argumentRegs)
                {
                    std::vector<OriginDiscovery> found = symbolizeArgumentOrigins(trace, frame, depth,
                        argumentIndex++, reg, preId(reg), beforeSymbols);
                    originDiscoveries.insert(originDiscoveries.end(),
                        std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
                }
            }

            if (optimized)
            {
                std::optional<AutonomousTrigger> autonomousFastcall;
                const bool retainFastcallEvent = retainVmNativeCall(builtin);
                const bool deferVmFastcall = config.virtualMachineAnalysisOnly &&
                    !retainFastcallEvent;
                if (config.autonomousBranchDepth > 0 &&
                    (retainFastcallEvent || deferVmFastcall))
                {
                    AutonomousTrigger trigger;
                    trigger.kind = AutonomousTriggerKind::NativeCall;
                    trigger.instruction = instructions;
                    trigger.frameSerial = frame.serial;
                    if (frame.proto->bytecodeid >= 0 && pending.pc >= 0)
                    {
                        trigger.functionIndex = static_cast<std::uint32_t>(frame.proto->bytecodeid);
                        trigger.programCounter = static_cast<std::uint32_t>(pending.pc);
                    }
                    trigger.calleeExpression = builtin;
                    for (int reg : argumentRegs)
                        trigger.arguments.push_back(autonomousOperand(reg));
                    autonomousFastcall = std::move(trigger);
                }
                if (config.writeBacktrace)
                {
                    CallRecord call;
                    call.functionLocation = functionLoc;
                    call.functionValueId = internString(builtin);
                    call.functionPath = appendPath(0, functionLoc);
                    call.globalCall = 1;
                    call.argumentOffset = static_cast<std::uint32_t>(backtraceCallArguments.size());
                    for (int reg : argumentRegs)
                    {
                        CallArgumentRecord arg;
                        arg.reg = static_cast<std::uint16_t>(reg);
                        arg.registerLocation = regLoc(reg);
                        arg.valueId = internString(valueBefore(pending, reg));
                        arg.valuePath = beforeSymbol(reg).valuePath;
                        arg.destinationHistory = destinationHistories[regLoc(reg)];
                        arg.writeNode = registerWriteVersion(regLoc(reg));
                        backtraceCallArguments.push_back(arg);
                    }
                    call.argumentCount = static_cast<std::uint16_t>(argumentRegs.size());
                    calls.push_back(call);
                }

                for (int index = 0; index < resultCount && valid(callRegister + index); ++index)
                {
                    const int reg = callRegister + index;
                    addUnique(pending.usage.writes, reg, registerCount);
                    const std::uint32_t returnLoc = textLocation(LocationKind::CallReturn,
                        "FASTCALL:" + builtin + ":I" + std::to_string(instructions) + ":" + std::to_string(index + 1),
                        static_cast<std::uint32_t>(index + 1));
                    Symbol result = makeRoot("fastcallret:" + builtin, postValue(reg), postId(reg), ignoredPath(builtin),
                        true, postValue(reg).rfind("function:C-function", 0) == 0, returnLoc, regLoc(reg));
                    result.valuePath = appendPath(appendPath(0, functionLoc), returnLoc);
                    result.valuePath = appendPath(result.valuePath, regLoc(reg));
                    assign(reg, result);
                    rememberAutonomousTerminalValue(returnLoc, postValue(reg));
                    recordSimple(reg, returnLoc, result.valuePath, 16);
                    if (autonomousFastcall)
                    {
                        autonomousFastcall->resultWriteNodes.push_back(registerWriteVersion(regLoc(reg)));
                    }
                }
                if (autonomousFastcall)
                {
                    if (deferVmFastcall)
                    {
                        VmNativeCallRecord record;
                        record.instruction = autonomousFastcall->instruction;
                        record.functionIndex = autonomousFastcall->functionIndex;
                        record.programCounter = autonomousFastcall->programCounter;
                        record.frameSerial = autonomousFastcall->frameSerial;
                        record.calleeWriteNode = autonomousFastcall->calleeWriteNode;
                        record.calleeExpressionId = internString(
                            autonomousFastcall->calleeExpression);
                        record.calleeObservedValueId = internString(
                            autonomousFastcall->calleeObservedValue);
                        record.argumentOffset = static_cast<std::uint32_t>(
                            vmNativeCallOperands.size());
                        record.resultOffset = static_cast<std::uint32_t>(
                            vmNativeCallResults.size());
                        record.argumentCount = static_cast<std::uint16_t>(
                            std::min<std::size_t>(
                                autonomousFastcall->arguments.size(), 65535));
                        record.resultCount = static_cast<std::uint16_t>(
                            std::min<std::size_t>(
                                autonomousFastcall->resultWriteNodes.size(), 65535));
                        for (std::size_t index = 0;
                             index < record.argumentCount;
                             ++index)
                        {
                            const AutonomousOperand& operand =
                                autonomousFastcall->arguments[index];
                            vmNativeCallOperands.push_back(VmNativeCallOperandRecord{
                                operand.writeNode,
                                internString(operand.fallbackExpression),
                                internString(operand.observedValue),
                            });
                        }
                        for (std::size_t index = 0;
                             index < record.resultCount;
                             ++index)
                        {
                            vmNativeCallResults.push_back(
                                autonomousFastcall->resultWriteNodes[index]);
                        }
                        vmNativeCalls.push_back(record);
                    }
                    else
                        autonomousTriggers.push_back(std::move(*autonomousFastcall));
                }
            }

            semantic << (semantic.tellp() != std::streampos(0) ? " " : "")
                     << "FASTCALL " << builtin << " optimized=" << (optimized ? "true" : "false")
                     << " args=" << argumentRegs.size() << " returns=" << (optimized ? resultCount : 0);
            appendOriginDiscoveries(semantic, originDiscoveries, supplementalDefinitionIds);
            semanticInteresting = !ignoredPath(builtin) || std::any_of(argumentRegs.begin(), argumentRegs.end(), [&](int reg) {
                return symbolUnsuppressed(beforeSymbol(reg));
            });
            break;
        }
        case LOP_FORNPREP:
        {
            semantic << "NUMERIC_FOR_PREP limit=R" << a << " step=R" << (a + 1) << " index=R" << (a + 2);
            semanticInteresting = std::any_of(pending.usage.reads.begin(), pending.usage.reads.end(),
                [&](int reg) { return symbolUnsuppressed(beforeSymbol(reg)); });

            // The usual VM path performs no writes. If the slow path converted
            // one of the three operands in place, preserve that exact old
            // register version and annotate the conversion operation.
            for (int reg = a; reg <= a + 2 && valid(reg); ++reg)
            {
                const bool changed = reg >= static_cast<int>(pending.preIdentities.size()) ||
                    reg >= static_cast<int>(postIdentities.size()) || pending.preIdentities[reg] != postIdentities[reg];
                if (!changed)
                    continue;
                addUnique(pending.usage.writes, reg, registerCount);
                const std::uint32_t operationLoc = textLocation(LocationKind::Operation,
                    "FORNPREP_CONVERT@I" + std::to_string(instructions));
                const Symbol input = beforeSymbol(reg);
                if (!input.empty())
                    assign(reg, makeDerived("FORNPREP_CONVERT", {input}, postValue(reg), postId(reg), operationLoc, regLoc(reg)));
                else
                    clear(reg);
                recordSimple(reg, regLoc(reg), !frame.symbols[reg].empty() ? frame.symbols[reg].valuePath : 0,
                    17, operationLoc);
            }
            break;
        }
        case LOP_FORNLOOP:
        {
            const int limitReg = a;
            const int stepReg = a + 1;
            const int indexReg = a + 2;
            const std::uint32_t operationLoc = textLocation(LocationKind::Operation,
                "FORNLOOP_ADD@I" + std::to_string(instructions));
            std::vector<Symbol> inputs;
            if (!beforeSymbol(indexReg).empty()) inputs.push_back(beforeSymbol(indexReg));
            if (!beforeSymbol(stepReg).empty()) inputs.push_back(beforeSymbol(stepReg));
            if (!inputs.empty())
            {
                const bool pure = std::all_of(inputs.begin(), inputs.end(), [](const Symbol& input) { return input.pure; }) &&
                    (preId(indexReg).type == LUA_TNUMBER || preId(indexReg).type == LUA_TINTEGER) &&
                    (preId(stepReg).type == LUA_TNUMBER || preId(stepReg).type == LUA_TINTEGER) &&
                    (postId(indexReg).type == LUA_TNUMBER || postId(indexReg).type == LUA_TINTEGER);
                assign(indexReg, makeDerived("FORNLOOP_ADD", inputs, postValue(indexReg), postId(indexReg),
                    operationLoc, regLoc(indexReg), pure));
            }
            else
                clear(indexReg);
            recordSimple(indexReg, regLoc(indexReg), !frame.symbols[indexReg].empty() ? frame.symbols[indexReg].valuePath : 0,
                18, operationLoc);
            recordSimple(indexReg, regLoc(stepReg), !frame.symbols[indexReg].empty() ? frame.symbols[indexReg].valuePath : 0,
                18, operationLoc);
            semantic << "NUMERIC_FOR_ADVANCE index=R" << indexReg << " step=R" << stepReg
                     << " limit=R" << limitReg;
            semanticInteresting = symbolUnsuppressed(beforeSymbol(indexReg)) ||
                symbolUnsuppressed(beforeSymbol(stepReg)) || symbolUnsuppressed(frame.symbols[indexReg]);
            break;
        }
        case LOP_FORGLOOP:
        {
            const int resultCount = std::max(1, static_cast<int>(pending.auxiliary & 0xffu));
            std::vector<Symbol> iteratorInputs;
            for (int reg : pending.usage.reads)
                if (!beforeSymbol(reg).empty()) iteratorInputs.push_back(beforeSymbol(reg));

            for (int offset = 0; offset <= resultCount; ++offset)
            {
                const int destination = a + 2 + offset;
                if (!valid(destination))
                    continue;
                const bool changed = destination >= static_cast<int>(pending.preIdentities.size()) ||
                    destination >= static_cast<int>(postIdentities.size()) ||
                    pending.preIdentities[destination] != postIdentities[destination];
                if (!changed)
                    continue;

                const std::string role = offset == 0 ? "control" : "value" + std::to_string(offset);
                const std::uint32_t resultLoc = textLocation(LocationKind::CallReturn,
                    "FORGLOOP:" + role + "@I" + std::to_string(instructions),
                    static_cast<std::uint32_t>(offset));
                const bool suppressed = !iteratorInputs.empty() &&
                    std::all_of(iteratorInputs.begin(), iteratorInputs.end(), [](const Symbol& input) {
                        return input.suppressed;
                    });
                Symbol result = makeRoot("forgret:" + role, postValue(destination), postId(destination),
                    suppressed, false, false, resultLoc, regLoc(destination));
                if (!iteratorInputs.empty())
                    result.valuePath = appendPath(appendPath(iteratorInputs.front().valuePath, resultLoc), regLoc(destination));
                assign(destination, result);
                if (config.autonomousBranchDepth > 0)
                {
                    rememberAutonomousTerminalValue(resultLoc, postValue(destination));
                    recordSimple(destination, resultLoc, result.valuePath, 20);
                }
                else
                {
                    for (int source : pending.usage.reads)
                        recordSimple(destination, regLoc(source), result.valuePath, 20, resultLoc);
                }
                semantic << (semantic.tellp() != std::streampos(0) ? " " : "")
                         << "FORGLOOP_RESULT " << role << " -> R" << destination;
                semanticInteresting = semanticInteresting || symbolUnsuppressed(result);
            }
            break;
        }
        case LOP_RETURN:
        {
            if (config.virtualMachineAnalysisOnly)
            {
                VmReturnRecord returned;
                returned.instruction = instructions;
                returned.frameSerial = frame.serial;
                returned.sourceOffset = static_cast<std::uint32_t>(vmReturnSources.size());
                for (int reg : pending.usage.reads)
                {
                    if (!valid(reg) || returned.sourceCount ==
                        std::numeric_limits<std::uint16_t>::max())
                    {
                        continue;
                    }
                    VmReturnSource source;
                    source.writeNode = exactRegisterWriteBefore(reg);
                    if (source.writeNode != 0 && source.writeNode < registerWriteNodes.size())
                        source.valueId = registerWriteNodes.get(source.writeNode).valueId;
                    if (source.valueId == 0)
                        source.valueId = internString(valueBefore(pending, reg));
                    vmReturnSources.push_back(source);
                    ++returned.sourceCount;
                }
                vmReturns.push_back(returned);
            }
            if (config.autonomousBranchDepth > 0 && depth > 0 &&
                depth - 1 < static_cast<int>(trace.frames.size()))
            {
                FrameTrace& parent = trace.frames[static_cast<std::size_t>(depth - 1)];
                if (parent.pending.valid)
                {
                    const int parentOpcode = LUAU_INSN_OP(parent.pending.instruction);
                    std::uint32_t callInstruction = 0;
                    if (parentOpcode == LOP_CALL || parentOpcode == LOP_CALLFB)
                        callInstruction = parent.pending.instruction;
                    else if ((parentOpcode == LOP_NAMECALL || parentOpcode == LOP_NAMECALLUDATA) &&
                        parent.proto)
                    {
                        const int callPc = parent.pending.pc + Luau::getOpLength(
                            static_cast<LuauOpcode>(parentOpcode)
                        );
                        if (callPc >= 0 && callPc < parent.proto->sizecode)
                        {
                            const std::uint32_t candidate = parent.proto->code[callPc];
                            const int candidateOpcode = LUAU_INSN_OP(candidate);
                            if (candidateOpcode == LOP_CALL || candidateOpcode == LOP_CALLFB)
                                callInstruction = candidate;
                        }
                    }
                    if (callInstruction != 0)
                    {
                        parent.pending.luaReturnSources.clear();
                        parent.pending.luaReturnSources.reserve(pending.usage.reads.size());
                        for (int reg : pending.usage.reads)
                        {
                            if (!valid(reg))
                                continue;
                            parent.pending.luaReturnSources.push_back({
                                regLoc(reg),
                                exactRegisterWriteBefore(reg),
                            });
                        }
                        parent.pending.luaReturnArguments.clear();
                        parent.pending.luaReturnInstruction = instructions;
                        parent.pending.luaReturnLine = pending.line;
                        const int callBase = LUAU_INSN_A(callInstruction);
                        const int encodedArguments = LUAU_INSN_B(callInstruction);
                        const int availableArguments = std::max(
                            0,
                            static_cast<int>(parent.pending.preValues.size()) - callBase - 1
                        );
                        const int argumentCount = std::min(
                            encodedArguments == 0
                                ? std::max(0, parent.pending.preActiveSlots - callBase - 1)
                                : std::max(0, encodedArguments - 1),
                            availableArguments
                        );
                        const int parentRegisterCount = parent.proto
                            ? static_cast<int>(parent.proto->maxstacksize)
                            : 0;
                        const int overlappingChildSlots = std::max(
                            0,
                            std::min(registerCount, parentRegisterCount - callBase - 1)
                        );
                        parent.pending.luaPostCallSlots.clear();
                        parent.pending.luaPostCallSlots.reserve(
                            static_cast<std::size_t>(overlappingChildSlots)
                        );
                        for (int childRegister = 0;
                             childRegister < overlappingChildSlots;
                             ++childRegister)
                        {
                            parent.pending.luaPostCallSlots.push_back({
                                regLoc(childRegister),
                                exactRegisterWriteBefore(childRegister),
                            });
                        }
                        parent.pending.luaReturnArguments.reserve(
                            static_cast<std::size_t>(argumentCount)
                        );
                        for (int index = 0; index < argumentCount; ++index)
                        {
                            const int argumentRegister = callBase + 1 + index;
                            if (argumentRegister < 0 || argumentRegister >= parentRegisterCount)
                                continue;
                            const std::uint32_t location = registerLocation(
                                trace,
                                parent,
                                depth - 1,
                                argumentRegister
                            );
                            parent.pending.luaReturnArguments.push_back({
                                location,
                                registerWriteVersion(location),
                            });
                        }
                    }
                }
            }
            semantic << "RETURN";
            for (int reg : pending.usage.reads)
                if (!beforeSymbol(reg).empty()) semantic << " R" << reg << '{' << beforeSymbol(reg).text << '}';
            semanticInteresting = std::any_of(pending.usage.reads.begin(), pending.usage.reads.end(), [&](int reg) {
                return symbolUnsuppressed(beforeSymbol(reg));
            });
            break;
        }
        case LOP_ADD: case LOP_SUB: case LOP_MUL: case LOP_DIV: case LOP_MOD: case LOP_POW:
        case LOP_AND: case LOP_OR: case LOP_IDIV:
        case LOP_ADDK: case LOP_SUBK: case LOP_MULK: case LOP_DIVK: case LOP_MODK: case LOP_POWK:
        case LOP_ANDK: case LOP_ORK: case LOP_IDIVK: case LOP_SUBRK: case LOP_DIVRK:
        case LOP_CONCAT: case LOP_NOT: case LOP_MINUS: case LOP_LENGTH:
        {
            if (!config.autonomousAnalysisOnly && opcode == LOP_CONCAT &&
                postId(a).type == LUA_TSTRING)
            {
                symbolizeTriggerOperands(
                    "STRING_CONCAT_SYMBOLIZATION",
                    opcodeName(opcode),
                    pending.usage.reads,
                    a
                );
                ++concatSymbolizationEvents;
            }
            else if (config.mathSymbolization && isMathSymbolizationOpcode(opcode))
            {
                symbolizeTriggerOperands(
                    "MATH_SYMBOLIZATION",
                    opcodeName(opcode),
                    pending.usage.reads,
                    a
                );
                ++mathSymbolizationEvents;
            }
            const std::vector<int> pairPromoted = pairPromote(opcodeName(opcode));
            std::vector<Symbol> inputs;
            for (int reg : pending.usage.reads)
                if (!beforeSymbol(reg).empty()) inputs.push_back(beforeSymbol(reg));
            const std::uint32_t operationLoc = textLocation(LocationKind::Operation,
                std::string(opcodeName(opcode)) + "@I" + std::to_string(instructions));
            if (!inputs.empty() && valid(a))
            {
                const bool pure = operationTransferPure(opcode, inputs);
                Symbol result = makeDerived(opcodeName(opcode), inputs, postValue(a), postId(a), operationLoc, regLoc(a), pure);
                assign(a, result);
                semantic << (semantic.tellp() != std::streampos(0) ? " " : "")
                         << "MODIFIED_VALUE " << opcodeName(opcode) << " -> R" << a
                         << " pure=" << (pure ? "true" : "false");
                if (!pairPromoted.empty())
                {
                    semantic << " pair_symbolized=";
                    for (std::size_t index = 0; index < pairPromoted.size(); ++index)
                        semantic << (index == 0 ? "" : ",") << 'R' << pairPromoted[index];
                }
                semanticInteresting = symbolUnsuppressed(result);
            }
            else if (valid(a))
                clear(a);
            for (int sourceReg : pending.usage.reads)
                recordSimple(a, regLoc(sourceReg), frame.symbols[a].valuePath ? frame.symbols[a].valuePath :
                    appendPath(appendPath(appendPath(0, regLoc(sourceReg)), operationLoc), regLoc(a)),
                    10, operationLoc, nullptr, true);
            const bool constantRight = opcode == LOP_ADDK || opcode == LOP_SUBK || opcode == LOP_MULK ||
                opcode == LOP_DIVK || opcode == LOP_MODK || opcode == LOP_POWK ||
                opcode == LOP_ANDK || opcode == LOP_ORK || opcode == LOP_IDIVK;
            const bool constantLeft = opcode == LOP_SUBRK || opcode == LOP_DIVRK;
            if (constantRight || constantLeft)
            {
                const int constantIndex = constantLeft ? b : c;
                const std::string description = constantDescription(frame.proto, constantIndex);
                const std::uint32_t constantLoc = textLocation(LocationKind::Constant, description);
                rememberAutonomousTerminalValue(
                    constantLoc,
                    constantIndex >= 0 && constantIndex < frame.proto->sizek
                        ? formatValue(&frame.proto->k[constantIndex])
                        : std::string{"nil:nil"}
                );
                recordRegisterWrite(regLoc(a), constantLoc, 0, nullptr, operationLoc, 10);
            }
            break;
        }
        case LOP_GETVARARGS:
        {
            FrameTrace* parent = nullptr;
            int parentDepth = -1;
            int callBase = -1;
            int argumentCount = -1;
            if (depth > 0 && depth - 1 < static_cast<int>(trace.frames.size()))
            {
                FrameTrace& candidate = trace.frames[static_cast<std::size_t>(depth - 1)];
                if (candidate.pending.valid)
                {
                    const int parentOpcode = LUAU_INSN_OP(candidate.pending.instruction);
                    if (parentOpcode == LOP_CALL || parentOpcode == LOP_CALLFB)
                    {
                        parent = &candidate;
                        parentDepth = depth - 1;
                        callBase = LUAU_INSN_A(candidate.pending.instruction);
                        const int encodedArguments = LUAU_INSN_B(candidate.pending.instruction);
                        argumentCount = encodedArguments == 0
                            ? std::max(0, candidate.pending.preActiveSlots - callBase - 1)
                            : std::max(0, encodedArguments - 1);
                    }
                }
            }

            const int encodedResults = LUAU_INSN_B(pending.instruction);
            int resultCount = encodedResults == 0
                ? (argumentCount >= 0
                    ? std::max(0, argumentCount - static_cast<int>(frame.proto->numparams))
                    : std::max(0, activeFrameSlots(thread, thread ? thread->ci : nullptr) - a))
                : std::max(0, encodedResults - 1);
            resultCount = std::min(resultCount, std::max(0, registerCount - a));
            pending.usage.writes.clear();
            for (int index = 0; index < resultCount; ++index)
                addUnique(pending.usage.writes, a + index, registerCount);

            for (int index = 0; index < resultCount; ++index)
            {
                const int reg = a + index;
                clear(reg);
                const int callerArgument = static_cast<int>(frame.proto->numparams) + index;
                const std::uint32_t operationLoc = textLocation(
                    LocationKind::Operation,
                    "GETVARARGS[arg=" + std::to_string(callerArgument) + "]@I" +
                        std::to_string(instructions)
                );
                if (parent && callerArgument < argumentCount)
                {
                    const int sourceReg = callBase + 1 + callerArgument;
                    const int parentRegisterCount = parent->proto
                        ? static_cast<int>(parent->proto->maxstacksize)
                        : 0;
                    if (sourceReg >= 0 && sourceReg < parentRegisterCount)
                    {
                        const std::uint32_t sourceLoc = registerLocation(
                            trace,
                            *parent,
                            parentDepth,
                            sourceReg
                        );
                        recordSimple(
                            reg,
                            sourceLoc,
                            appendPath(appendPath(0, sourceLoc), regLoc(reg)),
                            11,
                            operationLoc
                        );
                        attachAutonomousTableState(
                            registerWriteVersion(regLoc(reg)),
                            postId(reg)
                        );
                        continue;
                    }
                }

                const std::uint32_t sourceLoc = textLocation(
                    LocationKind::Literal,
                    "nil:nil"
                );
                rememberAutonomousTerminalValue(sourceLoc, "nil:nil");
                recordSimple(
                    reg,
                    sourceLoc,
                    appendPath(appendPath(0, sourceLoc), regLoc(reg)),
                    11,
                    operationLoc
                );
            }
            break;
        }
        case LOP_LOADNIL: case LOP_LOADB: case LOP_LOADN: case LOP_LOADK: case LOP_LOADKX:
        case LOP_NEWCLOSURE: case LOP_DUPCLOSURE: case LOP_NEWTABLE: case LOP_DUPTABLE:
        {
            clear(a);
            std::string label;
            LocationKind kind = LocationKind::Literal;
            if (opcode == LOP_LOADK)
            {
                label = constantDescription(frame.proto, LUAU_INSN_D(pending.instruction));
                kind = LocationKind::Constant;
            }
            else if (opcode == LOP_LOADKX)
            {
                label = constantDescription(frame.proto, static_cast<int>(pending.auxiliary));
                kind = LocationKind::Constant;
            }
            else if (opcode == LOP_NEWCLOSURE || opcode == LOP_DUPCLOSURE)
            {
                label = postValue(a);
                kind = LocationKind::Closure;
            }
            else
                label = postValue(a);
            const std::uint32_t sourceLoc = textLocation(kind, label);
            rememberAutonomousTerminalValue(sourceLoc, postValue(a));
            const std::uint32_t closureWriteNode = recordSimple(
                a,
                sourceLoc,
                appendPath(appendPath(0, sourceLoc), regLoc(a)),
                12
            );

            if (config.autonomousBranchDepth > 0 &&
                (opcode == LOP_NEWCLOSURE || opcode == LOP_DUPCLOSURE))
            {
                const TValue* closureValue = postRaw(a);
                const Closure* childClosure = closureValue && ttisfunction(closureValue)
                    ? clvalue(closureValue)
                    : nullptr;
                if (childClosure && !childClosure->isC)
                {
                    Proto* const childProto = childClosure->l.p;
                    if (childProto)
                    {
                        AutonomousClosureDefinition& definition =
                            autonomousClosureDefinitions[sourceLoc];
                        if (definition.firstInstruction == 0)
                        {
                            definition.firstInstruction = instructions;
                            definition.sourceLocation = sourceLoc;
                            if (childProto->bytecodeid >= 0)
                            {
                                definition.prototypeIndex =
                                    static_cast<std::uint32_t>(childProto->bytecodeid);
                            }
                            if (frame.proto->bytecodeid >= 0)
                            {
                                definition.parentPrototypeIndex =
                                    static_cast<std::uint32_t>(frame.proto->bytecodeid);
                            }
                            definition.parameterCount = childProto->numparams;
                            definition.vararg = childProto->is_vararg != 0;
                        }
                        rememberAutonomousNodeName(
                            closureWriteNode,
                            frame.proto,
                            pending.pc,
                            a,
                            frame.serial
                        );
                    }
                    const std::uint32_t captureOperation = textLocation(
                        LocationKind::Operation,
                        "CAPTURE@I" + std::to_string(instructions)
                    );
                    int capturePc = pending.pc + 1;
                    for (int captureIndex = 0;
                         captureIndex < childClosure->nupvalues && capturePc < frame.proto->sizecode;
                         ++captureIndex, ++capturePc)
                    {
                        const std::uint32_t captureInstruction = frame.proto->code[capturePc];
                        if (LUAU_INSN_OP(captureInstruction) != LOP_CAPTURE)
                            break;

                        const int captureType = LUAU_INSN_A(captureInstruction);
                        const int captureSource = LUAU_INSN_B(captureInstruction);
                        std::uint32_t capturedLocation = 0;
                        std::uint32_t capturedWriteNode = 0;
                        int capturedRegister = a;
                        if ((captureType == LCT_VAL || captureType == LCT_REF) && valid(captureSource))
                        {
                            capturedRegister = captureSource;
                            capturedLocation = regLoc(captureSource);
                            capturedWriteNode = exactRegisterWriteBefore(captureSource);
                            rememberAutonomousTerminalValue(
                                capturedLocation,
                                valueBefore(pending, captureSource)
                            );
                        }
                        else if (captureType == LCT_UPVAL)
                        {
                            capturedLocation = textLocation(
                                LocationKind::Upvalue,
                                upvalueKey(thread ? thread->ci : nullptr, captureSource)
                            );
                            capturedWriteNode = registerWriteVersion(capturedLocation);
                        }
                        if (capturedLocation == 0)
                            continue;

                        // GETUPVAL in the child addresses the child closure, not
                        // the parent's register/upvalue location. Seed that
                        // location with an immutable alias to the version that
                        // existed at capture time. Captures are intentionally
                        // not attached to the closure-identity node itself: a
                        // closure can carry unused upvalues, and retaining all
                        // of them would make unrelated writes survive merely
                        // because the closure was called. An executed GETUPVAL
                        // reaches this exact alias when the captured value
                        // actually contributes to an observable result.
                        const std::uint32_t childUpvalueLocation = textLocation(
                            LocationKind::Upvalue,
                            closureUpvalueKey(childClosure, captureIndex)
                        );
                        const std::uint32_t childUpvalueNode = recordRegisterWrite(
                            childUpvalueLocation,
                            capturedLocation,
                            capturedWriteNode,
                            nullptr,
                            captureOperation,
                            25,
                            true
                        );
                        rememberAutonomousNodeName(
                            childUpvalueNode,
                            frame.proto,
                            capturePc,
                            capturedRegister,
                            frame.serial
                        );
                    }
                }
            }
            break;
        }
        default:
            break;
        }

        // Instance userdata can also enter a register through less common VM
        // paths (script calls, varargs, table operations, or future opcodes).
        // Promote every exact Roblox Instance write even when that opcode did
        // not have a dedicated symbolic rule, matching native-global behavior.
        for (int destination : pending.usage.writes)
        {
            if (!valid(destination) || !frame.symbols[destination].empty() ||
                !isRobloxInstanceValue(postRaw(destination)))
                continue;

            const Symbol* sourceSymbol = nullptr;
            for (int sourceReg : pending.usage.reads)
            {
                if (valid(sourceReg) && !beforeSymbols[sourceReg].empty())
                {
                    sourceSymbol = &beforeSymbols[sourceReg];
                    break;
                }
            }

            const std::string locationLabel = "INSTANCE_RESULT@I" + std::to_string(instructions) +
                ":R" + std::to_string(destination);
            const std::uint32_t instanceLoc = textLocation(LocationKind::Operation, locationLabel);
            const std::string instancePath = sourceSymbol && !sourceSymbol->nativePath.empty()
                ? sourceSymbol->nativePath + ".<instance-result>"
                : locationLabel;
            Symbol instance = makeRoot("instance-load", postValue(destination), postId(destination),
                sourceSymbol ? sourceSymbol->suppressed : false, true, false,
                instanceLoc, regLoc(destination), instancePath, true);
            if (sourceSymbol)
                instance.valuePath = appendPath(appendPath(sourceSymbol->valuePath, instanceLoc), regLoc(destination));
            assign(destination, instance);
            recordSimple(destination, instanceLoc, instance.valuePath, 19, instanceLoc);
            semantic << (semantic.tellp() != std::streampos(0) ? " " : "")
                     << "ROBLOX_INSTANCE_LOAD -> R" << destination;
            semanticInteresting = semanticInteresting || !instance.suppressed;
        }

        // Cover less common opcodes and VM-side writes. Direct identity-preserving
        // copies are accepted only from declared source operands and must satisfy
        // purity/age. Other symbol-derived writes stay local and become impure.
        for (int destination : pending.usage.writes)
        {
            if (!valid(destination) || explicitlyAssigned.test(static_cast<std::size_t>(destination)))
                continue;
            const bool changed = destination >= static_cast<int>(pending.preIdentities.size()) ||
                destination >= static_cast<int>(postIdentities.size()) ||
                pending.preIdentities[destination] != postIdentities[destination];
            if (!changed)
                continue;

            int directSource = -1;
            for (int source : pending.usage.reads)
            {
                if (!valid(source) || beforeSymbol(source).empty())
                    continue;
                if (source < static_cast<int>(pending.preIdentities.size()) && destination < static_cast<int>(postIdentities.size()) &&
                    pending.preIdentities[source] == postIdentities[destination])
                {
                    directSource = source;
                    break;
                }
            }

            if (directSource >= 0)
            {
                std::string rejection;
                Symbol clone = directClone(beforeSymbol(directSource), regLoc(destination), true, &rejection);
                if (!clone.empty())
                {
                    assign(destination, clone);
                    ++transfersAccepted;
                }
                else
                {
                    clear(destination);
                    ++transfersRejected;
                }
                recordSimple(destination, regLoc(directSource), !clone.empty() ? clone.valuePath :
                    appendPath(appendPath(0, regLoc(directSource)), regLoc(destination)), 13);
            }
            else
            {
                std::vector<Symbol> inputs;
                for (int source : pending.usage.reads)
                    if (!beforeSymbol(source).empty()) inputs.push_back(beforeSymbol(source));
                if (!inputs.empty())
                {
                    const std::uint32_t operationLoc = textLocation(LocationKind::Operation,
                        std::string(opcodeName(opcode)) + "@I" + std::to_string(instructions));
                    Symbol derived = makeDerived(opcodeName(opcode), inputs, postValue(destination), postId(destination),
                        operationLoc, regLoc(destination));
                    assign(destination, derived);
                    for (int source : pending.usage.reads)
                        recordSimple(destination, regLoc(source), derived.valuePath, 14,
                            operationLoc, nullptr, true);
                    semanticInteresting = semanticInteresting || symbolUnsuppressed(derived);
                }
                else
                {
                    clear(destination);
                    const std::uint32_t unknownLoc = textLocation(LocationKind::Unknown,
                        std::string(opcodeName(opcode)) + "@I" + std::to_string(instructions));
                    recordSimple(destination, unknownLoc, appendPath(appendPath(0, unknownLoc), regLoc(destination)), 15);
                }
            }
        }

        if (config.autonomousBranchDepth > 0)
        {
            for (int destination : pending.usage.writes)
            {
                if (!valid(destination))
                    continue;
                const std::uint32_t nodeId = registerWriteVersion(regLoc(destination));
                if (nodeId == 0 || nodeId >= registerWriteNodes.size() ||
                    registerWriteNodes.get(nodeId).instruction != instructions)
                {
                    continue;
                }
                rememberAutonomousNodeName(
                    nodeId,
                    frame.proto,
                    pending.pc,
                    destination,
                    frame.serial
                );
                rememberAutonomousNodeValue(
                    nodeId, postValue(destination), postId(destination));
                attachAutonomousTableState(nodeId, postId(destination));
            }
        }

        if (config.symbolizeVariableCreation != 0)
        {
            std::ostringstream annotation;
            annotation << "VARIABLE_CREATION I" << instructions << ' ' << opcodeName(opcode)
                       << " lifetime=" << config.symbolizeVariableCreation;
            std::vector<OriginDiscovery> creationDiscoveries;
            int creationCount = 0;

            for (int destination : pending.usage.writes)
            {
                if (!valid(destination))
                    continue;
                const std::uint32_t currentWrite = registerWriteVersion(regLoc(destination));
                if (currentWrite == 0 ||
                    currentWrite == exactRegisterWriteBefore(destination))
                {
                    continue;
                }

                Symbol created = frame.symbols[destination];
                bool creationOnly = created.empty() || created.variableCreationOnly;
                std::vector<OriginDiscovery> discoveries;
                if (created.empty())
                {
                    discoveries = symbolizeArgumentOrigins(
                        trace,
                        frame,
                        depth,
                        creationCount + 1,
                        destination,
                        postId(destination),
                        frame.symbols
                    );
                    std::vector<Symbol> tableOrigins;
                    for (OriginDiscovery& discovery : discoveries)
                    {
                        if (discovery.symbolId == 0)
                            continue;
                        auto catalog = symbolCatalog.find(discovery.symbolId);
                        if (catalog == symbolCatalog.end())
                            continue;
                        tableOrigins.push_back(catalog->second);
                        discovery.attachedToArgument = true;
                    }

                    const std::string creationLabel = "VARIABLE_CREATION:" +
                        std::string(opcodeName(opcode)) + ":R" + std::to_string(destination) +
                        "@I" + std::to_string(instructions);
                    const std::uint32_t creationLocation = textLocation(
                        LocationKind::Operation,
                        creationLabel,
                        static_cast<std::uint32_t>(destination)
                    );
                    if (!tableOrigins.empty())
                    {
                        created = makeDerived(
                            "variable-creation:" + std::string(opcodeName(opcode)),
                            tableOrigins,
                            postValue(destination),
                            postId(destination),
                            creationLocation,
                            regLoc(destination),
                            true
                        );
                    }
                    else
                    {
                        const std::uint32_t originLocation = !discoveries.empty() &&
                                discoveries.front().originLocation != 0
                            ? discoveries.front().originLocation
                            : creationLocation;
                        created = makeRoot(
                            "variable-creation:" + std::string(opcodeName(opcode)),
                            postValue(destination),
                            postId(destination),
                            false,
                            false,
                            false,
                            originLocation,
                            regLoc(destination)
                        );
                    }
                }

                markVariableCreation(created, creationOnly);
                frame.symbols[destination] = created;
                catalogSymbol(created);
                ++creationCount;
                ++variableCreationSymbols;

                annotation << " R" << destination
                           << " type=" << typeName(postId(destination).type)
                           << " value=\"" << escapeText(postValue(destination), 300) << '"'
                           << " symbol=S" << created.id;
                if (!discoveries.empty())
                {
                    annotation << " origins=";
                    for (std::size_t index = 0; index < discoveries.size(); ++index)
                    {
                        if (index != 0)
                            annotation << ',';
                        annotation << discoveries[index].slotLabel;
                    }
                }
                creationDiscoveries.insert(
                    creationDiscoveries.end(),
                    std::make_move_iterator(discoveries.begin()),
                    std::make_move_iterator(discoveries.end())
                );
            }

            if (creationCount != 0)
            {
                semantic << (semantic.tellp() != std::streampos(0) ? " " : "")
                         << "VARIABLE_CREATION_SYMBOLIZATION count=" << creationCount
                         << " lifetime=" << config.symbolizeVariableCreation;
                appendOriginDiscoveries(semantic, creationDiscoveries, supplementalDefinitionIds);
                fullSymbolizationAnnotations.push_back(annotation.str());
                semanticInteresting = true;
            }
        }

        std::vector<std::string> postValues;
        if (config.writeBacktrace)
        {
            postValues.resize(registerCount);
            for (int reg = 0; reg < registerCount; ++reg)
                postValues[reg] = confirmed && postStateAvailable ? valueAfter(thread, thread ? thread->ci : nullptr, reg) : valueBefore(pending, reg);
        }

        const bool outputReinforced = outputReinforcedNow();
        if (config.vregOutputReinforcement != 0)
        {
            if (outputReinforced)
                ++outputReinforcedInstructions;
            else
                ++outputNonReinforcedInstructions;
        }
        if (minimumOutputReferences == std::numeric_limits<std::uint64_t>::max())
            minimumOutputReferences = 0;

        if (!config.autonomousAnalysisOnly)
        {
            emitCompact(thread, trace, frame, depth, pending, beforeSymbols, supplementalDefinitionIds,
                semantic.str(), semanticInteresting, confirmed, outputReinforced, minimumOutputReferences);
            recordBacktrace(thread, trace, frame, depth, pending, postValues, transfers, calls, confirmed);
            if (outputReinforced)
            {
                recordFullDecompileInstruction(thread, frame, pending, confirmed, postStateAvailable,
                    std::move(fullSymbolizationAnnotations));
                recordSegmentedInstruction(trace, frame, depth, pending, confirmed);
            }
        }

        frame.identityScratch = std::move(pending.preIdentities);
        frame.valueScratch = std::move(pending.preValues);
        frame.usageScratch = std::move(pending.usage);
    }

    void finalizeDroppedFrames(lua_State* thread, ThreadTrace& trace, int depth)
    {
        while (static_cast<int>(trace.frames.size()) > depth + 1)
        {
            const int droppedDepth = static_cast<int>(trace.frames.size()) - 1;
            FrameTrace& frame = trace.frames.back();
            if (frame.pending.valid)
            {
                const int opcode = LUAU_INSN_OP(frame.pending.instruction);
                const bool normalReturn = opcode == LOP_RETURN;
                int nearestPendingDepth = -1;
                for (int candidate = droppedDepth - 1; candidate >= 0; --candidate)
                {
                    if (candidate < static_cast<int>(trace.frames.size()) &&
                        trace.frames[static_cast<std::size_t>(candidate)].pending.valid)
                    {
                        nearestPendingDepth = candidate;
                        break;
                    }
                }

                std::vector<VersionedWriteSource> outcomeSources;
                std::vector<std::uint32_t> outcomeWriteLocations;
                if (config.autonomousBranchDepth > 0 && nearestPendingDepth >= 0 &&
                    (!normalReturn ||
                        trace.frames[static_cast<std::size_t>(nearestPendingDepth)]
                            .pending.calleeIsCClosure))
                {
                    outcomeSources.reserve(
                        frame.pending.usage.reads.size() +
                        frame.pending.unwindOutcomeSources.size()
                    );
                    for (int reg : frame.pending.usage.reads)
                    {
                        if (!frame.proto || reg < 0 || reg >= frame.proto->maxstacksize)
                            continue;
                        const std::uint32_t location = registerLocation(
                            trace,
                            frame,
                            droppedDepth,
                            reg
                        );
                        outcomeSources.push_back({location, registerWriteVersion(location)});
                    }
                    outcomeSources.insert(
                        outcomeSources.end(),
                        frame.pending.unwindOutcomeSources.begin(),
                        frame.pending.unwindOutcomeSources.end()
                    );
                    for (int reg : frame.pending.usage.writes)
                    {
                        if (frame.proto && reg >= 0 && reg < frame.proto->maxstacksize)
                        {
                            outcomeWriteLocations.push_back(registerLocation(
                                trace,
                                frame,
                                droppedDepth,
                                reg
                            ));
                        }
                    }
                }

                const int outcomePc = frame.pending.pc;
                Proto* const outcomeProto = frame.proto;
                const std::uint32_t frameSerial = frame.serial;
                std::vector<ValueFingerprint> unavailablePost = frame.pending.preIdentities;
                finalizeInstruction(
                    thread,
                    trace,
                    droppedDepth,
                    frame,
                    unavailablePost,
                    normalReturn,
                    false
                );

                if (nearestPendingDepth >= 0 && !outcomeSources.empty())
                {
                    std::uint32_t outcomeNode = 0;
                    std::uint32_t destination = 0;
                    for (std::uint32_t writeLocation : outcomeWriteLocations)
                    {
                        const std::uint32_t candidate = registerWriteVersion(writeLocation);
                        if (candidate != 0 && candidate < registerWriteNodes.size() &&
                            registerWriteNodes.get(candidate).instruction == instructions)
                        {
                            destination = writeLocation;
                            outcomeNode = candidate;
                            break;
                        }
                    }
                    if (outcomeNode == 0)
                    {
                        destination = textLocation(
                            LocationKind::Operation,
                            "CALLBACK_OUTCOME@T" + std::to_string(trace.id) +
                                ":F" + std::to_string(frameSerial) +
                                ":I" + std::to_string(instructions)
                        );
                        const std::uint32_t operation = textLocation(
                            LocationKind::Operation,
                            std::string(normalReturn ? "CALLBACK_RETURN" : opcodeName(opcode)) +
                                "@I" + std::to_string(instructions)
                        );
                        for (std::size_t index = 0; index < outcomeSources.size(); ++index)
                        {
                            const VersionedWriteSource& source = outcomeSources[index];
                            outcomeNode = recordRegisterWrite(
                                destination,
                                source.location,
                                source.writeNode,
                                nullptr,
                                operation,
                                27,
                                index == 0
                            );
                        }
                    }
                    if (outcomeNode != 0 && outcomeNode < registerWriteNodes.size())
                    {
                        RegisterWriteNode node = registerWriteNodes.get(outcomeNode);
                        if (outcomeProto && outcomeProto->bytecodeid >= 0 && outcomePc >= 0 &&
                            node.functionIndex == std::numeric_limits<std::uint32_t>::max())
                        {
                            node.functionIndex = static_cast<std::uint32_t>(outcomeProto->bytecodeid);
                            node.programCounter = static_cast<std::uint32_t>(outcomePc);
                            registerWriteNodes.set(outcomeNode, node);
                        }
                        trace.frames[static_cast<std::size_t>(nearestPendingDepth)]
                            .pending.unwindOutcomeSources.push_back({destination, outcomeNode});
                    }
                }
            }
            releaseVmFrameRegisterIndexes(frame);
            trace.frames.pop_back();
        }
    }

    void processStep(lua_State* thread, lua_Debug* debug)
    {
        if (!active || !thread || !thread->ci || !thread->base_ci)
            return;

        const int depth = static_cast<int>(thread->ci - thread->base_ci);
        Proto* proto = frameProto(thread->ci);
        if (depth < 0 || !proto || !proto->code)
            return;

        ThreadTrace& trace = threadTrace(thread);
        if (config.autonomousBranchDepth > 0 &&
            autonomousEntryFunctionIndex ==
                std::numeric_limits<std::uint32_t>::max() &&
            proto->bytecodeid >= 0)
        {
            autonomousEntryFunctionIndex =
                static_cast<std::uint32_t>(proto->bytecodeid);
        }
        finalizeDroppedFrames(thread, trace, depth);
        if (trace.frames.size() < static_cast<std::size_t>(depth + 1))
            trace.frames.resize(depth + 1);

        FrameTrace& frame = trace.frames[depth];
        if (frame.proto != proto || frame.serial == 0)
        {
            releaseVmFrameRegisterIndexes(frame);
            frame = {};
            frame.proto = proto;
            frame.serial = nextFrameSerial++;
            frame.symbols.resize(proto->maxstacksize);
        }
        else if (frame.symbols.size() != static_cast<std::size_t>(proto->maxstacksize))
            frame.symbols.resize(static_cast<std::size_t>(proto->maxstacksize));

        const int savedPc = thread->ci->savedpc ? static_cast<int>(thread->ci->savedpc - proto->code) : 0;
        const int currentPc = std::clamp(savedPc - 1, 0, std::max(0, proto->sizecode - 1));
        const int currentLine = debug ? debug->currentline : -1;
        std::string currentSource;
        if (!config.autonomousAnalysisOnly)
            currentSource = proto->source ? stringFromTString(proto->source) : protoName(proto);
        std::vector<ValueFingerprint> current = std::move(frame.identityScratch);
        snapshotFingerprints(current, thread, thread->ci);
        ++stepCallbacks;

        if (!frame.parametersSeeded)
            seedParameters(thread, trace, depth, frame, current, currentPc);
        if (frame.pending.valid)
            finalizeInstruction(thread, trace, depth, frame, current, true, true, currentPc);
        preparePending(
            thread,
            trace,
            depth,
            frame,
            currentPc,
            currentLine,
            currentSource,
            std::move(current)
        );
    }
};

LuauSymbolizer::LuauSymbolizer(SymbolizerConfig config)
    : impl_(std::make_unique<Impl>(std::move(config)))
{
}

LuauSymbolizer::~LuauSymbolizer() = default;

void LuauSymbolizer::captureNativeEnvironment(lua_State* state)
{
    impl_->captureNativeEnvironment(state);
}

bool LuauSymbolizer::start(lua_State* thread, std::string_view chunkName, std::string_view compiledBytecode, std::string& error)
{
    try
    {
        impl_->threads.clear();
        impl_->tableSlots.clear();
        impl_->globalSlots.clear();
        impl_->upvalueSlots.clear();
        impl_->nextThreadId = 1;
        impl_->nextFrameSerial = 1;
        impl_->nextSymbolId = 1;
        impl_->nextOutputLifetime = 1;
        impl_->stepCallbacks = 0;
        impl_->instructions = 0;
        impl_->events = 0;
        impl_->accessesLogged = 0;
        impl_->transfersAccepted = 0;
        impl_->transfersRejected = 0;
        impl_->localsInvalidated = 0;
        impl_->originTableSymbols = 0;
        impl_->pairSymbolsCreated = 0;
        impl_->vregSymbolsExpired = 0;
        impl_->tableVregSymbolsExpired = 0;
        impl_->vregReinforcements = 0;
        impl_->tableVregReinforcements = 0;
        impl_->outputReinforcedInstructions = 0;
        impl_->outputNonReinforcedInstructions = 0;
        impl_->concatSymbolizationEvents = 0;
        impl_->mathSymbolizationEvents = 0;
        impl_->variableCreationSymbols = 0;
        impl_->variableCreationSymbolsExpired = 0;
        impl_->runtimeValueObservationsDeduplicated = 0;
        impl_->runtimeValueObservationsCapped = 0;
        impl_->symbolCatalog.clear();
        impl_->emittedSymbolDefinitions.clear();
        impl_->wasTruncated = false;
        impl_->callbackFailed = false;
        impl_->callbackFailure.clear();
        impl_->outputBuffer.clear();
        impl_->strings.assign(1, std::string{});
        impl_->stringIds.clear();
        impl_->locations.assign(1, LocationKey{});
        impl_->locationIds.clear();
        impl_->paths.assign(1, PathNode{});
        impl_->histories.assign(1, HistoryNode{});
        impl_->destinationHistories.clear();
        impl_->destinationHistorySources.clear();
        impl_->registerWriteNodes.clear();
        impl_->registerWriteSources.clear();
        impl_->tableLoadSnapshots.clear();
        impl_->vmNodeValueIdentities.clear();
        impl_->vmTableAccesses.clear();
        impl_->vmBranches.clear();
        impl_->vmReturns.clear();
        impl_->vmReturnSources.clear();
        impl_->vmClosureCaptures.clear();
        impl_->vmCapturedTableSlots.clear();
        impl_->vmNativeCalls.clear();
        impl_->vmNativeCallOperands.clear();
        impl_->vmNativeCallResults.clear();
        impl_->vmLatestTableSlotWrites.clear();
        impl_->vmRecordedLuaCallSites.clear();
        impl_->autonomousSpillController.reset();
        impl_->registerWriteNodes.push_back(RegisterWriteNode{});
        impl_->registerWriteSources.push_back(RegisterWriteSource{});
        impl_->tableLoadSnapshots.push_back(StoredTableLoadSnapshot{});
        impl_->vmNodeValueIdentities.push_back(ValueFingerprint{});
        impl_->currentRegisterWrite.clear();
        impl_->registerWriteCounts.clear();
        impl_->autonomousTableStates.clear();
        impl_->autonomousTerminalValues.clear();
        impl_->autonomousNamecalls.clear();
        impl_->autonomousTriggers.clear();
        impl_->autonomousExecutedFunctions.clear();
        impl_->autonomousLuaCallSites.clear();
        impl_->autonomousLuaCalls.clear();
        impl_->autonomousEntryFunctionIndex =
            std::numeric_limits<std::uint32_t>::max();
        impl_->autonomousClosureDefinitions.clear();
        impl_->autonomousStructuralLocations.clear();
        impl_->autonomousObservedBranches.clear();
        impl_->autonomousStructuralOperands.clear();
        impl_->backtraceInstructions.clear();
        impl_->backtraceRegisters.clear();
        impl_->backtraceTransfers.clear();
        impl_->backtraceCalls.clear();
        impl_->backtraceCallArguments.clear();
        impl_->reassemblyInstructions.clear();
        impl_->pureReassemblyInstructions.clear();
        impl_->segmentedInstructionKeys.clear();
        {
            std::lock_guard lock(impl_->segmentedDecompileMutex);
            impl_->fullDecompileInstructions.clear();
            impl_->fullDecompileSymbolizationAnnotations.clear();
            impl_->fullDecompileRegisterValues.clear();
            impl_->fullDecompileValueStrings.clear();
            impl_->fullDecompileValueStringIds.clear();
            impl_->fullDecompileRuntimeValueSiteCounts.clear();
            impl_->fullDecompileRuntimeValueEvidence.clear();
            impl_->segmentedInstructions.clear();
            impl_->segmentedCalls.clear();
            impl_->runtimeCallHints.clear();
        }
        {
            std::lock_guard lock(impl_->decompileSnapshotMutex);
            impl_->compiledBytecode.assign(compiledBytecode.data(), compiledBytecode.size());
            impl_->chunk = std::string(chunkName);
            impl_->finalStatus = 0;
            impl_->finalTimedOut = false;
            impl_->finalError.clear();
        }
        impl_->publishedInstructionCount.store(0, std::memory_order_release);
        impl_->publishedStatus.store(0, std::memory_order_release);
        impl_->publishFlags();
        impl_->nextOutputCommit = std::chrono::steady_clock::now() + std::chrono::seconds(5);

        if (impl_->config.writeTextTrace)
        {
            const std::filesystem::path path = impl_->config.outputPath;
            if (!impl_->initializeOutputFile(path))
            {
                error = "unable to create symbolization output: " + path.string();
                return false;
            }
        }

        impl_->active = true;
        ThreadTrace& trace = impl_->threadTrace(thread);
        if (impl_->config.autonomousAnalysisOnly)
        {
            lua_singlestep(thread, 1);
            return true;
        }
        std::ostringstream header;
        header << "Custom Luau symbolic execution trace\n"
               << "format_version: " << (impl_->config.includeFullContext ? 18 : 17) << '\n'
               << "luau_source_version: " << CUSTOM_LUAU_SOURCE_VERSION << '\n'
               << "chunk: \"" << escapeText(chunkName, 500) << "\"\n"
               << "mode: " << (impl_->config.includeFullContext ? "instrumented-" : "compact-")
               << (impl_->config.logAllInstructions ? "all-instructions" : "symbol-access-slice") << '\n'
               << "thread: T" << trace.id << '\n'
               << "require_pure_transfers: " << (impl_->config.requirePureTransfers ? "true" : "false") << '\n'
               << "pair_symbolize: " << (impl_->config.pairSymbolize ? "true" : "false") << '\n'
               << "vreg_time: " << impl_->config.vregTime << '\n'
               << "table_vreg_time: " << impl_->config.tableVregTime << '\n'
               << "vreg_learning: " << (impl_->config.vregLearning ? "true" : "false") << '\n'
               << "vreg_output_reinforcement: " << impl_->config.vregOutputReinforcement << '\n'
               << "symbolize_variable_creation: " << impl_->config.symbolizeVariableCreation << '\n'
               << "math_symbolization: " << (impl_->config.mathSymbolization ? "true" : "false") << '\n'
               << "native_environment_entries: " << impl_->nativeGlobals.size() << '\n'
               << "transfer_limit: " << impl_->config.transferLimit << '\n'
               << "invalidate_locals_after: " << impl_->config.invalidateLocalsAfter << '\n'
               << "backtrace: " << (impl_->config.writeBacktrace ? "control-flow.txt" : "disabled") << '\n'
               << "notes:\n"
               << "  - One event is emitted per executed instruction that accesses a live symbol.\n"
               << (impl_->config.includeFullContext
                   ? "  - Instrumented events include complete post-instruction frames, registers, raw stack, and recent instructions.\n"
                   : "  - Compact events omit full VM context; set --symbolize tuple field 3 to true to include it.\n")
               << "  - A register appears at most once in the read list and once in the write list for that execution.\n"
               << "  - Direct transfers require pure=true unless autonomous branch depth is positive.\n"
               << "  - Table slots use --symbolize field 7 for independent vreg expiry; zero leaves them persistent.\n"
               << (impl_->config.vregTime == 0
                   ? "  - Registers loaded from symbolized vreg/table slots remain symbolized until overwritten.\n"
                   : "  - Registers loaded from symbolized vreg/table slots expire using --symbolize tuple field 11.\n")
               << (impl_->config.vregLearning
                   ? "  - Repeated table-entry access and native-use register reads reinforce finite vreg ages by 1.1x.\n"
                   : "  - Vreg lifetime learning is disabled by --symbolize tuple field 8.\n")
               << (impl_->config.vregOutputReinforcement == 0
                   ? "  - Vreg output reinforcement filtering is disabled.\n"
                   : "  - Dynamic disassembly/decompilation accepts only vreg reads meeting --symbolize tuple field 9.\n")
               << "  - Function parameters are history-only except exact Roblox Instances, which retain Instance lineage in the callee.\n"
               << "  - Native calls automatically trace immutable argument write graphs to definitive origins.\n"
               << "  - Captured host-function identity restores native-call lineage when an obfuscator's table/register symbol has expired.\n"
               << "  - String CONCAT records operand registers and its concrete result, and promotes historical table origins to table vregs.\n"
               << (impl_->config.mathSymbolization
                   ? "  - Arithmetic instructions symbolize operand registers and promote historical table origins by field 16.\n"
                   : "  - Arithmetic-trigger symbolization is disabled by --symbolize tuple field 16.\n")
               << (impl_->config.symbolizeVariableCreation != 0
                   ? "  - Every recorded value creation is symbolized for the field-15 instruction lifetime.\n"
                   : "  - General value-creation symbolization is disabled by --symbolize tuple field 15.\n")
               << "  - Full live decompilation comments only direct symbolization triggers; it does not synthesize observed print calls.\n"
               << "  - Roblox Instance globals, __index results, __namecalls, explicit method calls, and every register receiving an Instance retain symbolic lineage.\n"
               << "  - Live trace, backtrace, reassembly, and pure-assembly files are closed and republished every five seconds.\n"
               << "  - Dynamic call results are counted from post-call state; surviving arguments are not returns.\n"
               << (impl_->config.pairSymbolize
                   ? "  - --symbolize tuple field 10 promotes unsymbolized companion operands.\n"
                   : "  - Companion operands remain unsymbolized unless --symbolize tuple field 10 is true.\n")
               << "  - Historical table loads discovered at native-call, CONCAT, math, or creation boundaries are promoted at their exact indices.\n"
               << "  - Multi-origin fields use origin_argN_count plus indexed origin_argN[M] entries.\n"
               << "  - Numeric FORNLOOP writes preserve exact old-index and step register versions.\n"
               << "  - Generic FORGLOOP outputs are captured from their post-instruction registers, not copied from the iterator function.\n"
               << "  - A derived symbol's original field is its concrete post-instruction destination value; provenance remains in its value path.\n"
               << "  - Runtime call-width facts are sparse observations; unobserved bytecode and paths remain authoritative in the static decompiler.\n"
               << "  - Backtrace paths and destination histories are stored as numeric node chains during execution.\n";
        impl_->appendOutput(header.str());
        impl_->commitOutputs(true);
        lua_singlestep(thread, 1);
        return true;
    }
    catch (const std::exception& exception)
    {
        error = exception.what();
        impl_->active = false;
        return false;
    }
}

void LuauSymbolizer::onStep(lua_State* thread, lua_Debug* debug) noexcept
{
    try
    {
        impl_->processStep(thread, debug);
        if (!impl_->config.autonomousAnalysisOnly)
            impl_->commitOutputs(false);
    }
    catch (const std::exception& exception)
    {
        impl_->callbackFailed = true;
        impl_->callbackFailure = exception.what();
        impl_->active = false;
        impl_->publishFlags();
        impl_->appendOutput("\nTRACE CALLBACK FAILURE: " + escapeText(exception.what()) + "\n");
        impl_->commitOutputs(true);
        if (thread) lua_singlestep(thread, 0);
    }
    catch (...)
    {
        impl_->callbackFailed = true;
        impl_->callbackFailure = "unknown exception";
        impl_->active = false;
        impl_->publishFlags();
        impl_->appendOutput("\nTRACE CALLBACK FAILURE: unknown exception\n");
        impl_->commitOutputs(true);
        if (thread) lua_singlestep(thread, 0);
    }
}

void LuauSymbolizer::onThread(lua_State* parent, lua_State* thread) noexcept
{
    try
    {
        if (!thread) return;
        if (impl_->config.autonomousAnalysisOnly)
        {
            if (parent)
            {
                impl_->threadTrace(thread);
                lua_singlestep(thread, 1);
            }
            else
                impl_->threads.erase(thread);
            return;
        }
        if (parent)
        {
            if (impl_->active)
            {
                ThreadTrace& trace = impl_->threadTrace(thread);
                ThreadTrace& parentTrace = impl_->threadTrace(parent);
                impl_->appendOutput("\n--- coroutine created: T" + std::to_string(trace.id) + " from T" + std::to_string(parentTrace.id) + " ---\n");
                lua_singlestep(thread, 1);
            }
        }
        else
        {
            auto iterator = impl_->threads.find(thread);
            if (iterator != impl_->threads.end())
                impl_->appendOutput("\n--- coroutine destroyed: T" + std::to_string(iterator->second.id) + " ---\n");
            impl_->threads.erase(thread);
        }
    }
    catch (...)
    {
    }
}

void LuauSymbolizer::finish(int status, std::string_view errorMessage, bool timedOut) noexcept
{
    try
    {
        // On normal completion the pending top-level RETURN executed successfully.
        // On an error, retain it as an unconfirmed terminal instruction so the hot
        // location is still visible without pretending its writes completed.
        for (auto& [thread, trace] : impl_->threads)
        {
            for (int depth = static_cast<int>(trace.frames.size()) - 1; depth >= 0; --depth)
            {
                FrameTrace& frame = trace.frames[depth];
                if (frame.pending.valid)
                    impl_->finalizeInstruction(thread, trace, depth, frame, frame.pending.preIdentities, status == LUA_OK, false);
            }
        }
        impl_->active = false;
        {
            std::lock_guard lock(impl_->decompileSnapshotMutex);
            impl_->finalStatus = status;
            impl_->finalTimedOut = timedOut;
            impl_->finalError.assign(errorMessage.data(), errorMessage.size());
        }
        impl_->publishedStatus.store(status, std::memory_order_release);
        impl_->publishFlags();

        if (impl_->config.autonomousAnalysisOnly)
            return;

        std::ostringstream summary;
        summary << "\n=== trace summary ===\n"
                << "status: " << status << '\n'
                << "step_callbacks: " << impl_->stepCallbacks << '\n'
                << "instructions_recorded: " << impl_->instructions << '\n'
                << "events_written: " << impl_->events << '\n'
                << "symbol_accesses_logged: " << impl_->accessesLogged << '\n'
                << "transfers_accepted: " << impl_->transfersAccepted << '\n'
                << "transfers_rejected: " << impl_->transfersRejected << '\n'
                << "locals_invalidated: " << impl_->localsInvalidated << '\n'
                << "origin_table_symbols: " << impl_->originTableSymbols << '\n'
                << "pair_symbols_created: " << impl_->pairSymbolsCreated << '\n'
                << "vreg_symbols_expired: " << impl_->vregSymbolsExpired << '\n'
                << "table_vreg_symbols_expired: " << impl_->tableVregSymbolsExpired << '\n'
                << "vreg_reinforcements: " << impl_->vregReinforcements << '\n'
                << "table_vreg_reinforcements: " << impl_->tableVregReinforcements << '\n'
                << "output_reinforced_instructions: " << impl_->outputReinforcedInstructions << '\n'
                << "output_non_reinforced_instructions: " << impl_->outputNonReinforcedInstructions << '\n'
                << "concat_symbolization_events: " << impl_->concatSymbolizationEvents << '\n'
                << "math_symbolization_events: " << impl_->mathSymbolizationEvents << '\n'
                << "variable_creation_symbols: " << impl_->variableCreationSymbols << '\n'
                << "variable_creation_symbols_expired: " << impl_->variableCreationSymbolsExpired << '\n'
                << "truncated: " << (impl_->wasTruncated ? "true" : "false") << '\n'
                << "timed_out: " << (timedOut ? "true" : "false") << '\n'
                << "callback_failed: " << (impl_->callbackFailed ? "true" : "false") << '\n';
        if (!errorMessage.empty())
            summary << "execution_error: \"" << escapeText(errorMessage, 1000) << "\"\n";
        if (impl_->callbackFailed)
            summary << "callback_error: \"" << escapeText(impl_->callbackFailure, 1000) << "\"\n";
        summary << "last_instructions:\n";
        for (const auto& [thread, trace] : impl_->threads)
        {
            summary << "  T" << trace.id << ":\n";
            for (const RecentInstruction& recent : trace.recentInstructions)
                summary << "    #" << recent.number << " D" << recent.depth
                        << " PC" << recent.pc << ' ' << opcodeText(recent.raw) << '\n';
            (void)thread;
        }
        impl_->appendOutput(summary.str());
        impl_->commitOutputs(true);
    }
    catch (...)
    {
    }
}

bool LuauSymbolizer::truncated() const noexcept { return impl_->wasTruncated; }
std::uint64_t LuauSymbolizer::instructionCount() const noexcept { return impl_->instructions; }
std::uint64_t LuauSymbolizer::eventCount() const noexcept { return impl_->events; }
const std::string& LuauSymbolizer::outputPath() const noexcept { return impl_->config.outputPath; }

std::vector<std::uint8_t> LuauSymbolizer::reassemblyContainer() const { return impl_->serializeReassembly(); }
std::vector<std::uint8_t> LuauSymbolizer::decompileSnapshotContainer() const { return impl_->serializeDecompileSnapshot(); }
RuntimeDecompileSnapshot LuauSymbolizer::decompileSnapshot() const { return impl_->makeRuntimeDecompileSnapshot(); }
RuntimeDecompileSnapshot LuauSymbolizer::takeDecompileSnapshot() { return impl_->takeRuntimeDecompileSnapshot(); }
SegmentedDecompileSnapshot LuauSymbolizer::segmentedDecompileSnapshot(
    std::size_t instructionCursor, std::size_t callCursor) const
{
    return impl_->makeSegmentedDecompileSnapshot(instructionCursor, callCursor);
}
AutonomousReconstructionResult LuauSymbolizer::autonomousReconstruction() const
{
    return impl_->makeAutonomousReconstruction();
}

LuaVmDevirtualizationResult LuauSymbolizer::devirtualize(LuaVmProfile profile) const
{
    return impl_->makeVmDevirtualization(profile);
}
