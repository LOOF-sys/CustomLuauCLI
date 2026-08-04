#include "LuauPureSymbolizer.hpp"

#include "LuauAssemblyFormatter.hpp"

#include "Luau/Bytecode.h"
#include "Luau/BytecodeUtils.h"
#include "lua.h"

// This mode deliberately reads only the current call frame and immutable
// prototype bytecode. It is pinned to the same private Luau ABI as the full
// symbolizer, but never reads or formats register values.
#include "lstate.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{
constexpr std::array<char, 8> kPureTraceMagic{'C', 'L', 'P', 'U', 'R', 'E', '1', '\0'};
constexpr std::uint32_t kPureTraceVersion = 1;
constexpr std::uint32_t kPureTraceEncoding = 2;
constexpr std::streamoff kFlagsOffset = 12;
constexpr std::streamoff kStatusOffset = 16;
constexpr std::streamoff kRecordCountOffset = 24;
constexpr std::streamoff kRecordBytesOffset = 40;
constexpr std::streamoff kHintCountOffset = 48;
constexpr std::streamoff kErrorLengthOffset = 64;
constexpr std::size_t kRecordBufferLimit = 1024u * 1024u;
constexpr std::uint32_t kExternalFunctionIndex = std::numeric_limits<std::uint32_t>::max();

constexpr std::uint8_t kSameFrame = 1u << 0;
constexpr std::uint8_t kSameFunction = 1u << 1;
constexpr std::uint8_t kSequentialPc = 1u << 2;
constexpr std::uint8_t kHasAuxiliary = 1u << 3;
constexpr std::uint8_t kHasStructure = 1u << 4;
constexpr std::uint8_t kKnownRecordFlags =
    kSameFrame | kSameFunction | kSequentialPc | kHasAuxiliary | kHasStructure;

constexpr std::uint32_t kStructureFrameEnter = 1u << 0;
constexpr std::uint32_t kStructureFrameResume = 1u << 1;
constexpr std::uint32_t kStructureFramesExited = 1u << 2;
constexpr std::uint32_t kStructureCall = 1u << 3;
constexpr std::uint32_t kStructureReturn = 1u << 4;
constexpr std::uint32_t kStructureLoopBackedge = 1u << 5;
constexpr std::uint32_t kStructureClosureDefinition = 1u << 6;
constexpr std::uint32_t kStructureTableDefinition = 1u << 7;
constexpr std::uint32_t kStructureLocalDefinition = 1u << 8;
constexpr std::uint32_t kStructureNumericFor = 1u << 9;
constexpr std::uint32_t kStructureGenericFor = 1u << 10;
constexpr std::uint32_t kStructureConditional = 1u << 11;
constexpr std::uint32_t kKnownStructureFlags =
    kStructureFrameEnter | kStructureFrameResume | kStructureFramesExited |
    kStructureCall | kStructureReturn | kStructureLoopBackedge |
    kStructureClosureDefinition | kStructureTableDefinition |
    kStructureLocalDefinition | kStructureNumericFor | kStructureGenericFor |
    kStructureConditional;

constexpr std::uint32_t kOptionDisassemble = 1u << 0;
constexpr std::uint32_t kOptionDecompile = 1u << 1;
constexpr std::uint32_t kOptionLlvm = 1u << 2;
constexpr std::uint32_t kTraceComplete = 1u << 3;
constexpr std::uint32_t kCallbackFailed = 1u << 4;
constexpr std::uint32_t kExecutionFailed = 1u << 5;
constexpr std::uint32_t kExecutionTimedOut = 1u << 6;

void writeU32(std::ostream& stream, std::uint32_t value)
{
    std::array<char, 4> bytes{};
    for (std::size_t index = 0; index < bytes.size(); ++index)
        bytes[index] = static_cast<char>((value >> (index * 8u)) & 0xffu);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

void writeI32(std::ostream& stream, std::int32_t value)
{
    writeU32(stream, static_cast<std::uint32_t>(value));
}

void writeU64(std::ostream& stream, std::uint64_t value)
{
    std::array<char, 8> bytes{};
    for (std::size_t index = 0; index < bytes.size(); ++index)
        bytes[index] = static_cast<char>((value >> (index * 8u)) & 0xffu);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

bool readU32(std::istream& stream, std::uint32_t& value)
{
    std::array<unsigned char, 4> bytes{};
    stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!stream)
        return false;
    value = 0;
    for (std::size_t index = 0; index < bytes.size(); ++index)
        value |= static_cast<std::uint32_t>(bytes[index]) << (index * 8u);
    return true;
}

bool readI32(std::istream& stream, std::int32_t& value)
{
    std::uint32_t encoded = 0;
    if (!readU32(stream, encoded))
        return false;
    value = static_cast<std::int32_t>(encoded);
    return true;
}

bool readU64(std::istream& stream, std::uint64_t& value)
{
    std::array<unsigned char, 8> bytes{};
    stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!stream)
        return false;
    value = 0;
    for (std::size_t index = 0; index < bytes.size(); ++index)
        value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8u);
    return true;
}

bool ensureParentDirectory(const std::filesystem::path& path, std::string& error)
{
    if (path.parent_path().empty())
        return true;

    std::error_code filesystemError;
    std::filesystem::create_directories(path.parent_path(), filesystemError);
    if (!filesystemError)
        return true;

    error = "unable to create pure-symbolizer output directory: " + filesystemError.message();
    return false;
}

Proto* frameProto(const CallInfo* frame)
{
    if (!frame || !frame->func || !ttisfunction(frame->func))
        return nullptr;

    Closure* closure = clvalue(frame->func);
    if (closure && !closure->isC && closure->l.p)
        return closure->l.p;
    return frame->p;
}

std::optional<std::ptrdiff_t> stackSlotIndex(
    const lua_State* thread,
    const TValue* slot,
    bool allowEnd = false
)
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

int activeFrameSlots(const lua_State* thread, const CallInfo* frame)
{
    if (!thread || !frame || !frame->base)
        return 0;

    const std::optional<std::ptrdiff_t> base = stackSlotIndex(thread, frame->base, false);
    const std::optional<std::ptrdiff_t> top = stackSlotIndex(thread, thread->top, true);
    if (!base || !top || *top < *base)
        return 0;

    const std::ptrdiff_t count = *top - *base;
    return count > std::numeric_limits<int>::max()
        ? std::numeric_limits<int>::max()
        : static_cast<int>(count);
}

void collectPrototypeTree(const Proto* proto, std::unordered_set<const Proto*>& output)
{
    if (!proto || !output.insert(proto).second)
        return;
    for (int index = 0; index < proto->sizep; ++index)
        collectPrototypeTree(proto->p[index], output);
}

std::uint32_t optionFlags(const PureSymbolizerConfig& config)
{
    std::uint32_t flags = 0;
    if (config.writeDisassembly) flags |= kOptionDisassemble;
    if (config.decompileFinalAssembly) flags |= kOptionDecompile;
    if (config.llvmEndOptimization) flags |= kOptionLlvm;
    return flags;
}

struct PureTraceHeader
{
    std::uint32_t flags = 0;
    std::int32_t status = 0;
    std::uint64_t recordCount = 0;
    std::uint64_t bytecodeSize = 0;
    std::uint64_t recordBytes = 0;
    std::uint64_t hintCount = 0;
    std::uint32_t luauVersionLength = 0;
    std::uint32_t chunkNameLength = 0;
    std::uint32_t errorLength = 0;
};

struct DecodedPureTrace
{
    PureTraceHeader header;
    std::string luauVersion;
    std::string chunkName;
    std::string executionError;
    std::vector<std::uint8_t> bytecode;
    std::vector<RuntimeCallHintRecord> callHints;
};

struct RecordStructure
{
    std::uint32_t flags = 0;
    std::uint32_t parentFrame = 0;
    std::uint32_t exitedFrameCount = 0;
    std::uint32_t loopTarget = 0;
};

std::string describeStructure(const RecordStructure& structure)
{
    std::vector<std::string> labels;
    if ((structure.flags & kStructureFrameEnter) != 0)
        labels.push_back("function-enter parent=F" + std::to_string(structure.parentFrame));
    if ((structure.flags & kStructureFrameResume) != 0)
        labels.emplace_back("function-resume");
    if ((structure.flags & kStructureFramesExited) != 0)
        labels.push_back("function-exit x" + std::to_string(structure.exitedFrameCount));
    if ((structure.flags & kStructureCall) != 0)
        labels.emplace_back("call");
    if ((structure.flags & kStructureReturn) != 0)
        labels.emplace_back("return");
    if ((structure.flags & kStructureLoopBackedge) != 0)
        labels.push_back("loop-backedge ->pc" + std::to_string(structure.loopTarget));
    if ((structure.flags & kStructureClosureDefinition) != 0)
        labels.emplace_back("function-definition");
    if ((structure.flags & kStructureTableDefinition) != 0)
        labels.emplace_back("table-definition");
    if ((structure.flags & kStructureLocalDefinition) != 0)
        labels.emplace_back("local-definition");
    if ((structure.flags & kStructureNumericFor) != 0)
        labels.emplace_back("numeric-for");
    if ((structure.flags & kStructureGenericFor) != 0)
        labels.emplace_back("generic-for");
    if ((structure.flags & kStructureConditional) != 0)
        labels.emplace_back("conditional");

    std::string result;
    for (std::size_t index = 0; index < labels.size(); ++index)
    {
        if (index != 0)
            result += ",";
        result += labels[index];
    }
    return result;
}

class BoundedRecordReader
{
public:
    BoundedRecordReader(std::istream& stream, std::uint64_t remaining)
        : stream_(stream)
        , remaining_(remaining)
    {
    }

    bool readByte(std::uint8_t& value)
    {
        if (remaining_ == 0)
            return false;
        char byte = 0;
        stream_.get(byte);
        if (!stream_)
            return false;
        value = static_cast<std::uint8_t>(static_cast<unsigned char>(byte));
        --remaining_;
        return true;
    }

    bool readU32Value(std::uint32_t& value)
    {
        if (remaining_ < 4)
            return false;
        if (!readU32(stream_, value))
            return false;
        remaining_ -= 4;
        return true;
    }

    bool readVarUint(std::uint32_t& value)
    {
        value = 0;
        for (unsigned shift = 0; shift < 35; shift += 7)
        {
            std::uint8_t byte = 0;
            if (!readByte(byte))
                return false;
            if (shift == 28 && (byte & 0xf0u) != 0)
                return false;
            value |= static_cast<std::uint32_t>(byte & 0x7fu) << shift;
            if ((byte & 0x80u) == 0)
                return true;
        }
        return false;
    }

    [[nodiscard]] std::uint64_t remaining() const noexcept
    {
        return remaining_;
    }

private:
    std::istream& stream_;
    std::uint64_t remaining_ = 0;
};
} // namespace

struct LuauPureSymbolizer::Impl
{
    struct PendingDynamicCall
    {
        bool active = false;
        std::uint32_t functionIndex = 0;
        std::uint32_t programCounter = 0;
        int baseRegister = 0;
        int preActiveSlots = 0;
        int registerCount = 0;
    };

    struct Frame
    {
        const CallInfo* callInfo = nullptr;
        Proto* proto = nullptr;
        std::uint32_t serial = 0;
        PendingDynamicCall dynamicCall;
    };

    struct Thread
    {
        std::vector<Frame> frames;
        lua_State* parent = nullptr;
    };

    struct CallHint
    {
        std::int32_t argumentCount = -1;
        std::int32_t returnCount = -1;
        std::uint64_t observations = 0;
        std::string resolvedCallee;
        bool calleeConflict = false;
    };

    explicit Impl(PureSymbolizerConfig configuration)
        : config(std::move(configuration))
    {
        recordBuffer.reserve(kRecordBufferLimit + 64);
    }

    PureSymbolizerConfig config;
    std::ofstream traceStream;
    std::vector<std::uint8_t> recordBuffer;
    std::unordered_map<lua_State*, Thread> threads;
    std::unordered_set<const Proto*> rootPrototypes;
    std::unordered_map<std::uint64_t, CallHint> callHints;
    std::unordered_map<const Closure*, std::string> nativeFunctions;
    std::uint32_t nextFrameSerial = 1;
    std::uint64_t instructions = 0;
    std::uint64_t recordBytes = 0;
    bool active = false;
    bool started = false;
    bool finished = false;
    bool callbackFailed = false;
    bool traceAvailable = false;
    bool disassemblyAvailable = false;
    bool hasPreviousRecord = false;
    std::uint32_t previousFrame = 0;
    std::uint32_t previousFunction = 0;
    std::uint32_t previousPc = 0;
    std::uint32_t previousRawInstruction = 0;
    std::string artifactError;

    void appendError(std::string text)
    {
        if (text.empty())
            return;
        if (!artifactError.empty())
            artifactError += "; ";
        artifactError += std::move(text);
    }

    void appendByte(std::uint8_t value)
    {
        recordBuffer.push_back(value);
        ++recordBytes;
    }

    void appendU32(std::uint32_t value)
    {
        for (unsigned shift = 0; shift < 32; shift += 8)
            appendByte(static_cast<std::uint8_t>((value >> shift) & 0xffu));
    }

    void appendVarUint(std::uint32_t value)
    {
        do
        {
            std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7fu);
            value >>= 7u;
            if (value != 0)
                byte |= 0x80u;
            appendByte(byte);
        }
        while (value != 0);
    }

    bool flushRecordBuffer()
    {
        if (recordBuffer.empty())
            return true;
        traceStream.write(
            reinterpret_cast<const char*>(recordBuffer.data()),
            static_cast<std::streamsize>(recordBuffer.size())
        );
        if (!traceStream)
        {
            appendError("failed while streaming the pure execution trace");
            callbackFailed = true;
            active = false;
            return false;
        }
        recordBuffer.clear();
        return true;
    }

    void mergeWidth(std::int32_t& current, std::int32_t observed)
    {
        if (observed < 0 || current == -2)
            return;
        if (current < 0)
            current = observed;
        else if (current != observed)
            current = -2;
    }

    void observeCall(
        std::uint32_t functionIndex,
        std::uint32_t programCounter,
        std::int32_t argumentCount,
        std::int32_t returnCount,
        std::string_view resolvedCallee
    )
    {
        if (functionIndex == kExternalFunctionIndex)
            return;
        const std::uint64_t key =
            (static_cast<std::uint64_t>(functionIndex) << 32u) | programCounter;
        CallHint& hint = callHints[key];
        mergeWidth(hint.argumentCount, argumentCount);
        mergeWidth(hint.returnCount, returnCount);
        if (!resolvedCallee.empty() && !hint.calleeConflict)
        {
            if (hint.resolvedCallee.empty())
                hint.resolvedCallee = resolvedCallee;
            else if (hint.resolvedCallee != resolvedCallee)
            {
                hint.resolvedCallee.clear();
                hint.calleeConflict = true;
            }
        }
        ++hint.observations;
    }

    void captureNativeTable(
        lua_State* state,
        int tableIndex,
        std::string_view prefix,
        std::unordered_set<const void*>& activeTables
    )
    {
        if (!state || lua_type(state, tableIndex) != LUA_TTABLE)
            return;

        const int absolute = lua_absindex(state, tableIndex);
        const void* tableIdentity = lua_topointer(state, absolute);
        if (!tableIdentity || !activeTables.insert(tableIdentity).second)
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
                    const std::string path = prefix.empty()
                        ? key
                        : std::string(prefix) + "." + key;
                    if (state->top > state->stack && ttisfunction(state->top - 1))
                    {
                        Closure* closure = clvalue(state->top - 1);
                        auto [iterator, inserted] = nativeFunctions.emplace(closure, path);
                        if (!inserted && (path.size() < iterator->second.size() ||
                            (path.size() == iterator->second.size() && path < iterator->second)))
                        {
                            iterator->second = path;
                        }
                    }
                    if (lua_type(state, -1) == LUA_TTABLE)
                        captureNativeTable(state, -1, path, activeTables);
                }
            }
            lua_pop(state, 1);
        }
        activeTables.erase(tableIdentity);
    }

    void captureNativeEnvironment(lua_State* state)
    {
        nativeFunctions.clear();
        if (!state)
            return;
        const int originalTop = lua_gettop(state);
        lua_pushvalue(state, LUA_GLOBALSINDEX);
        std::unordered_set<const void*> activeTables;
        captureNativeTable(state, -1, {}, activeTables);
        lua_settop(state, originalTop);
    }

    std::string_view nativeCallee(const CallInfo* frame, int baseRegister) const
    {
        if (!frame || !frame->base || baseRegister < 0)
            return {};
        const TValue* value = frame->base + baseRegister;
        if (!ttisfunction(value))
            return {};
        Closure* closure = clvalue(value);
        if (!closure || !closure->isC)
            return {};
        const auto found = nativeFunctions.find(closure);
        return found == nativeFunctions.end() ? std::string_view{} : found->second;
    }

    void observeDynamicReturn(const PendingDynamicCall& call, int postActiveSlots)
    {
        if (!call.active || call.functionIndex == kExternalFunctionIndex ||
            postActiveSlots == call.preActiveSlots)
            return;

        const int available = std::max(0, call.registerCount - call.baseRegister);
        const int count = std::clamp(postActiveSlots - call.baseRegister, 0, available);
        const std::uint64_t key =
            (static_cast<std::uint64_t>(call.functionIndex) << 32u) |
            call.programCounter;
        auto iterator = callHints.find(key);
        if (iterator != callHints.end())
            mergeWidth(iterator->second.returnCount, count);
    }

    bool appendInstruction(
        std::uint32_t frameSerial,
        std::uint32_t functionIndex,
        std::uint32_t pc,
        std::uint32_t rawInstruction,
        std::uint32_t auxiliary,
        bool hasAuxiliary,
        const RecordStructure& structure
    )
    {
        std::uint8_t control = hasAuxiliary ? kHasAuxiliary : 0;
        if (structure.flags != 0)
            control |= kHasStructure;
        if (hasPreviousRecord && frameSerial == previousFrame)
            control |= kSameFrame;
        if (hasPreviousRecord && functionIndex == previousFunction)
            control |= kSameFunction;

        if (hasPreviousRecord && frameSerial == previousFrame &&
            functionIndex == previousFunction)
        {
            const std::uint32_t expectedPc = previousPc + static_cast<std::uint32_t>(
                Luau::getOpLength(static_cast<LuauOpcode>(LUAU_INSN_OP(previousRawInstruction)))
            );
            if (pc == expectedPc)
                control |= kSequentialPc;
        }

        appendByte(control);
        if ((control & kSameFrame) == 0)
            appendVarUint(frameSerial);
        if ((control & kSameFunction) == 0)
            appendVarUint(functionIndex);
        if ((control & kSequentialPc) == 0)
            appendVarUint(pc);
        appendU32(rawInstruction);
        if (hasAuxiliary)
            appendU32(auxiliary);
        if ((control & kHasStructure) != 0)
        {
            appendVarUint(structure.flags);
            if ((structure.flags & kStructureFrameEnter) != 0)
                appendVarUint(structure.parentFrame);
            if ((structure.flags & kStructureFramesExited) != 0)
                appendVarUint(structure.exitedFrameCount);
            if ((structure.flags & kStructureLoopBackedge) != 0)
                appendVarUint(structure.loopTarget);
        }

        previousFrame = frameSerial;
        previousFunction = functionIndex;
        previousPc = pc;
        previousRawInstruction = rawInstruction;
        hasPreviousRecord = true;
        ++instructions;

        return recordBuffer.size() < kRecordBufferLimit || flushRecordBuffer();
    }

    void failCallback(lua_State* thread, std::string message) noexcept
    {
        callbackFailed = true;
        active = false;
        appendError(std::move(message));
        if (thread)
            lua_singlestep(thread, 0);
    }

    void processStep(lua_State* thread)
    {
        if (!active || !thread || !thread->ci || !thread->base_ci)
            return;

        const int depth = static_cast<int>(thread->ci - thread->base_ci);
        Proto* proto = frameProto(thread->ci);
        if (depth < 0 || !proto || !proto->code || proto->sizecode <= 0)
            return;

        if (rootPrototypes.empty())
            collectPrototypeTree(proto, rootPrototypes);

        Thread& trace = threads[thread];
        std::uint32_t exitedFrameCount = 0;
        if (trace.frames.size() > static_cast<std::size_t>(depth + 1))
        {
            exitedFrameCount = static_cast<std::uint32_t>(
                trace.frames.size() - static_cast<std::size_t>(depth + 1)
            );
            trace.frames.resize(static_cast<std::size_t>(depth + 1));
        }
        if (trace.frames.size() < static_cast<std::size_t>(depth + 1))
            trace.frames.resize(static_cast<std::size_t>(depth + 1));

        Frame& frame = trace.frames[static_cast<std::size_t>(depth)];
        bool frameEntered = false;
        if (frame.callInfo != thread->ci || frame.proto != proto || frame.serial == 0)
        {
            if (frame.serial != 0)
                ++exitedFrameCount;
            frame = {};
            frame.callInfo = thread->ci;
            frame.proto = proto;
            if (nextFrameSerial == 0)
                throw std::runtime_error("pure execution trace exhausted its 32-bit frame identifiers");
            frame.serial = nextFrameSerial++;
            frameEntered = true;
        }
        else if (frame.dynamicCall.active)
        {
            observeDynamicReturn(frame.dynamicCall, activeFrameSlots(thread, thread->ci));
            frame.dynamicCall = {};
        }

        const int savedPc = thread->ci->savedpc
            ? static_cast<int>(thread->ci->savedpc - proto->code)
            : 0;
        const int currentPc = std::clamp(savedPc - 1, 0, proto->sizecode - 1);
        const std::uint32_t rawInstruction = proto->code[currentPc];
        const int opLength = Luau::getOpLength(
            static_cast<LuauOpcode>(LUAU_INSN_OP(rawInstruction))
        );
        const bool hasAuxiliary = opLength > 1 && currentPc + 1 < proto->sizecode;
        const std::uint32_t auxiliary = hasAuxiliary ? proto->code[currentPc + 1] : 0;
        const std::uint32_t functionIndex =
            rootPrototypes.count(proto) != 0 && proto->bytecodeid >= 0
            ? static_cast<std::uint32_t>(proto->bytecodeid)
            : kExternalFunctionIndex;

        if (hasPreviousRecord && frame.serial == previousFrame &&
            functionIndex == previousFunction &&
            (LUAU_INSN_OP(previousRawInstruction) == LOP_NAMECALL ||
             LUAU_INSN_OP(previousRawInstruction) == LOP_NAMECALLUDATA))
        {
            const int callPc = static_cast<int>(previousPc) + Luau::getOpLength(
                static_cast<LuauOpcode>(LUAU_INSN_OP(previousRawInstruction))
            );
            if (callPc >= 0 && callPc < currentPc && callPc < proto->sizecode)
            {
                const std::uint32_t callInstruction = proto->code[callPc];
                const int callOpcode = LUAU_INSN_OP(callInstruction);
                if (callOpcode == LOP_CALL || callOpcode == LOP_CALLFB)
                {
                    const int callLength = Luau::getOpLength(static_cast<LuauOpcode>(callOpcode));
                    const bool callHasAuxiliary = callLength > 1 && callPc + 1 < proto->sizecode;
                    const std::uint32_t callAuxiliary = callHasAuxiliary
                        ? proto->code[callPc + 1]
                        : 0;
                    RecordStructure callStructure;
                    callStructure.flags = kStructureCall;
                    if (!appendInstruction(
                            frame.serial,
                            functionIndex,
                            static_cast<std::uint32_t>(callPc),
                            callInstruction,
                            callAuxiliary,
                            callHasAuxiliary,
                            callStructure))
                    {
                        failCallback(thread, "pure execution trace output became unavailable");
                        return;
                    }

                    const int encodedArguments = LUAU_INSN_B(callInstruction);
                    const int encodedReturns = LUAU_INSN_C(callInstruction);
                    const int argumentCount = encodedArguments == 0
                        ? -1
                        : std::max(0, encodedArguments - 1);
                    const int returnCount = encodedReturns == 0
                        ? -1
                        : std::max(0, encodedReturns - 1);
                    observeCall(
                        functionIndex,
                        static_cast<std::uint32_t>(callPc),
                        argumentCount,
                        returnCount,
                        {}
                    );
                }
            }
        }

        RecordStructure structure;
        if (frameEntered)
        {
            structure.flags |= kStructureFrameEnter;
            if (depth > 0)
                structure.parentFrame = trace.frames[static_cast<std::size_t>(depth - 1)].serial;
            if (structure.parentFrame == 0 && trace.parent)
            {
                const auto parent = threads.find(trace.parent);
                if (parent != threads.end() && !parent->second.frames.empty())
                    structure.parentFrame = parent->second.frames.back().serial;
            }
        }
        else if (hasPreviousRecord && frame.serial != previousFrame)
        {
            structure.flags |= kStructureFrameResume;
        }
        if (exitedFrameCount != 0)
        {
            structure.flags |= kStructureFramesExited;
            structure.exitedFrameCount = exitedFrameCount;
        }

        const LuauOpcode structuralOpcode = static_cast<LuauOpcode>(LUAU_INSN_OP(rawInstruction));
        if (structuralOpcode == LOP_CALL || structuralOpcode == LOP_CALLFB)
            structure.flags |= kStructureCall;
        if (structuralOpcode == LOP_RETURN)
            structure.flags |= kStructureReturn;
        if (structuralOpcode == LOP_JUMPBACK)
        {
            structure.flags |= kStructureLoopBackedge;
            const std::int64_t target = static_cast<std::int64_t>(currentPc) + 1 +
                LUAU_INSN_D(rawInstruction);
            if (target >= 0 && target <= std::numeric_limits<std::uint32_t>::max())
                structure.loopTarget = static_cast<std::uint32_t>(target);
        }
        if (structuralOpcode == LOP_NEWCLOSURE || structuralOpcode == LOP_DUPCLOSURE)
            structure.flags |= kStructureClosureDefinition;
        if (structuralOpcode == LOP_NEWTABLE || structuralOpcode == LOP_DUPTABLE)
            structure.flags |= kStructureTableDefinition;
        if (structuralOpcode == LOP_FORNPREP || structuralOpcode == LOP_FORNLOOP)
            structure.flags |= kStructureNumericFor;
        if (structuralOpcode == LOP_FORGPREP || structuralOpcode == LOP_FORGPREP_INEXT ||
            structuralOpcode == LOP_FORGPREP_NEXT || structuralOpcode == LOP_FORGLOOP)
        {
            structure.flags |= kStructureGenericFor;
        }
        if ((structuralOpcode >= LOP_JUMPIF && structuralOpcode <= LOP_JUMPIFNOTLT) ||
            (structuralOpcode >= LOP_JUMPXEQKNIL && structuralOpcode <= LOP_JUMPXEQKS) ||
            structuralOpcode == LOP_CMPPROTO)
        {
            structure.flags |= kStructureConditional;
        }
        const int sequentialPc = currentPc + opLength;
        for (int localIndex = 0; localIndex < proto->sizelocvars; ++localIndex)
        {
            if (proto->locvars[localIndex].startpc == sequentialPc)
            {
                structure.flags |= kStructureLocalDefinition;
                break;
            }
        }

        if (!appendInstruction(
                frame.serial,
                functionIndex,
                static_cast<std::uint32_t>(currentPc),
                rawInstruction,
                auxiliary,
                hasAuxiliary,
                structure))
        {
            failCallback(thread, "pure execution trace output became unavailable");
            return;
        }

        const int opcode = LUAU_INSN_OP(rawInstruction);
        if (opcode == LOP_CALL || opcode == LOP_CALLFB)
        {
            const int baseRegister = LUAU_INSN_A(rawInstruction);
            const int activeSlots = activeFrameSlots(thread, thread->ci);
            const int encodedArguments = LUAU_INSN_B(rawInstruction);
            const int encodedReturns = LUAU_INSN_C(rawInstruction);
            const int argumentCount = encodedArguments == 0
                ? std::max(0, activeSlots - baseRegister - 1)
                : encodedArguments - 1;
            const int returnCount = encodedReturns == 0 ? -1 : encodedReturns - 1;
            observeCall(
                functionIndex,
                static_cast<std::uint32_t>(currentPc),
                argumentCount,
                returnCount,
                baseRegister < proto->maxstacksize
                    ? nativeCallee(thread->ci, baseRegister)
                    : std::string_view{}
            );
            if (encodedReturns == 0)
            {
                frame.dynamicCall = {
                    true,
                    functionIndex,
                    static_cast<std::uint32_t>(currentPc),
                    baseRegister,
                    activeSlots,
                    static_cast<int>(proto->maxstacksize),
                };
            }
        }
    }

    bool writeInitialHeader(std::string_view chunkName, std::string_view compiledBytecode)
    {
        if (chunkName.size() > std::numeric_limits<std::uint32_t>::max() ||
            std::string_view(CUSTOM_LUAU_SOURCE_VERSION).size() >
                std::numeric_limits<std::uint32_t>::max())
        {
            appendError("pure trace metadata exceeds the container format limits");
            return false;
        }

        traceStream.write(kPureTraceMagic.data(), static_cast<std::streamsize>(kPureTraceMagic.size()));
        writeU32(traceStream, kPureTraceVersion);
        writeU32(traceStream, optionFlags(config));
        writeI32(traceStream, 0);
        writeU32(traceStream, kPureTraceEncoding);
        writeU64(traceStream, 0); // record count
        writeU64(traceStream, compiledBytecode.size());
        writeU64(traceStream, 0); // record bytes
        writeU64(traceStream, 0); // call hint count
        writeU32(traceStream, static_cast<std::uint32_t>(
            std::string_view(CUSTOM_LUAU_SOURCE_VERSION).size()
        ));
        writeU32(traceStream, static_cast<std::uint32_t>(chunkName.size()));
        writeU32(traceStream, 0); // execution error length
        writeU32(traceStream, 0); // reserved
        traceStream.write(
            CUSTOM_LUAU_SOURCE_VERSION,
            static_cast<std::streamsize>(std::string_view(CUSTOM_LUAU_SOURCE_VERSION).size())
        );
        traceStream.write(chunkName.data(), static_cast<std::streamsize>(chunkName.size()));
        traceStream.write(compiledBytecode.data(), static_cast<std::streamsize>(compiledBytecode.size()));
        if (!traceStream)
        {
            appendError("failed while writing the pure trace header");
            return false;
        }
        return true;
    }

    bool finalizeContainer(int status, std::string_view executionError, bool timedOut)
    {
        if (!flushRecordBuffer())
            return false;

        std::vector<std::pair<std::uint64_t, CallHint>> orderedHints(
            callHints.begin(),
            callHints.end()
        );
        std::sort(orderedHints.begin(), orderedHints.end(),
            [](const auto& left, const auto& right) { return left.first < right.first; });

        for (const auto& [key, hint] : orderedHints)
        {
            writeU32(traceStream, static_cast<std::uint32_t>(key >> 32u));
            writeU32(traceStream, static_cast<std::uint32_t>(key));
            writeI32(traceStream, hint.argumentCount < 0 ? -1 : hint.argumentCount);
            writeI32(traceStream, hint.returnCount < 0 ? -1 : hint.returnCount);
            writeU64(traceStream, hint.observations);
            const std::size_t calleeSize = std::min<std::size_t>(
                hint.resolvedCallee.size(),
                std::numeric_limits<std::uint32_t>::max()
            );
            writeU32(traceStream, static_cast<std::uint32_t>(calleeSize));
            traceStream.write(
                hint.resolvedCallee.data(),
                static_cast<std::streamsize>(calleeSize)
            );
        }

        const std::size_t errorSize = std::min<std::size_t>(
            executionError.size(),
            std::numeric_limits<std::uint32_t>::max()
        );
        traceStream.write(executionError.data(), static_cast<std::streamsize>(errorSize));
        if (!traceStream)
        {
            appendError("failed while finalizing the pure execution trace");
            return false;
        }

        std::uint32_t flags = optionFlags(config) | kTraceComplete;
        if (callbackFailed) flags |= kCallbackFailed;
        if (status != LUA_OK) flags |= kExecutionFailed;
        if (timedOut) flags |= kExecutionTimedOut;

        traceStream.seekp(kFlagsOffset);
        writeU32(traceStream, flags);
        traceStream.seekp(kStatusOffset);
        writeI32(traceStream, status);
        traceStream.seekp(kRecordCountOffset);
        writeU64(traceStream, instructions);
        traceStream.seekp(kRecordBytesOffset);
        writeU64(traceStream, recordBytes);
        traceStream.seekp(kHintCountOffset);
        writeU64(traceStream, orderedHints.size());
        traceStream.seekp(kErrorLengthOffset);
        writeU32(traceStream, static_cast<std::uint32_t>(errorSize));
        traceStream.flush();
        if (!traceStream)
        {
            appendError("failed while publishing pure trace metadata");
            return false;
        }
        traceStream.close();
        traceAvailable = true;
        return true;
    }

    bool readHeader(std::ifstream& stream, DecodedPureTrace& decoded, std::string& error) const
    {
        std::array<char, kPureTraceMagic.size()> magic{};
        stream.read(magic.data(), static_cast<std::streamsize>(magic.size()));
        if (!stream || magic != kPureTraceMagic)
        {
            error = "pure trace is not a CLPURE1 container";
            return false;
        }

        std::uint32_t version = 0;
        std::uint32_t encoding = 0;
        std::uint32_t reserved = 0;
        if (!readU32(stream, version) || !readU32(stream, decoded.header.flags) ||
            !readI32(stream, decoded.header.status) || !readU32(stream, encoding) ||
            !readU64(stream, decoded.header.recordCount) ||
            !readU64(stream, decoded.header.bytecodeSize) ||
            !readU64(stream, decoded.header.recordBytes) ||
            !readU64(stream, decoded.header.hintCount) ||
            !readU32(stream, decoded.header.luauVersionLength) ||
            !readU32(stream, decoded.header.chunkNameLength) ||
            !readU32(stream, decoded.header.errorLength) ||
            !readU32(stream, reserved))
        {
            error = "truncated CLPURE1 header";
            return false;
        }
        (void)reserved;
        if (version != kPureTraceVersion || encoding != kPureTraceEncoding)
        {
            error = "unsupported CLPURE1 version or record encoding";
            return false;
        }
        if ((decoded.header.flags & kTraceComplete) == 0)
        {
            error = "CLPURE1 trace was not finalized";
            return false;
        }
        if (decoded.header.bytecodeSize > std::numeric_limits<std::size_t>::max() ||
            decoded.header.recordCount > std::numeric_limits<std::size_t>::max() ||
            decoded.header.hintCount > std::numeric_limits<std::size_t>::max())
        {
            error = "CLPURE1 container is too large for this platform";
            return false;
        }

        decoded.luauVersion.resize(decoded.header.luauVersionLength);
        decoded.chunkName.resize(decoded.header.chunkNameLength);
        decoded.bytecode.resize(static_cast<std::size_t>(decoded.header.bytecodeSize));
        stream.read(decoded.luauVersion.data(), static_cast<std::streamsize>(decoded.luauVersion.size()));
        stream.read(decoded.chunkName.data(), static_cast<std::streamsize>(decoded.chunkName.size()));
        stream.read(
            reinterpret_cast<char*>(decoded.bytecode.data()),
            static_cast<std::streamsize>(decoded.bytecode.size())
        );
        if (!stream)
        {
            error = "truncated CLPURE1 metadata or Luau bytecode";
            return false;
        }
        return true;
    }

    template<typename Consumer>
    bool decodeContainer(DecodedPureTrace& decoded, Consumer&& consumer, std::string& error) const
    {
        std::ifstream stream(config.traceOutputPath, std::ios::binary);
        if (!stream)
        {
            error = "unable to open pure trace: " + config.traceOutputPath.string();
            return false;
        }
        if (!readHeader(stream, decoded, error))
            return false;

        BoundedRecordReader records(stream, decoded.header.recordBytes);
        bool hasPrevious = false;
        std::uint32_t previousFrameId = 0;
        std::uint32_t previousFunctionId = 0;
        std::uint32_t previousProgramCounter = 0;
        std::uint32_t previousInstruction = 0;

        for (std::uint64_t index = 0; index < decoded.header.recordCount; ++index)
        {
            std::uint8_t control = 0;
            if (!records.readByte(control) || (control & ~kKnownRecordFlags) != 0)
            {
                error = "invalid or truncated CLPURE1 instruction record";
                return false;
            }

            std::uint32_t frameId = previousFrameId;
            std::uint32_t functionId = previousFunctionId;
            std::uint32_t programCounter = previousProgramCounter;
            if ((control & kSameFrame) != 0)
            {
                if (!hasPrevious)
                {
                    error = "the first CLPURE1 record reuses a missing frame";
                    return false;
                }
            }
            else if (!records.readVarUint(frameId))
            {
                error = "truncated CLPURE1 frame identifier";
                return false;
            }

            if ((control & kSameFunction) != 0)
            {
                if (!hasPrevious)
                {
                    error = "the first CLPURE1 record reuses a missing function";
                    return false;
                }
            }
            else if (!records.readVarUint(functionId))
            {
                error = "truncated CLPURE1 function identifier";
                return false;
            }

            if ((control & kSequentialPc) != 0)
            {
                if (!hasPrevious || frameId != previousFrameId ||
                    functionId != previousFunctionId)
                {
                    error = "invalid sequential-PC marker in CLPURE1 record";
                    return false;
                }
                programCounter = previousProgramCounter + static_cast<std::uint32_t>(
                    Luau::getOpLength(
                        static_cast<LuauOpcode>(LUAU_INSN_OP(previousInstruction))
                    )
                );
            }
            else if (!records.readVarUint(programCounter))
            {
                error = "truncated CLPURE1 program counter";
                return false;
            }

            std::uint32_t rawInstruction = 0;
            std::uint32_t auxiliary = 0;
            if (!records.readU32Value(rawInstruction) ||
                ((control & kHasAuxiliary) != 0 && !records.readU32Value(auxiliary)))
            {
                error = "truncated CLPURE1 bytecode instruction";
                return false;
            }

            RecordStructure structure;
            if ((control & kHasStructure) != 0)
            {
                if (!records.readVarUint(structure.flags) || structure.flags == 0 ||
                    (structure.flags & ~kKnownStructureFlags) != 0)
                {
                    error = "invalid or truncated CLPURE1 structural marker";
                    return false;
                }
                if ((structure.flags & kStructureFrameEnter) != 0 &&
                    !records.readVarUint(structure.parentFrame))
                {
                    error = "truncated CLPURE1 frame-parent marker";
                    return false;
                }
                if ((structure.flags & kStructureFramesExited) != 0 &&
                    (!records.readVarUint(structure.exitedFrameCount) ||
                     structure.exitedFrameCount == 0))
                {
                    error = "invalid or truncated CLPURE1 frame-exit marker";
                    return false;
                }
                if ((structure.flags & kStructureLoopBackedge) != 0 &&
                    !records.readVarUint(structure.loopTarget))
                {
                    error = "truncated CLPURE1 loop-target marker";
                    return false;
                }
            }

            if (!consumer(
                    index,
                    frameId,
                    functionId,
                    programCounter,
                    rawInstruction,
                    auxiliary,
                    structure))
            {
                if (error.empty())
                    error = "failed while consuming CLPURE1 instruction records";
                return false;
            }

            previousFrameId = frameId;
            previousFunctionId = functionId;
            previousProgramCounter = programCounter;
            previousInstruction = rawInstruction;
            hasPrevious = true;
        }

        if (records.remaining() != 0)
        {
            error = "CLPURE1 record byte count does not match its instruction count";
            return false;
        }

        decoded.callHints.reserve(static_cast<std::size_t>(decoded.header.hintCount));
        for (std::uint64_t index = 0; index < decoded.header.hintCount; ++index)
        {
            RuntimeCallHintRecord hint;
            std::uint32_t functionIndex = 0;
            std::uint32_t programCounter = 0;
            if (!readU32(stream, functionIndex) || !readU32(stream, programCounter) ||
                !readI32(stream, hint.argumentCount) || !readI32(stream, hint.returnCount) ||
                !readU64(stream, hint.observations))
            {
                error = "truncated CLPURE1 runtime call hints";
                return false;
            }
            std::uint32_t calleeLength = 0;
            if (!readU32(stream, calleeLength))
            {
                error = "truncated CLPURE1 runtime call target";
                return false;
            }
            if (calleeLength > 1024u * 1024u)
            {
                error = "CLPURE1 runtime call target exceeds the format limit";
                return false;
            }
            hint.resolvedCallee.resize(calleeLength);
            stream.read(
                hint.resolvedCallee.data(),
                static_cast<std::streamsize>(hint.resolvedCallee.size())
            );
            if (!stream)
            {
                error = "truncated CLPURE1 runtime call target";
                return false;
            }
            hint.functionIndex = static_cast<std::int32_t>(functionIndex);
            hint.pc = static_cast<std::int32_t>(programCounter);
            decoded.callHints.push_back(hint);
        }

        decoded.executionError.resize(decoded.header.errorLength);
        stream.read(
            decoded.executionError.data(),
            static_cast<std::streamsize>(decoded.executionError.size())
        );
        if (!stream)
        {
            error = "truncated CLPURE1 execution error metadata";
            return false;
        }
        return true;
    }

    bool decodeBytecodeMetadata(DecodedPureTrace& decoded, std::string& error) const
    {
        std::ifstream stream(config.traceOutputPath, std::ios::binary);
        if (!stream)
        {
            error = "unable to open pure trace: " + config.traceOutputPath.string();
            return false;
        }
        if (!readHeader(stream, decoded, error))
            return false;
        if (decoded.header.recordBytes >
            static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()))
        {
            error = "CLPURE1 instruction payload is too large to seek";
            return false;
        }
        stream.seekg(static_cast<std::streamoff>(decoded.header.recordBytes), std::ios::cur);
        if (!stream)
        {
            error = "truncated CLPURE1 instruction payload";
            return false;
        }

        decoded.callHints.reserve(static_cast<std::size_t>(decoded.header.hintCount));
        for (std::uint64_t index = 0; index < decoded.header.hintCount; ++index)
        {
            RuntimeCallHintRecord hint;
            std::uint32_t functionIndex = 0;
            std::uint32_t programCounter = 0;
            if (!readU32(stream, functionIndex) || !readU32(stream, programCounter) ||
                !readI32(stream, hint.argumentCount) || !readI32(stream, hint.returnCount) ||
                !readU64(stream, hint.observations))
            {
                error = "truncated CLPURE1 runtime call hints";
                return false;
            }
            std::uint32_t calleeLength = 0;
            if (!readU32(stream, calleeLength) || calleeLength > 1024u * 1024u)
            {
                error = "invalid CLPURE1 runtime call target";
                return false;
            }
            hint.resolvedCallee.resize(calleeLength);
            stream.read(
                hint.resolvedCallee.data(),
                static_cast<std::streamsize>(hint.resolvedCallee.size())
            );
            if (!stream)
            {
                error = "truncated CLPURE1 runtime call target";
                return false;
            }
            hint.functionIndex = static_cast<std::int32_t>(functionIndex);
            hint.pc = static_cast<std::int32_t>(programCounter);
            decoded.callHints.push_back(std::move(hint));
        }

        decoded.executionError.resize(decoded.header.errorLength);
        stream.read(
            decoded.executionError.data(),
            static_cast<std::streamsize>(decoded.executionError.size())
        );
        if (!stream)
        {
            error = "truncated CLPURE1 execution error metadata";
            return false;
        }
        return true;
    }

    bool writeDisassembly()
    {
        std::string error;
        if (!ensureParentDirectory(config.disassemblyOutputPath, error))
        {
            appendError(std::move(error));
            return false;
        }

        static std::atomic<std::uint64_t> temporaryCounter{0};
        std::filesystem::path temporaryPath = config.disassemblyOutputPath;
        temporaryPath += ".tmp." + std::to_string(
            temporaryCounter.fetch_add(1, std::memory_order_relaxed)
        );
        std::ofstream output(temporaryPath, std::ios::binary | std::ios::trunc);
        if (!output)
        {
            appendError("unable to create pure disassembly output: " + temporaryPath.string());
            return false;
        }

        DecodedPureTrace decoded;
        const bool decodedOk = decodeContainer(
            decoded,
            [&](std::uint64_t sequence, std::uint32_t frameId,
                std::uint32_t functionId, std::uint32_t pc,
                std::uint32_t instruction, std::uint32_t auxiliary,
                const RecordStructure& structure) {
                output << sequence << '\t' << 'F' << frameId << '\t';
                if (functionId == kExternalFunctionIndex)
                    output << "Pexternal";
                else
                    output << 'P' << functionId;
                output << "\tpc" << pc;
                const std::string labels = describeStructure(structure);
                if (!labels.empty())
                    output << "\t[" << labels << ']';
                output << "\t" << formatLuauAssemblyInstruction(instruction, auxiliary) << '\n';
                return static_cast<bool>(output);
            },
            error
        );
        output.flush();
        output.close();
        if (!decodedOk || !output)
        {
            if (error.empty())
                error = "failed while writing pure disassembly output";
            appendError(std::move(error));
            std::error_code ignored;
            std::filesystem::remove(temporaryPath, ignored);
            return false;
        }

        std::error_code filesystemError;
        std::filesystem::remove(config.disassemblyOutputPath, filesystemError);
        filesystemError.clear();
        std::filesystem::rename(temporaryPath, config.disassemblyOutputPath, filesystemError);
        if (filesystemError)
        {
            appendError("unable to publish pure disassembly: " + filesystemError.message());
            std::error_code ignored;
            std::filesystem::remove(temporaryPath, ignored);
            return false;
        }
        disassemblyAvailable = true;
        return true;
    }
};

LuauPureSymbolizer::LuauPureSymbolizer(PureSymbolizerConfig config)
    : impl_(std::make_unique<Impl>(std::move(config)))
{
}

LuauPureSymbolizer::~LuauPureSymbolizer() = default;

void LuauPureSymbolizer::captureNativeEnvironment(lua_State* state)
{
    impl_->captureNativeEnvironment(state);
}

bool LuauPureSymbolizer::start(
    lua_State* thread,
    std::string_view chunkName,
    std::string_view compiledBytecode,
    std::string& error
)
{
    if (!thread)
    {
        error = "pure symbolization requires a Luau thread";
        return false;
    }

    Impl& impl = *impl_;
    if (impl.traceStream.is_open())
        impl.traceStream.close();
    impl.recordBuffer.clear();
    impl.threads.clear();
    impl.rootPrototypes.clear();
    impl.callHints.clear();
    impl.nextFrameSerial = 1;
    impl.instructions = 0;
    impl.recordBytes = 0;
    impl.active = false;
    impl.started = false;
    impl.finished = false;
    impl.callbackFailed = false;
    impl.traceAvailable = false;
    impl.disassemblyAvailable = false;
    impl.hasPreviousRecord = false;
    impl.artifactError.clear();

    if (!ensureParentDirectory(impl.config.traceOutputPath, error))
        return false;

    std::error_code ignored;
    std::filesystem::remove(impl.config.disassemblyOutputPath, ignored);
    impl.traceStream.open(impl.config.traceOutputPath, std::ios::binary | std::ios::trunc);
    if (!impl.traceStream)
    {
        error = "unable to create pure execution trace: " + impl.config.traceOutputPath.string();
        return false;
    }
    if (!impl.writeInitialHeader(chunkName, compiledBytecode))
    {
        error = impl.artifactError;
        impl.traceStream.close();
        return false;
    }

    impl.started = true;
    impl.active = true;
    lua_singlestep(thread, 1);
    return true;
}

void LuauPureSymbolizer::onStep(lua_State* thread, lua_Debug*) noexcept
{
    try
    {
        impl_->processStep(thread);
    }
    catch (const std::exception& exception)
    {
        impl_->failCallback(thread, exception.what());
    }
    catch (...)
    {
        impl_->failCallback(thread, "unknown pure-symbolizer callback failure");
    }
}

void LuauPureSymbolizer::onThread(lua_State* parent, lua_State* thread) noexcept
{
    try
    {
        if (!thread)
            return;
        if (parent)
        {
            impl_->threads[thread].parent = parent;
            if (impl_->active)
                lua_singlestep(thread, 1);
        }
        else
        {
            impl_->threads.erase(thread);
        }
    }
    catch (...)
    {
    }
}

void LuauPureSymbolizer::finish(
    int status,
    std::string_view errorMessage,
    bool timedOut
) noexcept
{
    Impl& impl = *impl_;
    if (!impl.started || impl.finished)
        return;
    impl.active = false;
    impl.finished = true;

    try
    {
        if (impl.finalizeContainer(status, errorMessage, timedOut) &&
            impl.config.writeDisassembly)
        {
            impl.writeDisassembly();
        }
    }
    catch (const std::exception& exception)
    {
        impl.appendError(exception.what());
        if (impl.traceStream.is_open())
            impl.traceStream.close();
    }
    catch (...)
    {
        impl.appendError("unknown failure while finalizing pure-symbolizer artifacts");
        if (impl.traceStream.is_open())
            impl.traceStream.close();
    }
}

RuntimeDecompileSnapshot LuauPureSymbolizer::takeDecompileSnapshot()
{
    RuntimeDecompileSnapshot snapshot;
    if (!impl_->traceAvailable)
    {
        impl_->appendError("the pure execution trace is unavailable for decompilation");
        return snapshot;
    }

    if (impl_->instructions <= std::numeric_limits<std::size_t>::max())
        snapshot.instructions.reserve(static_cast<std::size_t>(impl_->instructions));

    DecodedPureTrace decoded;
    std::string error;
    const bool ok = impl_->decodeContainer(
        decoded,
        [&](std::uint64_t, std::uint32_t frameId, std::uint32_t functionId,
            std::uint32_t programCounter, std::uint32_t, std::uint32_t,
            const RecordStructure&) {
            if (functionId != kExternalFunctionIndex)
            {
                snapshot.instructions.push_back(FullDecompileInstructionRecord{
                    frameId,
                    functionId,
                    programCounter,
                });
            }
            return true;
        },
        error
    );
    if (!ok)
    {
        impl_->appendError(std::move(error));
        return {};
    }

    snapshot.compiledBytecode = std::move(decoded.bytecode);
    snapshot.luauVersion = std::move(decoded.luauVersion);
    snapshot.chunkName = std::move(decoded.chunkName);
    snapshot.executionError = std::move(decoded.executionError);
    snapshot.flags = decoded.header.flags;
    snapshot.status = decoded.header.status;
    snapshot.totalExecutedInstructions = decoded.header.recordCount;
    snapshot.includeComments = false;
    snapshot.reconstructPrototypeScopes = false;
    snapshot.callHints = std::move(decoded.callHints);
    return snapshot;
}

RuntimeDecompileSnapshot LuauPureSymbolizer::takeBytecodeSnapshot()
{
    RuntimeDecompileSnapshot snapshot;
    if (!impl_->traceAvailable)
    {
        impl_->appendError("the pure execution trace is unavailable for bytecode replay");
        return snapshot;
    }

    DecodedPureTrace decoded;
    std::string error;
    if (!impl_->decodeBytecodeMetadata(decoded, error))
    {
        impl_->appendError(std::move(error));
        return {};
    }

    snapshot.compiledBytecode = std::move(decoded.bytecode);
    snapshot.luauVersion = std::move(decoded.luauVersion);
    snapshot.chunkName = std::move(decoded.chunkName);
    snapshot.executionError = std::move(decoded.executionError);
    snapshot.flags = decoded.header.flags;
    snapshot.status = decoded.header.status;
    snapshot.totalExecutedInstructions = decoded.header.recordCount;
    snapshot.includeComments = false;
    snapshot.reconstructPrototypeScopes = true;
    snapshot.callHints = std::move(decoded.callHints);
    return snapshot;
}

RuntimeDecompileSnapshot LuauPureSymbolizer::takeInstrumentedBytecodeSnapshot()
{
    RuntimeDecompileSnapshot snapshot;
    if (!impl_->traceAvailable)
    {
        impl_->appendError("the pure execution trace is unavailable for instrumented bytecode reconstruction");
        return snapshot;
    }

    std::unordered_set<std::uint64_t> uniqueLocations;
    DecodedPureTrace decoded;
    std::string error;
    const bool ok = impl_->decodeContainer(
        decoded,
        [&](std::uint64_t, std::uint32_t, std::uint32_t functionId,
            std::uint32_t programCounter, std::uint32_t, std::uint32_t,
            const RecordStructure&) {
            if (functionId != kExternalFunctionIndex)
            {
                uniqueLocations.insert(
                    (static_cast<std::uint64_t>(functionId) << 32u) | programCounter
                );
            }
            return true;
        },
        error
    );
    if (!ok)
    {
        impl_->appendError(std::move(error));
        return {};
    }

    snapshot.compiledBytecode = std::move(decoded.bytecode);
    snapshot.luauVersion = std::move(decoded.luauVersion);
    snapshot.chunkName = std::move(decoded.chunkName);
    snapshot.executionError = std::move(decoded.executionError);
    snapshot.flags = decoded.header.flags;
    snapshot.status = decoded.header.status;
    snapshot.totalExecutedInstructions = decoded.header.recordCount;
    snapshot.includeComments = false;
    snapshot.reconstructPrototypeScopes = true;
    snapshot.callHints = std::move(decoded.callHints);
    snapshot.executedBytecodeLocations.assign(uniqueLocations.begin(), uniqueLocations.end());
    std::sort(
        snapshot.executedBytecodeLocations.begin(),
        snapshot.executedBytecodeLocations.end()
    );
    return snapshot;
}

std::uint64_t LuauPureSymbolizer::instructionCount() const noexcept
{
    return impl_->instructions;
}

bool LuauPureSymbolizer::traceArtifactAvailable() const noexcept
{
    return impl_->traceAvailable;
}

bool LuauPureSymbolizer::disassemblyArtifactAvailable() const noexcept
{
    return impl_->disassemblyAvailable;
}

const std::string& LuauPureSymbolizer::artifactError() const noexcept
{
    return impl_->artifactError;
}

const std::filesystem::path& LuauPureSymbolizer::traceOutputPath() const noexcept
{
    return impl_->config.traceOutputPath;
}

const std::filesystem::path& LuauPureSymbolizer::disassemblyOutputPath() const noexcept
{
    return impl_->config.disassemblyOutputPath;
}
