#include "ReassemblyDecompiler.hpp"
#include "SpillableRecordList.hpp"
#include "LlvmLuauBytecodeOptimizer.hpp"
#include "LlvmLuauOptimizer.hpp"
#include "LuauAssemblyFormatter.hpp"

#include <Luau/Compiler.h>
#include <medal/decompiler.hpp>
#include <lua.h>
#include <lualib.h>
#include <Luau/Bytecode.h>
#include <Luau/BytecodeUtils.h>

#include <lstate.h>
#include <ltable.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace
{
std::string describeTValue(const TValue* value)
{
    if (!value)
        return "<null>";
    if (ttisnil(value))
        return "nil";
    if (ttisboolean(value))
        return bvalue(value) ? "true" : "false";
    if (ttisnumber(value))
        return std::to_string(nvalue(value));
    if (ttisinteger(value))
        return std::to_string(lvalue(value));
    if (ttisstring(value))
    {
        const TString* text = tsvalue(value);
        return '"' + std::string(getstr(text), text->len) + '"';
    }
    if (ttistable(value))
    {
        std::ostringstream stream;
        stream << "table@" << static_cast<const void*>(hvalue(value));
        return stream.str();
    }
    if (ttisfunction(value))
        return clvalue(value)->isC ? "C-function" : "Lua-function";
    return "type=" + std::to_string(value->tt);
}

struct TableKeyInspection
{
    double key = 0.0;
    std::uint64_t matches = 0;
    LuaTable* target = nullptr;
    int targetReference = LUA_NOREF;
    std::string lastValue;
};

bool numericKeyMatches(const TValue* value, double key)
{
    return value && ((ttisnumber(value) && nvalue(value) == key) ||
        (ttisinteger(value) && static_cast<double>(lvalue(value)) == key));
}

void inspectTableKeyStep(lua_State* state, lua_Debug*)
{
    if (!state || !state->ci || !state->ci->func || !ttisfunction(state->ci->func))
        return;
    Closure* closure = clvalue(state->ci->func);
    Proto* proto = closure && !closure->isC ? closure->l.p : nullptr;
    if (!proto || !state->ci->savedpc || !state->ci->base)
        return;
    const int pc = static_cast<int>(state->ci->savedpc - proto->code) - 1;
    if (pc < 0 || pc >= proto->sizecode)
        return;
    const std::uint32_t instruction = proto->code[pc];
    const LuauOpcode opcode = static_cast<LuauOpcode>(LUAU_INSN_OP(instruction));
    TableKeyInspection* inspection =
        static_cast<TableKeyInspection*>(lua_callbacks(state)->userdata);
    if (!inspection)
        return;
    if (inspection->target)
    {
        const TValue* current = luaH_getnum(inspection->target, static_cast<int>(inspection->key));
        const std::string currentValue = describeTValue(current);
        if (currentValue != inspection->lastValue)
        {
            std::cout << "table-key " << inspection->key << " mutated after F"
                      << proto->bytecodeid << " PC" << pc << " opcode="
                      << static_cast<unsigned>(opcode) << " from=" << inspection->lastValue
                      << " to=" << currentValue << '\n';
            inspection->lastValue = currentValue;
        }
    }
    if (opcode == LOP_SETLIST)
    {
        const int tableReg = LUAU_INSN_A(instruction);
        const int count = LUAU_INSN_C(instruction) - 1;
        const std::uint32_t start = pc + 1 < proto->sizecode ? proto->code[pc + 1] : 0;
        const std::uint32_t numericKey = static_cast<std::uint32_t>(inspection->key);
        if (tableReg < proto->maxstacksize && inspection->key == numericKey &&
            numericKey >= start && (count < 0 || numericKey < start + static_cast<std::uint32_t>(count)) &&
            ttistable(state->ci->base + tableReg))
        {
            const TValue* value = luaH_getnum(hvalue(state->ci->base + tableReg), numericKey);
            if (ttisnil(value))
                return;
            ++inspection->matches;
            std::cout << "table-key " << inspection->key << " F" << proto->bytecodeid
                      << " PC" << pc << " SETLIST table="
                      << describeTValue(state->ci->base + tableReg)
                      << " value=" << describeTValue(value) << '\n';
        }
        return;
    }
    if (opcode != LOP_GETTABLE && opcode != LOP_SETTABLE)
        return;
    const int a = LUAU_INSN_A(instruction);
    const int b = LUAU_INSN_B(instruction);
    const int c = LUAU_INSN_C(instruction);
    if (a >= proto->maxstacksize || b >= proto->maxstacksize || c >= proto->maxstacksize)
        return;
    if (!numericKeyMatches(state->ci->base + c, inspection->key))
        return;
    if (!inspection->target && ttistable(state->ci->base + b))
    {
        inspection->target = hvalue(state->ci->base + b);
        inspection->targetReference = lua_ref(state, b + 1);
        inspection->lastValue = describeTValue(
            luaH_getnum(inspection->target, static_cast<int>(inspection->key)));
    }
    ++inspection->matches;
    std::cout << "table-key " << inspection->key << " F" << proto->bytecodeid
              << " PC" << pc << ' '
              << (opcode == LOP_GETTABLE ? "GET" : "SET")
              << " table=" << describeTValue(state->ci->base + b)
              << " key=" << describeTValue(state->ci->base + c)
              << (opcode == LOP_GETTABLE ? " result=" : " value=")
              << describeTValue(state->ci->base + a) << '\n';
}

void inspectTableKeyThread(lua_State* parent, lua_State* thread)
{
    if (parent && thread)
        lua_singlestep(thread, 1);
}

class Bytes
{
public:
    void u8(std::uint8_t value) { data_.push_back(value); }

    template<typename T>
    void native(T value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        const auto* first = reinterpret_cast<const std::uint8_t*>(&value);
        data_.insert(data_.end(), first, first + sizeof(T));
    }

    void u32(std::uint32_t value)
    {
        for (unsigned shift = 0; shift < 32; shift += 8)
            u8(static_cast<std::uint8_t>(value >> shift));
    }

    void uleb(std::uint64_t value)
    {
        do
        {
            std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7fu);
            value >>= 7u;
            if (value != 0)
                byte |= 0x80u;
            u8(byte);
        }
        while (value != 0);
    }

    void append(std::string_view value)
    {
        data_.insert(data_.end(), value.begin(), value.end());
    }

    void append(const std::vector<std::uint8_t>& value)
    {
        data_.insert(data_.end(), value.begin(), value.end());
    }

    [[nodiscard]] std::vector<std::uint8_t> take() && { return std::move(data_); }

private:
    std::vector<std::uint8_t> data_;
};

std::uint32_t ad(std::uint8_t opcode, std::uint8_t a, std::int16_t d)
{
    return static_cast<std::uint32_t>(opcode) |
        (static_cast<std::uint32_t>(a) << 8u) |
        (static_cast<std::uint32_t>(std::bit_cast<std::uint16_t>(d)) << 16u);
}

std::uint32_t abc(std::uint8_t opcode, std::uint8_t a, std::uint8_t b, std::uint8_t c)
{
    return static_cast<std::uint32_t>(opcode) |
        (static_cast<std::uint32_t>(a) << 8u) |
        (static_cast<std::uint32_t>(b) << 16u) |
        (static_cast<std::uint32_t>(c) << 24u);
}

std::size_t countOccurrences(std::string_view text, std::string_view needle)
{
    std::size_t count = 0;
    std::size_t position = 0;
    while ((position = text.find(needle, position)) != std::string_view::npos)
    {
        ++count;
        position += needle.size();
    }
    return count;
}

int validateLargeExecutionStream(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        std::cerr << "unable to open full execution stream: " << path << '\n';
        return 90;
    }

    constexpr std::size_t targetLinesPerChunk = 25'000;
    std::string chunk = "local __frames = {}\n";
    chunk.reserve(16u * 1024u * 1024u);
    std::string line;
    std::size_t totalLines = 0;
    std::size_t chunkLines = 0;
    std::size_t chunks = 0;
    std::size_t blockDepth = 0;

    auto compileChunk = [&]() -> bool {
        if (chunkLines == 0)
            return true;
        const std::string compiled = Luau::compile(chunk);
        if (compiled.empty() || compiled.front() == '\0')
        {
            std::cerr << "full execution stream chunk " << (chunks + 1)
                      << " is not valid Luau near source line "
                      << (totalLines - chunkLines + 1) << ": "
                      << (compiled.size() > 1
                            ? compiled.substr(1)
                            : std::string{"no compiler diagnostic"})
                      << '\n';
            return false;
        }
        ++chunks;
        chunk.assign("local __frames = {}\n");
        chunkLines = 0;
        return true;
    };

    while (std::getline(input, line))
    {
        ++totalLines;
        ++chunkLines;
        chunk.append(line);
        chunk.push_back('\n');

        const std::size_t first = line.find_first_not_of(" \t");
        const std::string_view trimmed = first == std::string::npos
            ? std::string_view{}
            : std::string_view(line).substr(first);
        if (trimmed == "do" ||
            (trimmed.starts_with("for ") && trimmed.ends_with(" do")))
        {
            ++blockDepth;
        }
        else if (trimmed == "end")
        {
            if (blockDepth == 0)
            {
                std::cerr << "unexpected standalone end at full stream line "
                          << totalLines << '\n';
                return 91;
            }
            --blockDepth;
        }

        if (chunkLines >= targetLinesPerChunk && blockDepth == 0 && !compileChunk())
            return 92;
    }

    if (!input.eof())
    {
        std::cerr << "failed while reading full execution stream\n";
        return 93;
    }
    if (blockDepth != 0)
    {
        std::cerr << "full execution stream ended inside " << blockDepth
                  << " generated block(s)\n";
        return 94;
    }
    if (!compileChunk())
        return 95;

    std::cout << "validated " << totalLines << " full-stream lines in "
              << chunks << " independently compiled Luau chunks\n";
    return 0;
}

int validateBytecodeOptimization(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        return 30;
    const std::streampos end = input.tellg();
    if (end <= 0)
        return 31;
    std::vector<std::uint8_t> bytecode(static_cast<std::size_t>(end));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(bytecode.data()), static_cast<std::streamsize>(bytecode.size()));
    if (!input)
        return 32;

    const LlvmLuauBytecodeOptimizationResult optimized =
        optimizeLuauBytecodeWithLlvm(bytecode);
    if (!optimized.ok)
    {
        std::cerr << optimized.error << '\n';
        return 33;
    }
    std::cout << "optimized " << optimized.bytecodeStats.functionCount
              << " function(s), " << optimized.bytecodeStats.graphInstructionCount
              << " graph instruction(s), " << optimized.bytecode.size() << " byte(s)\n";
    return 0;
}

void repairMissingVarargPrologues(Proto* proto, std::size_t& repaired)
{
    if (!proto)
        return;
    if (proto->is_vararg && proto->sizecode > 0 &&
        LUAU_INSN_OP(proto->code[0]) == LOP_NOP)
    {
        proto->code[0] = static_cast<std::uint32_t>(LOP_PREPVARARGS) |
            (static_cast<std::uint32_t>(proto->numparams) << 8u);
        ++repaired;
    }
    for (int index = 0; index < proto->sizep; ++index)
        repairMissingVarargPrologues(proto->p[index], repaired);
}

std::vector<std::uint8_t> readPureTraceBytecode(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary);
    std::array<char, 8> magic{};
    input.read(magic.data(), static_cast<std::streamsize>(magic.size()));
    if (!input || std::string_view(magic.data(), 7) != "CLPURE1")
        return {};

    std::uint64_t bytecodeSize = 0;
    std::uint32_t luauVersionLength = 0;
    std::uint32_t chunkNameLength = 0;
    input.seekg(32);
    input.read(reinterpret_cast<char*>(&bytecodeSize), sizeof(bytecodeSize));
    input.seekg(56);
    input.read(reinterpret_cast<char*>(&luauVersionLength), sizeof(luauVersionLength));
    input.read(reinterpret_cast<char*>(&chunkNameLength), sizeof(chunkNameLength));
    if (!input || bytecodeSize == 0 || bytecodeSize > std::numeric_limits<std::size_t>::max())
        return {};

    input.seekg(72 + static_cast<std::streamoff>(luauVersionLength) +
        static_cast<std::streamoff>(chunkNameLength));
    std::vector<std::uint8_t> bytecode(static_cast<std::size_t>(bytecodeSize));
    input.read(reinterpret_cast<char*>(bytecode.data()), static_cast<std::streamsize>(bytecode.size()));
    return input ? bytecode : std::vector<std::uint8_t>{};
}

struct PureTraceLocation
{
    std::uint32_t function = 0;
    std::uint32_t pc = 0;
    std::uint32_t instruction = 0;
};

class PureTraceLocationCursor
{
public:
    bool open(const std::filesystem::path& path)
    {
        input_.open(path, std::ios::binary);
        std::array<char, 8> magic{};
        input_.read(magic.data(), static_cast<std::streamsize>(magic.size()));
        if (!input_ || std::string_view(magic.data(), 7) != "CLPURE1")
            return false;

        std::array<std::uint32_t, 4> prefix{};
        for (std::uint32_t& value : prefix)
            if (!readU32(value))
                return false;
        if (prefix[0] != 1 || prefix[3] != 2)
            return false;
        std::uint64_t bytecodeSize = 0;
        if (!readU64(recordCount_) || !readU64(bytecodeSize) || !readU64(recordBytes_))
            return false;
        std::uint64_t hintCount = 0;
        if (!readU64(hintCount))
            return false;
        std::array<std::uint32_t, 4> lengths{};
        for (std::uint32_t& value : lengths)
            if (!readU32(value))
                return false;
        (void)hintCount;
        input_.seekg(static_cast<std::streamoff>(lengths[0]) +
            static_cast<std::streamoff>(lengths[1]) +
            static_cast<std::streamoff>(bytecodeSize), std::ios::cur);
        return static_cast<bool>(input_);
    }

    bool next(PureTraceLocation& output)
    {
        if (index_ >= recordCount_)
            return false;
        std::uint8_t control = 0;
        if (!readByte(control) || (control & ~std::uint8_t{0x1f}) != 0)
            return false;

        std::uint32_t frame = previousFrame_;
        std::uint32_t function = previousFunction_;
        std::uint32_t pc = previousPc_;
        if ((control & 1u) == 0 && !readVarUint(frame))
            return false;
        if ((control & 2u) == 0 && !readVarUint(function))
            return false;
        if ((control & 4u) != 0)
        {
            if (!hasPrevious_)
                return false;
            pc = previousPc_ + static_cast<std::uint32_t>(Luau::getOpLength(
                static_cast<LuauOpcode>(LUAU_INSN_OP(previousInstruction_))));
        }
        else if (!readVarUint(pc))
            return false;

        std::uint32_t instruction = 0;
        if (!readU32(instruction))
            return false;
        if ((control & 8u) != 0)
        {
            std::uint32_t auxiliary = 0;
            if (!readU32(auxiliary))
                return false;
        }
        if ((control & 16u) != 0)
        {
            std::uint32_t structure = 0;
            std::uint32_t ignored = 0;
            if (!readVarUint(structure) ||
                ((structure & 1u) != 0 && !readVarUint(ignored)) ||
                ((structure & 4u) != 0 && !readVarUint(ignored)) ||
                ((structure & 32u) != 0 && !readVarUint(ignored)))
            {
                return false;
            }
        }

        output = {function, pc, instruction};
        previousFrame_ = frame;
        previousFunction_ = function;
        previousPc_ = pc;
        previousInstruction_ = instruction;
        hasPrevious_ = true;
        ++index_;
        return true;
    }

    [[nodiscard]] std::uint64_t index() const noexcept { return index_; }

private:
    bool readByte(std::uint8_t& value)
    {
        char byte = 0;
        input_.get(byte);
        if (!input_)
            return false;
        value = static_cast<std::uint8_t>(static_cast<unsigned char>(byte));
        return true;
    }

    bool readU32(std::uint32_t& value)
    {
        std::array<std::uint8_t, 4> bytes{};
        input_.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!input_)
            return false;
        value = 0;
        for (unsigned index = 0; index < bytes.size(); ++index)
            value |= static_cast<std::uint32_t>(bytes[index]) << (index * 8u);
        return true;
    }

    bool readU64(std::uint64_t& value)
    {
        std::array<std::uint8_t, 8> bytes{};
        input_.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!input_)
            return false;
        value = 0;
        for (unsigned index = 0; index < bytes.size(); ++index)
            value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8u);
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
            value |= static_cast<std::uint32_t>(byte & 0x7fu) << shift;
            if ((byte & 0x80u) == 0)
                return true;
        }
        return false;
    }

    std::ifstream input_;
    std::uint64_t recordCount_ = 0;
    std::uint64_t recordBytes_ = 0;
    std::uint64_t index_ = 0;
    std::uint32_t previousFrame_ = 0;
    std::uint32_t previousFunction_ = 0;
    std::uint32_t previousPc_ = 0;
    std::uint32_t previousInstruction_ = 0;
    bool hasPrevious_ = false;
};

struct TraceComparison
{
    PureTraceLocationCursor cursor;
    PureTraceLocation previousActual{};
    std::vector<std::pair<PureTraceLocation, PureTraceLocation>> recent;
    bool hasPreviousActual = false;
    bool mismatch = false;
};

void compareTraceStep(lua_State* state, lua_Debug*)
{
    TraceComparison* comparison = static_cast<TraceComparison*>(lua_callbacks(state)->userdata);
    if (!comparison || comparison->mismatch || !state->ci || !state->ci->func ||
        !ttisfunction(state->ci->func))
        return;
    const Closure* closure = clvalue(state->ci->func);
    const Proto* proto = closure && !closure->isC ? closure->l.p : nullptr;
    if (!proto || proto->bytecodeid < 0 || !state->ci->savedpc)
        return;
    const int pc = static_cast<int>(state->ci->savedpc - proto->code) - 1;
    if (pc < 0 || pc >= proto->sizecode)
        return;
    PureTraceLocation actual{
        static_cast<std::uint32_t>(proto->bytecodeid),
        static_cast<std::uint32_t>(pc),
        proto->code[pc],
    };
    PureTraceLocation expected;
    if (!comparison->cursor.next(expected))
    {
        comparison->mismatch = true;
        std::cerr << "trace comparison exhausted at survivor F" << actual.function
                  << " PC" << actual.pc << '\n';
        return;
    }

    auto sameLocation = [](const PureTraceLocation& left, const PureTraceLocation& right) {
        return left.function == right.function && left.pc == right.pc;
    };
    if (!sameLocation(expected, actual) && comparison->hasPreviousActual &&
        expected.function == comparison->previousActual.function &&
        LUAU_INSN_OP(expected.instruction) == LOP_CALL &&
        LUAU_INSN_OP(comparison->previousActual.instruction) == LOP_NAMECALL &&
        actual.function == expected.function && actual.pc > expected.pc)
    {
        comparison->cursor.next(expected);
    }
    if (!sameLocation(expected, actual))
    {
        comparison->mismatch = true;
        std::cerr << "first execution divergence after " << comparison->cursor.index()
                  << " primary trace record(s): expected F" << expected.function
                  << " PC" << expected.pc << ' '
                  << formatLuauAssemblyInstruction(expected.instruction, 0)
                  << ", survivor executed F" << actual.function << " PC" << actual.pc
                  << ' ' << formatLuauAssemblyInstruction(actual.instruction, 0) << '\n';
        if (comparison->hasPreviousActual)
            std::cerr << "previous survivor location was F" << comparison->previousActual.function
                      << " PC" << comparison->previousActual.pc << '\n';
        for (const auto& [recentExpected, recentActual] : comparison->recent)
            std::cerr << "  matched expected F" << recentExpected.function << " PC"
                      << recentExpected.pc << " / survivor F" << recentActual.function
                      << " PC" << recentActual.pc << '\n';
        lua_singlestep(state, 0);
        return;
    }
    comparison->recent.emplace_back(expected, actual);
    if (comparison->recent.size() > 20)
        comparison->recent.erase(comparison->recent.begin());
    comparison->previousActual = actual;
    comparison->hasPreviousActual = true;
}

void compareTraceThread(lua_State*, lua_State* thread)
{
    if (thread)
        lua_singlestep(thread, 1);
}

struct OptimizedLocationStream
{
    std::FILE* file = nullptr;
    bool compare = false;
    bool mismatch = false;
    std::uint64_t count = 0;
    std::uint64_t previous = std::numeric_limits<std::uint64_t>::max();
};

void optimizedLocationStep(lua_State* state, lua_Debug*)
{
    OptimizedLocationStream* stream =
        static_cast<OptimizedLocationStream*>(lua_callbacks(state)->userdata);
    if (!stream || stream->mismatch || !stream->file || !state->ci ||
        !state->ci->func || !ttisfunction(state->ci->func))
        return;
    const Closure* closure = clvalue(state->ci->func);
    const Proto* proto = closure && !closure->isC ? closure->l.p : nullptr;
    if (!proto || proto->bytecodeid < 0 || !state->ci->savedpc)
        return;
    const int pc = static_cast<int>(state->ci->savedpc - proto->code) - 1;
    if (pc < 0 || pc >= proto->sizecode)
        return;
    const std::uint64_t actual =
        (static_cast<std::uint64_t>(static_cast<std::uint32_t>(proto->bytecodeid)) << 32u) |
        static_cast<std::uint32_t>(pc);
    if (!stream->compare)
    {
        if (std::fwrite(&actual, sizeof(actual), 1, stream->file) != 1)
            stream->mismatch = true;
    }
    else
    {
        std::uint64_t expected = 0;
        if (std::fread(&expected, sizeof(expected), 1, stream->file) != 1 || expected != actual)
        {
            if (LUAU_INSN_OP(proto->code[pc]) == LOP_NOP &&
                std::fseek(stream->file, -static_cast<long>(sizeof(expected)), SEEK_CUR) == 0)
            {
                return;
            }
            if (static_cast<std::uint32_t>(expected >> 32u) !=
                static_cast<std::uint32_t>(actual >> 32u))
            {
                // A valid survivor may intentionally omit a Lua call whose
                // results and side effects do not reach an autonomous root.
                // Skip that original child-frame segment so the diagnostic can
                // continue looking for the first divergence in shared code.
                constexpr std::size_t maximumSkippedCallCallbacks = 1'000'000;
                std::size_t skipped = 0;
                while (expected != actual && skipped < maximumSkippedCallCallbacks &&
                    std::fread(&expected, sizeof(expected), 1, stream->file) == 1)
                {
                    ++skipped;
                }
                if (expected == actual)
                {
                    stream->previous = actual;
                    ++stream->count;
                    return;
                }
            }
            stream->mismatch = true;
            std::cerr << "first optimized-bytecode divergence after " << stream->count
                      << " callback(s): expected F" << static_cast<std::uint32_t>(expected >> 32u)
                      << " PC" << static_cast<std::uint32_t>(expected)
                      << ", survivor executed F" << proto->bytecodeid << " PC" << pc
                      << ' ' << formatLuauAssemblyInstruction(proto->code[pc], 0) << '\n';
            if (stream->previous != std::numeric_limits<std::uint64_t>::max())
                std::cerr << "previous shared location was F"
                          << static_cast<std::uint32_t>(stream->previous >> 32u)
                          << " PC" << static_cast<std::uint32_t>(stream->previous) << '\n';
            luaL_error(state, "optimized bytecode location mismatch");
            return;
        }
    }
    stream->previous = actual;
    ++stream->count;
}

void optimizedLocationThread(lua_State*, lua_State* thread)
{
    if (thread)
        lua_singlestep(thread, 1);
}

struct LocationSequenceInspection
{
    std::uint32_t function = 0;
    std::uint32_t pc = 0;
    int remaining = 0;
    bool started = false;
};

struct LocationRegisterInspection
{
    std::uint32_t function = 0;
    std::uint32_t pc = 0;
    int matches = 0;
};

struct ExecutionLimitInspection
{
    std::uint64_t limit = 0;
    std::uint64_t count = 0;
};

void limitExecutionStep(lua_State* state, lua_Debug*)
{
    ExecutionLimitInspection* inspection =
        static_cast<ExecutionLimitInspection*>(lua_callbacks(state)->userdata);
    if (!inspection || ++inspection->count < inspection->limit || !state->ci ||
        !state->ci->func || !ttisfunction(state->ci->func))
    {
        return;
    }
    const Closure* closure = clvalue(state->ci->func);
    const Proto* proto = closure && !closure->isC ? closure->l.p : nullptr;
    const int pc = proto && state->ci->savedpc
        ? static_cast<int>(state->ci->savedpc - proto->code) - 1
        : -1;
    std::cerr << "execution callback limit " << inspection->limit << " reached";
    if (proto)
    {
        std::cerr << " at F" << proto->bytecodeid << " PC" << pc;
        if (pc >= 0 && pc < proto->sizecode)
            std::cerr << ' ' << formatLuauAssemblyInstruction(proto->code[pc], 0);
    }
    std::cerr << '\n';
    if (proto && state->ci->base)
    {
        for (int reg = 0; reg < proto->maxstacksize; ++reg)
            std::cerr << "  R" << reg << '=' << describeTValue(state->ci->base + reg) << '\n';
    }
    luaL_error(state, "execution callback limit reached");
}

void inspectLocationRegistersStep(lua_State* state, lua_Debug*)
{
    LocationRegisterInspection* inspection =
        static_cast<LocationRegisterInspection*>(lua_callbacks(state)->userdata);
    if (!inspection || !state->ci || !state->ci->func || !ttisfunction(state->ci->func))
        return;
    const Closure* closure = clvalue(state->ci->func);
    const Proto* proto = closure && !closure->isC ? closure->l.p : nullptr;
    if (!proto || proto->bytecodeid < 0 || !state->ci->savedpc || !state->ci->base)
        return;
    const int pc = static_cast<int>(state->ci->savedpc - proto->code) - 1;
    if (static_cast<std::uint32_t>(proto->bytecodeid) != inspection->function ||
        pc < 0 || static_cast<std::uint32_t>(pc) != inspection->pc)
    {
        return;
    }

    std::cout << "registers F" << proto->bytecodeid << " PC" << pc
              << " match=" << (++inspection->matches) << ' '
              << formatLuauAssemblyInstruction(proto->code[pc], 0) << '\n';
    for (int reg = 0; reg < proto->maxstacksize; ++reg)
        std::cout << "  R" << reg << '=' << describeTValue(state->ci->base + reg) << '\n';
}

void inspectLocationSequenceStep(lua_State* state, lua_Debug*)
{
    LocationSequenceInspection* inspection =
        static_cast<LocationSequenceInspection*>(lua_callbacks(state)->userdata);
    if (!inspection || !state->ci || !state->ci->func || !ttisfunction(state->ci->func))
        return;
    const Closure* closure = clvalue(state->ci->func);
    const Proto* proto = closure && !closure->isC ? closure->l.p : nullptr;
    if (!proto || proto->bytecodeid < 0 || !state->ci->savedpc)
        return;
    const int pc = static_cast<int>(state->ci->savedpc - proto->code) - 1;
    if (pc < 0 || pc >= proto->sizecode)
        return;
    if (!inspection->started && static_cast<std::uint32_t>(proto->bytecodeid) == inspection->function &&
        static_cast<std::uint32_t>(pc) == inspection->pc)
    {
        inspection->started = true;
        inspection->remaining = 30;
    }
    if (!inspection->started || inspection->remaining <= 0)
        return;
    std::cout << "sequence F" << proto->bytecodeid << " PC" << pc << ' '
              << formatLuauAssemblyInstruction(proto->code[pc], 0) << '\n';
    for (int reg = 0; reg < proto->maxstacksize; ++reg)
        std::cout << "  R" << reg << '=' << describeTValue(state->ci->base + reg) << '\n';
    --inspection->remaining;
    if (inspection->remaining == 0)
        lua_singlestep(state, 0);
}

int inspectOptimizedTraceSequence(
    const std::filesystem::path& tracePath,
    std::uint32_t function,
    std::uint32_t pc
)
{
    std::vector<std::uint8_t> bytecode = readPureTraceBytecode(tracePath);
    if (bytecode.empty())
        return 75;
    LlvmLuauBytecodeOptimizationResult optimized = optimizeLuauBytecodeWithLlvm(bytecode);
    if (!optimized.ok)
        return 76;
    bytecode = std::move(optimized.bytecode);
    std::unique_ptr<lua_State, decltype(&lua_close)> state(luaL_newstate(), &lua_close);
    if (!state)
        return 77;
    LocationSequenceInspection inspection{function, pc};
    lua_callbacks(state.get())->userdata = &inspection;
    lua_callbacks(state.get())->debugstep = &inspectLocationSequenceStep;
    lua_callbacks(state.get())->userthread = &optimizedLocationThread;
    luaL_openlibs(state.get());
    luaL_sandbox(state.get());
    lua_State* thread = lua_newthread(state.get());
    luaL_sandboxthread(thread);
    if (luau_load(thread, "=optimized-sequence-inspection",
            reinterpret_cast<const char*>(bytecode.data()), bytecode.size(), 0) != LUA_OK)
        return 78;
    lua_singlestep(thread, 1);
    const int status = lua_resume(thread, nullptr, 0);
    return inspection.started && (status == LUA_OK || inspection.remaining == 0) ? 0 : 79;
}

int inspectBytecodeSequence(
    const std::filesystem::path& path,
    std::uint32_t function,
    std::uint32_t pc
)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        return 89;
    const std::streampos end = input.tellg();
    if (end <= 0)
        return 90;
    std::vector<std::uint8_t> bytecode(static_cast<std::size_t>(end));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(bytecode.data()),
        static_cast<std::streamsize>(bytecode.size()));
    if (!input)
        return 91;

    std::unique_ptr<lua_State, decltype(&lua_close)> state(luaL_newstate(), &lua_close);
    if (!state)
        return 92;
    LocationSequenceInspection inspection{function, pc};
    lua_callbacks(state.get())->userdata = &inspection;
    lua_callbacks(state.get())->debugstep = &inspectLocationSequenceStep;
    lua_callbacks(state.get())->userthread = &optimizedLocationThread;
    luaL_openlibs(state.get());
    luaL_sandbox(state.get());
    lua_State* thread = lua_newthread(state.get());
    luaL_sandboxthread(thread);
    if (luau_load(thread, "=bytecode-sequence-inspection",
            reinterpret_cast<const char*>(bytecode.data()), bytecode.size(), 0) != LUA_OK)
    {
        return 93;
    }
    lua_singlestep(thread, 1);
    const int status = lua_resume(thread, nullptr, 0);
    return inspection.started && (status == LUA_OK || inspection.remaining == 0) ? 0 : 94;
}

int inspectBytecodeLocation(
    const std::filesystem::path& path,
    std::uint32_t function,
    std::uint32_t pc,
    bool traceInput
)
{
    std::vector<std::uint8_t> bytecode;
    if (traceInput)
    {
        bytecode = readPureTraceBytecode(path);
        if (bytecode.empty())
            return 80;
        LlvmLuauBytecodeOptimizationResult optimized = optimizeLuauBytecodeWithLlvm(bytecode);
        if (!optimized.ok)
            return 81;
        bytecode = std::move(optimized.bytecode);
    }
    else
    {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input)
            return 82;
        const std::streampos end = input.tellg();
        if (end <= 0)
            return 83;
        bytecode.resize(static_cast<std::size_t>(end));
        input.seekg(0);
        input.read(reinterpret_cast<char*>(bytecode.data()),
            static_cast<std::streamsize>(bytecode.size()));
        if (!input)
            return 84;
    }

    std::unique_ptr<lua_State, decltype(&lua_close)> state(luaL_newstate(), &lua_close);
    if (!state)
        return 85;
    LocationRegisterInspection inspection{function, pc};
    lua_callbacks(state.get())->userdata = &inspection;
    lua_callbacks(state.get())->debugstep = &inspectLocationRegistersStep;
    lua_callbacks(state.get())->userthread = &optimizedLocationThread;
    luaL_openlibs(state.get());
    luaL_sandbox(state.get());
    lua_State* thread = lua_newthread(state.get());
    luaL_sandboxthread(thread);
    if (luau_load(thread, "=location-register-inspection",
            reinterpret_cast<const char*>(bytecode.data()), bytecode.size(), 0) != LUA_OK)
    {
        return 86;
    }
    lua_singlestep(thread, 1);
    const int status = lua_resume(thread, nullptr, 0);
    if (inspection.matches == 0)
        return 87;
    return status == LUA_OK ? 0 : 88;
}

int executeBytecodeWithCallbackLimit(
    const std::filesystem::path& path,
    std::uint64_t limit
)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        return 100;
    const std::streampos end = input.tellg();
    if (end <= 0)
        return 101;
    std::vector<std::uint8_t> bytecode(static_cast<std::size_t>(end));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(bytecode.data()),
        static_cast<std::streamsize>(bytecode.size()));
    if (!input)
        return 102;

    std::unique_ptr<lua_State, decltype(&lua_close)> state(luaL_newstate(), &lua_close);
    if (!state)
        return 103;
    ExecutionLimitInspection inspection{limit};
    lua_callbacks(state.get())->userdata = &inspection;
    lua_callbacks(state.get())->debugstep = &limitExecutionStep;
    lua_callbacks(state.get())->userthread = &optimizedLocationThread;
    luaL_openlibs(state.get());
    luaL_sandbox(state.get());
    lua_State* thread = lua_newthread(state.get());
    luaL_sandboxthread(thread);
    if (luau_load(thread, "=limited-bytecode-execution",
            reinterpret_cast<const char*>(bytecode.data()), bytecode.size(), 0) != LUA_OK)
    {
        return 104;
    }
    lua_singlestep(thread, 1);
    const int status = lua_resume(thread, nullptr, 0);
    std::cerr << "limited execution ended after " << inspection.count
              << " callback(s), status=" << status << '\n';
    return status == LUA_OK ? 0 : 105;
}

int runBytecodeWithLocationStream(
    std::span<const std::uint8_t> bytecode,
    OptimizedLocationStream& stream
)
{
    std::unique_ptr<lua_State, decltype(&lua_close)> state(luaL_newstate(), &lua_close);
    if (!state)
        return LUA_ERRMEM;
    lua_callbacks(state.get())->userdata = &stream;
    lua_callbacks(state.get())->debugstep = &optimizedLocationStep;
    lua_callbacks(state.get())->userthread = &optimizedLocationThread;
    luaL_openlibs(state.get());
    luaL_sandbox(state.get());
    lua_State* thread = lua_newthread(state.get());
    luaL_sandboxthread(thread);
    if (luau_load(thread, "=optimized-location-stream",
            reinterpret_cast<const char*>(bytecode.data()), bytecode.size(), 0) != LUA_OK)
        return LUA_ERRSYNTAX;
    lua_singlestep(thread, 1);
    return lua_resume(thread, nullptr, 0);
}

void collectPrototypes(Proto* proto, std::unordered_map<int, Proto*>& prototypes)
{
    if (!proto)
        return;
    prototypes[proto->bytecodeid] = proto;
    for (int index = 0; index < proto->sizep; ++index)
        collectPrototypes(proto->p[index], prototypes);
}

void collectPrototypes(
    const Proto* proto,
    std::unordered_map<int, const Proto*>& prototypes
)
{
    if (!proto)
        return;
    prototypes[proto->bytecodeid] = proto;
    for (int index = 0; index < proto->sizep; ++index)
        collectPrototypes(proto->p[index], prototypes);
}

int dumpBytecodeFunction(const std::filesystem::path& path, int bytecodeId, bool pureTrace)
{
    std::vector<std::uint8_t> bytecode;
    if (pureTrace)
    {
        bytecode = readPureTraceBytecode(path);
        LlvmLuauBytecodeOptimizationResult optimized = optimizeLuauBytecodeWithLlvm(bytecode);
        if (!optimized.ok)
        {
            std::cerr << optimized.error << '\n';
            return 54;
        }
        bytecode = std::move(optimized.bytecode);
    }
    else
    {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input)
            return 55;
        const std::streampos end = input.tellg();
        if (end <= 0)
            return 56;
        bytecode.resize(static_cast<std::size_t>(end));
        input.seekg(0);
        input.read(reinterpret_cast<char*>(bytecode.data()), static_cast<std::streamsize>(bytecode.size()));
        if (!input)
            return 57;
    }

    std::unique_ptr<lua_State, decltype(&lua_close)> state(luaL_newstate(), &lua_close);
    if (!state || luau_load(state.get(), "=bytecode-dump",
            reinterpret_cast<const char*>(bytecode.data()), bytecode.size(), 0) != LUA_OK)
        return 58;
    std::unordered_map<int, const Proto*> prototypes;
    collectPrototypes(clvalue(state.get()->top - 1)->l.p, prototypes);
    const auto found = prototypes.find(bytecodeId);
    if (found == prototypes.end())
        return 59;
    const Proto* proto = found->second;
    std::cout << "F" << bytecodeId << " size=" << proto->sizecode
              << " stack=" << static_cast<unsigned>(proto->maxstacksize)
              << " constants=" << proto->sizek
              << " children=" << proto->sizep
              << " locals=" << proto->sizelocvars << '\n';
    for (int pc = 0; pc < proto->sizecode;)
    {
        const std::uint32_t instruction = proto->code[pc];
        const LuauOpcode opcode = static_cast<LuauOpcode>(LUAU_INSN_OP(instruction));
        const int length = Luau::getOpLength(opcode);
        const std::uint32_t auxiliary = length > 1 && pc + 1 < proto->sizecode
            ? proto->code[pc + 1]
            : 0;
        std::cout << "PC" << pc << ' ' << formatLuauAssemblyInstruction(instruction, auxiliary) << '\n';
        pc += std::max(1, length);
    }
    return 0;
}

void restorePrototypeStructuralCompanions(
    Proto* survivor,
    const Proto* original,
    std::size_t& repaired
)
{
    if (!survivor || !original || survivor->sizecode != original->sizecode)
        return;

    if (survivor->is_vararg && survivor->sizecode > 0 &&
        LUAU_INSN_OP(survivor->code[0]) == LOP_NOP &&
        LUAU_INSN_OP(original->code[0]) == LOP_PREPVARARGS)
    {
        survivor->code[0] = original->code[0];
        ++repaired;
    }

    for (int pc = 0; pc < survivor->sizecode;)
    {
        const LuauOpcode survivorOpcode =
            static_cast<LuauOpcode>(LUAU_INSN_OP(survivor->code[pc]));
        const LuauOpcode originalOpcode =
            static_cast<LuauOpcode>(LUAU_INSN_OP(original->code[pc]));
        const int originalLength = Luau::getOpLength(originalOpcode);
        if ((survivorOpcode == LOP_NAMECALL || survivorOpcode == LOP_NAMECALLUDATA) &&
            survivorOpcode == originalOpcode)
        {
            const int callPc = pc + originalLength;
            if (callPc < survivor->sizecode)
            {
                const LuauOpcode originalCall =
                    static_cast<LuauOpcode>(LUAU_INSN_OP(original->code[callPc]));
                if ((originalCall == LOP_CALL || originalCall == LOP_CALLFB) &&
                    LUAU_INSN_OP(survivor->code[callPc]) == LOP_NOP)
                {
                    survivor->code[callPc] = original->code[callPc];
                    ++repaired;
                }
            }
        }
        pc += std::max(1, Luau::getOpLength(survivorOpcode));
    }

}

void restoreSelectedStructuralCompanions(
    Proto* survivorRoot,
    const Proto* originalRoot,
    std::size_t& repaired
)
{
    std::unordered_map<int, Proto*> survivors;
    std::unordered_map<int, const Proto*> originals;
    collectPrototypes(survivorRoot, survivors);
    collectPrototypes(originalRoot, originals);
    for (const auto& [bytecodeId, survivor] : survivors)
    {
        const auto original = originals.find(bytecodeId);
        if (original != originals.end())
            restorePrototypeStructuralCompanions(survivor, original->second, repaired);
    }
}

bool testRewritableConditional(LuauOpcode opcode)
{
    switch (opcode)
    {
    case LOP_JUMPIF: case LOP_JUMPIFNOT:
    case LOP_JUMPIFEQ: case LOP_JUMPIFLE: case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ: case LOP_JUMPIFNOTLE: case LOP_JUMPIFNOTLT:
    case LOP_JUMPXEQKNIL: case LOP_JUMPXEQKB: case LOP_JUMPXEQKN: case LOP_JUMPXEQKS:
        return true;
    default:
        return false;
    }
}

void restoreSelectedConditionalBranches(
    Proto* survivorRoot,
    const Proto* originalRoot,
    std::size_t& repaired
)
{
    std::unordered_map<int, Proto*> survivors;
    std::unordered_map<int, const Proto*> originals;
    collectPrototypes(survivorRoot, survivors);
    collectPrototypes(originalRoot, originals);
    for (const auto& [bytecodeId, survivor] : survivors)
    {
        const auto originalFound = originals.find(bytecodeId);
        if (originalFound == originals.end() || !survivor || !originalFound->second ||
            survivor->sizecode != originalFound->second->sizecode)
        {
            continue;
        }
        const Proto* original = originalFound->second;
        for (int pc = 0; pc < survivor->sizecode;)
        {
            const LuauOpcode originalOpcode =
                static_cast<LuauOpcode>(LUAU_INSN_OP(original->code[pc]));
            const int length = std::max(1, Luau::getOpLength(originalOpcode));
            if (testRewritableConditional(originalOpcode) &&
                survivor->code[pc] != original->code[pc])
            {
                for (int offset = 0; offset < length && pc + offset < survivor->sizecode; ++offset)
                    survivor->code[pc + offset] = original->code[pc + offset];
                ++repaired;
            }
            pc += length;
        }
    }
}

std::vector<std::uint8_t> resliceSavedSurvivor(
    std::span<const std::uint8_t> survivorBytecode,
    const std::filesystem::path& originalTracePath
)
{
    std::vector<std::uint8_t> originalBytecode = readPureTraceBytecode(originalTracePath);
    if (originalBytecode.empty())
        return {};
    LlvmLuauBytecodeOptimizationResult optimizedOriginal =
        optimizeLuauBytecodeWithLlvm(originalBytecode);
    if (!optimizedOriginal.ok)
        return {};
    originalBytecode = std::move(optimizedOriginal.bytecode);

    std::unique_ptr<lua_State, decltype(&lua_close)> survivorState(luaL_newstate(), &lua_close);
    std::unique_ptr<lua_State, decltype(&lua_close)> originalState(luaL_newstate(), &lua_close);
    if (!survivorState || !originalState ||
        luau_load(
            survivorState.get(),
            "=saved-survivor",
            reinterpret_cast<const char*>(survivorBytecode.data()),
            survivorBytecode.size(),
            0) != LUA_OK ||
        luau_load(
            originalState.get(),
            "=first-pass-bytecode",
            reinterpret_cast<const char*>(originalBytecode.data()),
            originalBytecode.size(),
            0) != LUA_OK)
    {
        return {};
    }

    std::unordered_map<int, Proto*> survivors;
    std::unordered_map<int, const Proto*> originals;
    collectPrototypes(clvalue(survivorState.get()->top - 1)->l.p, survivors);
    collectPrototypes(clvalue(originalState.get()->top - 1)->l.p, originals);
    std::vector<std::uint64_t> locations;
    std::vector<LuauObservedBranch> branches;
    for (const auto& [bytecodeId, survivor] : survivors)
    {
        const auto originalFound = originals.find(bytecodeId);
        if (originalFound == originals.end() ||
            survivor->sizecode != originalFound->second->sizecode)
        {
            continue;
        }
        const Proto* original = originalFound->second;
        for (int pc = 0; pc < original->sizecode;)
        {
            const LuauOpcode originalOpcode =
                static_cast<LuauOpcode>(LUAU_INSN_OP(original->code[pc]));
            const LuauOpcode survivorOpcode =
                static_cast<LuauOpcode>(LUAU_INSN_OP(survivor->code[pc]));
            const std::uint64_t location =
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(bytecodeId)) << 32u) |
                static_cast<std::uint32_t>(pc);
            if (survivorOpcode != LOP_NOP)
                locations.push_back(location);
            if (testRewritableConditional(originalOpcode))
            {
                branches.push_back(LuauObservedBranch{
                    location,
                    survivorOpcode == LOP_NOP || survivorOpcode == originalOpcode,
                    survivorOpcode == LOP_JUMP || survivorOpcode == originalOpcode,
                });
            }
            pc += Luau::getOpLength(originalOpcode);
        }
    }

    LuauBytecodeSliceResult sliced = sliceLuauBytecodeByLocations(
        originalBytecode,
        locations,
        branches
    );
    if (!sliced.ok)
    {
        std::cerr << sliced.error << '\n';
        return {};
    }
    std::cout << "re-sliced saved selection with " << locations.size()
              << " retained seed location(s), " << sliced.retainedInstructions
              << " instruction(s) after structural dependency closure\n";
    return std::move(sliced.bytecode);
}

int saveReslicedBytecode(
    const std::filesystem::path& survivorPath,
    const std::filesystem::path& tracePath,
    const std::filesystem::path& outputPath
)
{
    std::ifstream input(survivorPath, std::ios::binary | std::ios::ate);
    if (!input)
        return 95;
    const std::streampos end = input.tellg();
    if (end <= 0)
        return 96;
    std::vector<std::uint8_t> survivor(static_cast<std::size_t>(end));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(survivor.data()),
        static_cast<std::streamsize>(survivor.size()));
    if (!input)
        return 97;
    std::vector<std::uint8_t> sliced = resliceSavedSurvivor(survivor, tracePath);
    if (sliced.empty())
        return 98;
    std::ofstream output(outputPath, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(sliced.data()),
        static_cast<std::streamsize>(sliced.size()));
    return output ? 0 : 99;
}

int inspectBytecodeTableKey(const std::filesystem::path& path, double key, bool pureTrace)
{
    std::vector<std::uint8_t> bytecode;
    if (pureTrace)
    {
        bytecode = readPureTraceBytecode(path);
        if (bytecode.empty())
            return 49;
        LlvmLuauBytecodeOptimizationResult optimized = optimizeLuauBytecodeWithLlvm(bytecode);
        if (!optimized.ok)
        {
            std::cerr << optimized.error << '\n';
            return 50;
        }
        bytecode = std::move(optimized.bytecode);
    }
    else
    {
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        if (!input)
            return 49;
        const std::streampos end = input.tellg();
        if (end <= 0)
            return 49;
        bytecode.resize(static_cast<std::size_t>(end));
        input.seekg(0);
        input.read(reinterpret_cast<char*>(bytecode.data()), static_cast<std::streamsize>(bytecode.size()));
        if (!input)
            return 49;
    }

    std::unique_ptr<lua_State, decltype(&lua_close)> state(luaL_newstate(), &lua_close);
    if (!state)
        return 51;
    TableKeyInspection inspection{key};
    lua_callbacks(state.get())->userdata = &inspection;
    lua_callbacks(state.get())->debugstep = &inspectTableKeyStep;
    lua_callbacks(state.get())->userthread = &inspectTableKeyThread;
    luaL_openlibs(state.get());
    luaL_sandbox(state.get());
    lua_State* thread = lua_newthread(state.get());
    luaL_sandboxthread(thread);
    if (luau_load(
            thread,
            "=table-key-inspection",
            reinterpret_cast<const char*>(bytecode.data()),
            bytecode.size(),
            0) != LUA_OK)
    {
        return 52;
    }
    lua_singlestep(thread, 1);
    const int status = lua_resume(thread, nullptr, 0);
    if (status != LUA_OK)
    {
        std::cerr << (lua_tostring(thread, -1) ? lua_tostring(thread, -1) : "inspection execution failed")
                  << '\n' << lua_debugtrace(thread);
        return 53;
    }
    std::cout << "observed " << inspection.matches << " matching table access(es)\n";
    return 0;
}

int compareSurvivorWithTrace(
    const std::filesystem::path& survivorPath,
    const std::filesystem::path& tracePath
)
{
    std::ifstream input(survivorPath, std::ios::binary | std::ios::ate);
    if (!input)
        return 60;
    const std::streampos end = input.tellg();
    if (end <= 0)
        return 61;
    std::vector<std::uint8_t> bytecode(static_cast<std::size_t>(end));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(bytecode.data()), static_cast<std::streamsize>(bytecode.size()));
    if (!input)
        return 62;

    TraceComparison comparison;
    if (!comparison.cursor.open(tracePath))
        return 63;
    std::unique_ptr<lua_State, decltype(&lua_close)> state(luaL_newstate(), &lua_close);
    if (!state)
        return 64;
    lua_callbacks(state.get())->userdata = &comparison;
    lua_callbacks(state.get())->debugstep = &compareTraceStep;
    lua_callbacks(state.get())->userthread = &compareTraceThread;
    luaL_openlibs(state.get());
    luaL_sandbox(state.get());
    lua_State* thread = lua_newthread(state.get());
    luaL_sandboxthread(thread);
    if (luau_load(thread, "=trace-comparison",
            reinterpret_cast<const char*>(bytecode.data()), bytecode.size(), 0) != LUA_OK)
        return 65;
    lua_singlestep(thread, 1);
    const int status = lua_resume(thread, nullptr, 0);
    if (!comparison.mismatch)
    {
        std::cerr << "survivor did not diverge before execution status " << status << '\n';
        return status == LUA_OK ? 0 : 66;
    }
    return 0;
}

int compareSurvivorWithOptimizedTrace(
    const std::filesystem::path& survivorPath,
    const std::filesystem::path& tracePath
)
{
    std::vector<std::uint8_t> originalBytecode = readPureTraceBytecode(tracePath);
    if (originalBytecode.empty())
        return 67;
    LlvmLuauBytecodeOptimizationResult optimized = optimizeLuauBytecodeWithLlvm(originalBytecode);
    if (!optimized.ok)
    {
        std::cerr << optimized.error << '\n';
        return 68;
    }
    originalBytecode = std::move(optimized.bytecode);

    std::ifstream input(survivorPath, std::ios::binary | std::ios::ate);
    if (!input)
        return 69;
    const std::streampos end = input.tellg();
    if (end <= 0)
        return 70;
    std::vector<std::uint8_t> survivorBytecode(static_cast<std::size_t>(end));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(survivorBytecode.data()),
        static_cast<std::streamsize>(survivorBytecode.size()));
    if (!input)
        return 71;

    std::FILE* locations = std::tmpfile();
    if (!locations)
        return 72;
    OptimizedLocationStream recording{locations};
    const int originalStatus = runBytecodeWithLocationStream(originalBytecode, recording);
    if (originalStatus != LUA_OK || recording.mismatch || std::fflush(locations) != 0 ||
        std::fseek(locations, 0, SEEK_SET) != 0)
    {
        std::fclose(locations);
        return 73;
    }
    std::cout << "recorded " << recording.count
              << " optimized original callback location(s)\n";

    OptimizedLocationStream comparison{locations, true};
    const int survivorStatus = runBytecodeWithLocationStream(survivorBytecode, comparison);
    std::fclose(locations);
    if (!comparison.mismatch)
    {
        std::cerr << "survivor matched " << comparison.count
                  << " callback location(s), then exited with status " << survivorStatus << '\n';
        return survivorStatus == LUA_OK ? 0 : 74;
    }
    return 0;
}

int executeBytecodeFile(
    const std::filesystem::path& path,
    bool optimizeFirst,
    bool repairVarargPrologues = false,
    const std::filesystem::path* originalTracePath = nullptr,
    bool resliceFromTrace = false,
    bool restoreConditionals = false
)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        return 38;
    const std::streampos end = input.tellg();
    if (end <= 0)
        return 39;
    std::vector<std::uint8_t> bytecode(static_cast<std::size_t>(end));
    input.seekg(0);
    input.read(reinterpret_cast<char*>(bytecode.data()), static_cast<std::streamsize>(bytecode.size()));
    if (!input)
        return 40;

    if (resliceFromTrace && originalTracePath)
    {
        bytecode = resliceSavedSurvivor(bytecode, *originalTracePath);
        if (bytecode.empty())
            return 48;
    }

    if (optimizeFirst)
    {
        LlvmLuauBytecodeOptimizationResult optimized =
            optimizeLuauBytecodeWithLlvm(bytecode);
        if (!optimized.ok)
        {
            std::cerr << optimized.error << '\n';
            return 41;
        }
        bytecode = std::move(optimized.bytecode);
        std::cout << "executing " << bytecode.size()
                  << " LLVM-rewritten bytecode bytes\n";
    }

    lua_State* state = luaL_newstate();
    if (!state)
        return 42;
    luaL_openlibs(state);
    luaL_sandbox(state);
    lua_State* thread = lua_newthread(state);
    luaL_sandboxthread(thread);
    const int loadStatus = luau_load(
        thread,
        "=bytecode-validation",
        reinterpret_cast<const char*>(bytecode.data()),
        bytecode.size(),
        0
    );
    if (loadStatus != LUA_OK)
    {
        std::cerr << (lua_tostring(thread, -1) ? lua_tostring(thread, -1) : "bytecode load failed") << '\n';
        lua_close(state);
        return 43;
    }
    if (repairVarargPrologues && thread->top > thread->base &&
        ttisfunction(thread->top - 1))
    {
        Closure* closure = clvalue(thread->top - 1);
        std::size_t repaired = 0;
        if (closure && !closure->isC)
            repairMissingVarargPrologues(closure->l.p, repaired);
        std::cout << "repaired " << repaired << " missing PREPVARARGS prologue(s)\n";
    }
    std::unique_ptr<lua_State, decltype(&lua_close)> originalState(nullptr, &lua_close);
    if (originalTracePath)
    {
        std::vector<std::uint8_t> originalBytecode = readPureTraceBytecode(*originalTracePath);
        if (originalBytecode.empty())
        {
            lua_close(state);
            return 45;
        }
        LlvmLuauBytecodeOptimizationResult optimizedOriginal =
            optimizeLuauBytecodeWithLlvm(originalBytecode);
        if (!optimizedOriginal.ok)
        {
            std::cerr << optimizedOriginal.error << '\n';
            lua_close(state);
            return 46;
        }
        originalBytecode = std::move(optimizedOriginal.bytecode);
        originalState.reset(luaL_newstate());
        if (!originalState || luau_load(
                originalState.get(),
                "=original-bytecode",
                reinterpret_cast<const char*>(originalBytecode.data()),
                originalBytecode.size(),
                0) != LUA_OK)
        {
            lua_close(state);
            return 47;
        }
        Closure* survivorClosure = clvalue(thread->top - 1);
        Closure* originalClosure = clvalue(originalState.get()->top - 1);
        std::size_t repaired = 0;
        restoreSelectedStructuralCompanions(
            survivorClosure->l.p,
            originalClosure->l.p,
            repaired
        );
        if (restoreConditionals)
            restoreSelectedConditionalBranches(
                survivorClosure->l.p,
                originalClosure->l.p,
                repaired
            );
        std::cout << "restored " << repaired << " structural companion instruction(s)\n";
    }
    const int status = lua_resume(thread, nullptr, 0);
    if (status != LUA_OK)
    {
        std::cerr << (lua_tostring(thread, -1) ? lua_tostring(thread, -1) : "bytecode execution failed")
                  << "\nstack backtrace:\n" << lua_debugtrace(thread);
        for (const CallInfo* frame = thread->ci; frame && frame >= thread->base_ci; --frame)
        {
            if (!frame->func || !ttisfunction(frame->func))
                continue;
            const Closure* closure = clvalue(frame->func);
            const Proto* proto = closure && !closure->isC ? closure->l.p : nullptr;
            if (!proto)
                continue;
            const int pc = frame->savedpc && frame->savedpc > proto->code
                ? static_cast<int>(frame->savedpc - proto->code) - 1
                : 0;
            std::cerr << "bytecode frame F" << proto->bytecodeid << " PC" << pc;
            if (pc >= 0 && pc < proto->sizecode)
            {
                const std::uint32_t instruction = proto->code[pc];
                std::cerr << " opcode=" << LUAU_INSN_OP(instruction)
                          << " A=" << LUAU_INSN_A(instruction)
                          << " B=" << LUAU_INSN_B(instruction)
                          << " C=" << LUAU_INSN_C(instruction)
                          << " D=" << LUAU_INSN_D(instruction);
            }
            std::cerr << '\n';
            if (frame->base)
            {
                const int first = std::max(0, pc - 16);
                const int last = std::min(proto->sizecode, pc + 8);
                for (int instructionPc = first; instructionPc < last;)
                {
                    const std::uint32_t instruction = proto->code[instructionPc];
                    const LuauOpcode opcode = static_cast<LuauOpcode>(LUAU_INSN_OP(instruction));
                    const int length = Luau::getOpLength(opcode);
                    const std::uint32_t auxiliary = length > 1 && instructionPc + 1 < proto->sizecode
                        ? proto->code[instructionPc + 1]
                        : 0;
                    std::cerr << (instructionPc == pc ? "  > " : "    ")
                              << "PC" << instructionPc << ' '
                              << formatLuauAssemblyInstruction(instruction, auxiliary) << '\n';
                    instructionPc += length;
                }
                for (int reg = 0; reg < proto->maxstacksize; ++reg)
                    std::cerr << "    R" << reg << " " << describeTValue(frame->base + reg) << '\n';
                if (originalState && originalState.get()->top > originalState.get()->base &&
                    ttisfunction(originalState.get()->top - 1))
                {
                    std::unordered_map<int, const Proto*> originals;
                    const Closure* originalClosure = clvalue(originalState.get()->top - 1);
                    collectPrototypes(originalClosure->l.p, originals);
                    const auto matching = originals.find(proto->bytecodeid);
                    if (matching != originals.end())
                    {
                        const Proto* original = matching->second;
                        std::cerr << "    original F" << proto->bytecodeid << ":\n";
                        for (int originalPc = std::max(0, pc - 16);
                             originalPc < std::min(original->sizecode, pc + 8);)
                        {
                            const std::uint32_t instruction = original->code[originalPc];
                            const LuauOpcode opcode =
                                static_cast<LuauOpcode>(LUAU_INSN_OP(instruction));
                            const int length = Luau::getOpLength(opcode);
                            const std::uint32_t auxiliary =
                                length > 1 && originalPc + 1 < original->sizecode
                                ? original->code[originalPc + 1]
                                : 0;
                            std::cerr << "      PC" << originalPc << ' '
                                      << formatLuauAssemblyInstruction(instruction, auxiliary) << '\n';
                            originalPc += length;
                        }
                    }
                }
            }
        }
        lua_close(state);
        return 44;
    }
    lua_close(state);
    return 0;
}

int reprocessAutonomousBytecode(
    const std::filesystem::path& inputPath,
    const std::filesystem::path& outputPath,
    bool optimize
)
{
    std::ifstream input(inputPath, std::ios::binary | std::ios::ate);
    if (!input)
        return 34;
    const std::streampos end = input.tellg();
    if (end <= 0)
        return 35;
    AutonomousReconstructionResult reconstruction;
    reconstruction.ok = true;
    reconstruction.source = "return\n";
    reconstruction.survivingBytecode.resize(static_cast<std::size_t>(end));
    input.seekg(0);
    input.read(
        reinterpret_cast<char*>(reconstruction.survivingBytecode.data()),
        static_cast<std::streamsize>(reconstruction.survivingBytecode.size())
    );
    if (!input)
        return 36;

    std::filesystem::path assemblyPath = outputPath;
    assemblyPath.replace_extension(".luauasm");
    std::string error;
    std::vector<std::string> diagnostics;
    bool cancelled = false;
    if (!writeAutonomousReconstructionArtifact(
            reconstruction,
            assemblyPath,
            outputPath,
            error,
            &diagnostics,
            {},
            &cancelled,
            optimize))
    {
        std::cerr << error << '\n';
        return 37;
    }
    for (const std::string& diagnostic : diagnostics)
        std::cout << diagnostic << '\n';
    return 0;
}

std::vector<std::uint8_t> makeLuauBytecode()
{
    Bytes bytes;
    bytes.u8(6); // Luau bytecode version
    bytes.u8(1); // type-info version
    bytes.uleb(0); // strings
    bytes.uleb(1); // prototypes
    bytes.u8(1); // max stack
    bytes.u8(0); // parameters
    bytes.u8(0); // upvalues
    bytes.u8(0); // vararg
    bytes.u8(0); // flags
    bytes.uleb(0); // type info
    bytes.uleb(2); // instruction words
    bytes.u32(ad(4, 0, 42)); // LOADN R0 42
    bytes.u32(abc(22, 0, 2, 0)); // RETURN R0 1
    bytes.uleb(0); // constants
    bytes.uleb(0); // child prototypes
    bytes.uleb(0); // line defined
    bytes.uleb(0); // debug name
    bytes.u8(0); // line info absent
    bytes.u8(0); // debug info absent
    bytes.uleb(0); // main prototype
    return std::move(bytes).take();
}

std::vector<std::uint8_t> makeLargeFallbackLuauBytecode(std::size_t instructionCount)
{
    Bytes bytes;
    bytes.u8(6); // Luau bytecode version
    bytes.u8(1); // type-info version
    bytes.uleb(0); // strings
    bytes.uleb(1); // prototypes
    bytes.u8(1); // max stack
    bytes.u8(0); // parameters
    bytes.u8(0); // upvalues
    bytes.u8(0); // vararg
    bytes.u8(0); // flags
    bytes.uleb(0); // type info
    bytes.uleb(instructionCount + 1);
    for (std::size_t index = 0; index < instructionCount; ++index)
        bytes.u32(ad(4, 0, static_cast<std::int16_t>(index % 32767))); // LOADN R0
    bytes.u32(abc(22, 0, 2, 0)); // RETURN R0 1
    bytes.uleb(0); // constants
    bytes.uleb(0); // child prototypes
    bytes.uleb(0); // line defined
    bytes.uleb(0); // debug name
    bytes.u8(0); // line info absent
    bytes.u8(0); // debug info absent
    bytes.uleb(0); // main prototype
    return std::move(bytes).take();
}

std::vector<std::uint8_t> makeDynamicCallReturnLuauBytecode()
{
    Bytes bytes;
    bytes.u8(6); // Luau bytecode version
    bytes.u8(1); // type-info version
    bytes.uleb(0); // strings
    bytes.uleb(1); // prototypes
    bytes.u8(2); // max stack
    bytes.u8(0); // parameters
    bytes.u8(0); // upvalues
    bytes.u8(1); // vararg
    bytes.u8(0); // flags
    bytes.uleb(0); // type info
    bytes.uleb(3); // instruction words
    bytes.u32(abc(63, 0, 0, 0)); // GETVARARGS R0 MULTRET
    bytes.u32(abc(21, 0, 0, 0)); // CALL R0 MULTRET -> MULTRET
    bytes.u32(abc(22, 0, 0, 0)); // RETURN R0 MULTRET
    bytes.uleb(0); // constants
    bytes.uleb(0); // child prototypes
    bytes.uleb(0); // line defined
    bytes.uleb(0); // debug name
    bytes.u8(0); // line info absent
    bytes.u8(0); // debug info absent
    bytes.uleb(0); // main prototype
    return std::move(bytes).take();
}

std::vector<std::uint8_t> makeContainer(const std::vector<std::uint8_t>& bytecode)
{
    Bytes bytes;
    bytes.append(std::string_view("CLRBIN1\0", 8));
    bytes.native(std::uint32_t{1});
    bytes.native(std::uint32_t{0});
    bytes.native(std::int32_t{0});
    bytes.native(std::uint32_t{0});
    bytes.native(static_cast<std::uint64_t>(bytecode.size()));
    bytes.native(std::uint64_t{17}); // dynamic records captured
    bytes.native(std::uint64_t{0});
    bytes.native(std::uint32_t{5});
    bytes.append("0.731");
    bytes.native(std::uint32_t{5});
    bytes.append("@test");
    bytes.native(std::uint32_t{0}); // error
    bytes.append(bytecode);
    return std::move(bytes).take();
}
}

int main(int argc, char** argv)
{
    if (argc == 3 && std::string_view(argv[1]) == "--validate-stream")
        return validateLargeExecutionStream(argv[2]);
    if (argc == 3 && std::string_view(argv[1]) == "--validate-bytecode")
        return validateBytecodeOptimization(argv[2]);
    if (argc == 3 && std::string_view(argv[1]) == "--execute-bytecode")
        return executeBytecodeFile(argv[2], false);
    if (argc == 4 && std::string_view(argv[1]) == "--execute-bytecode-limit")
        return executeBytecodeWithCallbackLimit(argv[2], std::stoull(argv[3]));
    if (argc == 3 && std::string_view(argv[1]) == "--optimize-execute-bytecode")
        return executeBytecodeFile(argv[2], true);
    if (argc == 3 && std::string_view(argv[1]) == "--repair-execute-bytecode")
        return executeBytecodeFile(argv[2], false, true);
    if (argc == 4 && std::string_view(argv[1]) == "--trace-repair-execute-bytecode")
    {
        const std::filesystem::path tracePath = argv[3];
        return executeBytecodeFile(argv[2], false, false, &tracePath);
    }
    if (argc == 4 && std::string_view(argv[1]) == "--trace-restore-conditionals-execute-bytecode")
    {
        const std::filesystem::path tracePath = argv[3];
        return executeBytecodeFile(argv[2], false, false, &tracePath, false, true);
    }
    if (argc == 4 && std::string_view(argv[1]) == "--trace-reslice-execute-bytecode")
    {
        const std::filesystem::path tracePath = argv[3];
        return executeBytecodeFile(argv[2], false, false, &tracePath, true);
    }
    if (argc == 5 && std::string_view(argv[1]) == "--trace-reslice-bytecode")
        return saveReslicedBytecode(argv[2], argv[3], argv[4]);
    if (argc == 4 && std::string_view(argv[1]) == "--inspect-trace-table-key")
        return inspectBytecodeTableKey(argv[2], std::stod(argv[3]), true);
    if (argc == 4 && std::string_view(argv[1]) == "--inspect-bytecode-table-key")
        return inspectBytecodeTableKey(argv[2], std::stod(argv[3]), false);
    if (argc == 4 && std::string_view(argv[1]) == "--compare-survivor-trace")
        return compareSurvivorWithTrace(argv[2], argv[3]);
    if (argc == 4 && std::string_view(argv[1]) == "--compare-survivor-optimized-trace")
        return compareSurvivorWithOptimizedTrace(argv[2], argv[3]);
    if (argc == 5 && std::string_view(argv[1]) == "--inspect-optimized-sequence")
        return inspectOptimizedTraceSequence(
            argv[2],
            static_cast<std::uint32_t>(std::stoul(argv[3])),
            static_cast<std::uint32_t>(std::stoul(argv[4]))
        );
    if (argc == 5 && std::string_view(argv[1]) == "--inspect-bytecode-sequence")
        return inspectBytecodeSequence(
            argv[2],
            static_cast<std::uint32_t>(std::stoul(argv[3])),
            static_cast<std::uint32_t>(std::stoul(argv[4]))
        );
    if (argc == 5 && std::string_view(argv[1]) == "--inspect-optimized-location")
        return inspectBytecodeLocation(
            argv[2],
            static_cast<std::uint32_t>(std::stoul(argv[3])),
            static_cast<std::uint32_t>(std::stoul(argv[4])),
            true
        );
    if (argc == 5 && std::string_view(argv[1]) == "--inspect-bytecode-location")
        return inspectBytecodeLocation(
            argv[2],
            static_cast<std::uint32_t>(std::stoul(argv[3])),
            static_cast<std::uint32_t>(std::stoul(argv[4])),
            false
        );
    if (argc == 4 && std::string_view(argv[1]) == "--dump-bytecode-function")
        return dumpBytecodeFunction(argv[2], std::stoi(argv[3]), false);
    if (argc == 4 && std::string_view(argv[1]) == "--dump-trace-function")
        return dumpBytecodeFunction(argv[2], std::stoi(argv[3]), true);
    if (argc == 4 && std::string_view(argv[1]) == "--reprocess-bytecode")
        return reprocessAutonomousBytecode(argv[2], argv[3], true);
    if (argc == 4 && std::string_view(argv[1]) == "--decompile-bytecode")
        return reprocessAutonomousBytecode(argv[2], argv[3], false);

    struct SpillRecord
    {
        std::uint64_t sequence = 0;
        std::uint32_t value = 0;
    };
    custom_luau_detail::AutonomousSpillController ramController(0);
    custom_luau_detail::SpillableRecordList<SpillRecord> ramRecords(
        ramController,
        "record-list-ram-test"
    );
    ramRecords.push_back({1, 10});
    if (ramRecords.spilled() || ramRecords.get(0).value != 10)
        return 20;

    std::filesystem::path spillFile;
    {
        constexpr std::uint64_t mappingBudget = 512ull * 1024ull;
        custom_luau_detail::AutonomousSpillController spillController(0, mappingBudget);
        spillController.beginSpilling();
        custom_luau_detail::SpillableRecordList<SpillRecord> spillRecords(
            spillController,
            "record-list-file-test"
        );
        constexpr std::uint32_t recordCount = 65536;
        for (std::uint32_t index = 0; index < recordCount; ++index)
            spillRecords.push_back({index, index * 3});
        SpillRecord changed = spillRecords.get(2048);
        changed.value = 991337;
        spillRecords.set(2048, changed);
        spillFile = spillRecords.spillPath();
        const std::uint32_t randomReads[] = {
            recordCount - 1, 0, recordCount / 2, 17, recordCount - 4097, 8193,
        };
        bool randomReadsMatch = true;
        for (const std::uint32_t index : randomReads)
            randomReadsMatch = randomReadsMatch && spillRecords.get(index).value == index * 3;
        if (!spillRecords.spilled() || spillRecords.size() != recordCount ||
            spillRecords.get(2048).value != 991337 ||
            spillRecords.spillUsedBytes() != recordCount * sizeof(SpillRecord) ||
            spillRecords.spillMappedBytes() > mappingBudget || !randomReadsMatch)
        {
            return 21;
        }
    }
    if (!spillFile.empty() && std::filesystem::exists(spillFile))
        return 22;

    Luau::CompileOptions bytecodeCompileOptions{};
    bytecodeCompileOptions.optimizationLevel = 0;
    bytecodeCompileOptions.debugLevel = 2;
    const std::string bytecodeInput = Luau::compile(
        "local base = 20\nlocal answer = base + 22\nprint(answer)\n",
        bytecodeCompileOptions
    );
    const LlvmLuauBytecodeOptimizationResult bytecodeOptimized =
        optimizeLuauBytecodeWithLlvm(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(bytecodeInput.data()),
            bytecodeInput.size()
        ));
    medal::DecompileOptions bytecodeDecompileOptions;
    bytecodeDecompileOptions.format = medal::BytecodeFormat::Luau;
    bytecodeDecompileOptions.output_mode = medal::OutputMode::Decompiled;
    bytecodeDecompileOptions.preserve_debug_names = true;
    bytecodeDecompileOptions.prefer_structured_control_flow = true;
    const medal::DecompileResult bytecodeDecompiled = bytecodeOptimized.ok
        ? medal::decompile(bytecodeOptimized.bytecode, bytecodeDecompileOptions)
        : medal::DecompileResult{};
    const std::string bytecodeRecompiled = bytecodeDecompiled.success
        ? Luau::compile(bytecodeDecompiled.source)
        : std::string{};
    if (!bytecodeOptimized.ok || bytecodeOptimized.llvmLibrary.empty() ||
        bytecodeOptimized.bytecodeStats.functionCount == 0 ||
        bytecodeOptimized.bytecodeStats.llvmMappedFunctionCount !=
            bytecodeOptimized.bytecodeStats.functionCount ||
        bytecodeOptimized.bytecodeStats.graphInstructionCount == 0 ||
        bytecodeOptimized.llvmStats.optimizedBlocks == 0 ||
        bytecodeOptimized.llvmStats.opaqueInstructions == 0 ||
        bytecodeOptimized.bytecode.empty() || !bytecodeDecompiled.success ||
        bytecodeRecompiled.empty() || bytecodeRecompiled.front() == '\0')
    {
        std::cerr << "Luau bytecode/LLVM/bytecode round trip failed: "
                  << bytecodeOptimized.error << '\n';
        return 23;
    }

    // The autonomous pass has already selected its native effects and control
    // scaffold.  A later SCCP proof must not erase one of those exact sites,
    // even when the partial reconstructed register state makes a predicate
    // appear constant.  Ordinary optimization above remains free to fold it;
    // this contract is enabled only for the final autonomous round trip.
    const std::string autonomousEffectSource =
        "local base = 20\n"
        "local answer = base + 22\n"
        "if answer == 42 then\n"
        "    print(\"autonomous-effect-left\")\n"
        "else\n"
        "    print(\"autonomous-effect-right\")\n"
        "end\n";
    const std::string autonomousEffectBytecode = Luau::compile(
        autonomousEffectSource,
        bytecodeCompileOptions
    );
    const LlvmLuauBytecodeOptimizationResult autonomousEffectOptimized =
        optimizeLuauBytecodeWithLlvm(
            std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(autonomousEffectBytecode.data()),
                autonomousEffectBytecode.size()
            ),
            {},
            {},
            LlvmLuauBytecodeOptimizationOptions{.preserveAutonomousSites = true}
        );
    const medal::DecompileResult autonomousEffectDecompiled =
        autonomousEffectOptimized.ok
        ? medal::decompile(autonomousEffectOptimized.bytecode, bytecodeDecompileOptions)
        : medal::DecompileResult{};
    if (!autonomousEffectOptimized.ok || !autonomousEffectDecompiled.success ||
        autonomousEffectOptimized.bytecodeStats.fallbackFunctions == 0 ||
        autonomousEffectDecompiled.source.find("autonomous-effect-left") == std::string::npos ||
        autonomousEffectDecompiled.source.find("autonomous-effect-right") == std::string::npos ||
        countOccurrences(autonomousEffectDecompiled.source, "print(") < 2)
    {
        std::cerr << "autonomous effect-site preservation failed: "
                  << autonomousEffectOptimized.error << '\n';
        return 36;
    }

    // VM-obfuscated functions routinely exceed Luau's upstream 1,000-block
    // graph-import ceiling.  A constant on the left of MOD/POW also exercises
    // the pinned SCCP reverse-constant guard that previously dereferenced an
    // empty optional after the large graph was accepted.
    std::string largeGraphSource =
        "local function largeGraph(value)\n"
        "    local modulus = 17 % value\n"
        "    local power = 2 ^ value\n";
    for (int branch = 0; branch < 1100; ++branch)
    {
        largeGraphSource += "    if value == " + std::to_string(branch) +
            " then value = value + modulus end\n";
    }
    largeGraphSource +=
        "    return value, power\n"
        "end\n"
        "return largeGraph(...)\n";
    const std::string largeGraphBytecode = Luau::compile(
        largeGraphSource,
        bytecodeCompileOptions
    );
    const LlvmLuauBytecodeOptimizationResult largeGraphOptimized =
        optimizeLuauBytecodeWithLlvm(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(largeGraphBytecode.data()),
            largeGraphBytecode.size()
        ));
    if (!largeGraphOptimized.ok || largeGraphOptimized.bytecode.empty() ||
        largeGraphOptimized.bytecodeStats.functionCount < 2 ||
        largeGraphOptimized.bytecodeStats.graphInstructionCount < 1000)
    {
        std::cerr << "large-CFG/SCCP bytecode round trip failed: "
                  << largeGraphOptimized.error << '\n';
        return 34;
    }

    // SCCP can rewrite a register arithmetic operand to an ABC-width constant
    // after more than 255 constants have already been allocated.  That graph
    // is not serializable even though the compiler-produced input function is;
    // the optimizer must retain that one original function instead of failing
    // the complete LLVM/bytecode round trip.
    std::string constantPressureSource = "local values = {\n";
    for (int constant = 0; constant < 320; ++constant)
        constantPressureSource += "    \"constant-" + std::to_string(constant) + "\",\n";
    constantPressureSource +=
        "}\n"
        "local dynamic = ...\n"
        "return dynamic + 123.456789, values\n";
    const std::string constantPressureBytecode = Luau::compile(
        constantPressureSource,
        bytecodeCompileOptions
    );
    const LlvmLuauBytecodeOptimizationResult constantPressureOptimized =
        optimizeLuauBytecodeWithLlvm(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(constantPressureBytecode.data()),
            constantPressureBytecode.size()
        ));
    if (!constantPressureOptimized.ok || constantPressureOptimized.bytecode.empty() ||
        constantPressureOptimized.bytecodeStats.fallbackFunctions == 0)
    {
        std::cerr << "constant-width graph fallback failed: "
                  << constantPressureOptimized.error << '\n';
        return 35;
    }

    // Luau's upstream graph serializer used to truncate the remapped constant
    // id to uint16_t.  A direct native call created after 65,535 unique
    // constants would keep its CALL opcode while GETGLOBAL silently changed to
    // an unrelated string, exactly hiding print events in large VM survivors.
    std::string wideConstantSource = "local value\n";
    constexpr int wideConstantCount = 66'000;
    for (int constant = 0; constant < wideConstantCount; ++constant)
        wideConstantSource += "value = \"wide-constant-" + std::to_string(constant) + "\"\n";
    wideConstantSource += "print(value, \"wide-constant-print\")\n";
    const std::string wideConstantBytecode = Luau::compile(
        wideConstantSource,
        bytecodeCompileOptions
    );
    const LlvmLuauBytecodeOptimizationResult wideConstantOptimized =
        optimizeLuauBytecodeWithLlvm(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(wideConstantBytecode.data()),
            wideConstantBytecode.size()
        ));
    const medal::DecompileResult wideConstantDecompiled = wideConstantOptimized.ok
        ? medal::decompile(wideConstantOptimized.bytecode, bytecodeDecompileOptions)
        : medal::DecompileResult{};
    if (!wideConstantOptimized.ok || !wideConstantDecompiled.success ||
        wideConstantDecompiled.source.find("print(") == std::string::npos ||
        wideConstantDecompiled.source.find("wide-constant-print") == std::string::npos ||
        wideConstantDecompiled.source.find("wide-constant-65999") == std::string::npos)
    {
        std::cerr << "wide constant-id graph round trip failed: "
                  << wideConstantOptimized.error << '\n';
        return 37;
    }

    const std::vector<std::uint8_t> container = makeContainer(makeLuauBytecode());
    const ReassemblyDecompileResult result = decompileReassemblyContainer(container);
    if (!result.ok)
    {
        std::cerr << result.error << '\n';
        return 1;
    }
    if (result.source.find("42") == std::string::npos || result.source.find("return") == std::string::npos ||
        result.source.find("dynamic instruction records captured: 17") == std::string::npos ||
        result.source.find("chunk: @test") == std::string::npos)
    {
        std::cerr << result.source << '\n';
        return 2;
    }

    const std::filesystem::path output = std::filesystem::temp_directory_path() / "custom-luau-decompiled-test.lua";
    std::string error;
    if (!writeDecompiledArtifact(container, output, error))
    {
        std::cerr << error << '\n';
        return 3;
    }
    std::ifstream stream(output, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    std::error_code ignored;
    std::filesystem::remove(output, ignored);
    if (text != result.source)
        return 4;

    RuntimeDecompileSnapshot liveSnapshot;
    liveSnapshot.compiledBytecode = makeLuauBytecode();
    liveSnapshot.luauVersion = "0.731";
    liveSnapshot.chunkName = "@runtime-snapshot-test";
    liveSnapshot.totalExecutedInstructions = 1234;
    // Full mode retains repeated execution events in original order.
    liveSnapshot.instructions.push_back({7, 0, 0});
    liveSnapshot.instructions.push_back({7, 0, 0});
    liveSnapshot.instructions.push_back({7, 0, 1});
    liveSnapshot.symbolizationAnnotations.push_back({
        1,
        "VARIABLE_CREATION I2 LOADN lifetime=4 R0 type=number value=\"number:42\"",
    });
    liveSnapshot.runtimeValueStrings.push_back("[Player1] Added 1x Starter Dagger");
    liveSnapshot.registerValues.push_back({
        0,
        0x1234,
        0,
        medal::RuntimeValueKind::Table,
    });
    liveSnapshot.registerValues.push_back({
        1,
        0,
        0,
        medal::RuntimeValueKind::String,
    });
    const ReassemblyDecompileResult live = decompileRuntimeSnapshot(liveSnapshot);
    if (!live.ok ||
        live.source.find("local __frames = {}") == std::string::npos ||
        live.source.find("__frames[7] = {}") == std::string::npos ||
        countOccurrences(live.source, "__frames[7].v0 = 42") != 2 ||
        live.source.find("local __observed_tables = {}") == std::string::npos ||
        live.source.find("__observed_tables[\"0x1234\"]") == std::string::npos ||
        live.source.find("[Player1] Added 1x Starter Dagger") == std::string::npos ||
        live.source.find("--[[return]] -- values: __frames[7].v0") == std::string::npos ||
        live.source.find("-- symbolize: VARIABLE_CREATION I2 LOADN lifetime=4 R0 type=number value=\"number:42\"") == std::string::npos ||
        live.source.find("if false then print(") != std::string::npos ||
        live.source.find("__decompiled_slice_") != std::string::npos ||
        live.source.find("FULL EXECUTION-COVERAGE APPENDIX") != std::string::npos ||
        live.source.find("-- sequence") != std::string::npos ||
        live.source.find("runtime evidence scope") != std::string::npos)
    {
        std::cerr << live.error << '\n' << live.source << '\n';
        return 12;
    }
    const std::string compiledLive = Luau::compile(live.source);
    if (compiledLive.empty() || compiledLive.front() == '\0')
    {
        std::cerr << "full runtime report is not valid Luau: "
                  << (compiledLive.size() > 1
                        ? compiledLive.substr(1)
                        : std::string{"no compiler diagnostic"})
                  << '\n';
        return 19;
    }

    const std::string llvmInput =
        "local __frames = {}\n"
        "__frames[1] = {}\n"
        "__frames[1].v0 = 2\n"
        "__frames[1].v1 = 3\n"
        "__frames[1].v2 = __frames[1].v0 + __frames[1].v1\n"
        "__frames[1].v0 = 99\n"
        "__frames[1].v3 = {}\n"
        "__frames[1].v4 = __frames[1].v3\n"
        "__frames[1].v3[\"answer\"] = 7\n"
        "__frames[1].v5 = __frames[1].v3[\"answer\"] + 1\n"
        "print(__frames[1].v2, __frames[1].v4, __frames[1].v5)\n";
    const LlvmLuauOptimizationResult llvmOptimized =
        optimizeLuauAssemblyWithLlvm(llvmInput);
    const std::string compiledLlvm = llvmOptimized.ok
        ? Luau::compile(llvmOptimized.source)
        : std::string{};
    if (!llvmOptimized.ok || llvmOptimized.llvmLibrary.empty() ||
        llvmOptimized.stats.liftedAssignments < 7 ||
        llvmOptimized.stats.liftedTableStores != 1 ||
        llvmOptimized.source.find("__frames[1].v0 = 2") != std::string::npos ||
        llvmOptimized.source.find("5") == std::string::npos ||
        llvmOptimized.source.find("8") == std::string::npos ||
        llvmOptimized.source.find("__frames[1].v3[\"answer\"]") == std::string::npos ||
        llvmOptimized.source.find("print(__frames[1].v2, __frames[1].v4, __frames[1].v5)") == std::string::npos ||
        compiledLlvm.empty() || compiledLlvm.front() == '\0')
    {
        std::cerr << "LLVM Luau round-trip failed: " << llvmOptimized.error << '\n'
                  << llvmOptimized.source << '\n';
        return 22;
    }

    const LlvmLuauOptimizationResult autonomousLlvm = optimizeLuauAssemblyWithLlvm(
        "local ar_v1, ar_v2\n"
        "ar_v1 = (2 + 3)\n"
        "ar_v2 = (ar_v1 * 4)\n"
        "print(ar_v2)\n"
    );
    if (!autonomousLlvm.ok || autonomousLlvm.stats.liftedAssignments != 2 ||
        autonomousLlvm.source.find("20") == std::string::npos ||
        autonomousLlvm.source.find("(2 + 3)") != std::string::npos)
    {
        std::cerr << "LLVM autonomous-register round-trip failed: "
                  << autonomousLlvm.error << '\n' << autonomousLlvm.source << '\n';
        return 33;
    }

    const std::string tableHazardInput =
        "local __frames = {}\n"
        "__frames[1] = {}\n"
        "__frames[1].v0 = \"old\"\n"
        "print()\n"
        "__frames[1].v1 = {}\n"
        "__frames[1].v1[\"captured\"] = __frames[1].v0\n"
        "__frames[1].v0 = \"new\"\n"
        "print(__frames[1].v0, __frames[1].v1[\"captured\"])\n";
    const LlvmLuauOptimizationResult tableHazard =
        optimizeLuauAssemblyWithLlvm(tableHazardInput);
    const std::string compiledTableHazard = tableHazard.ok
        ? Luau::compile(tableHazard.source)
        : std::string{};
    const std::size_t scratchPosition = tableHazard.source.find("local __llvm_value_1");
    const std::size_t tableWritePosition = tableHazard.source.find("[\"captured\"]");
    if (!tableHazard.ok || scratchPosition == std::string::npos ||
        tableWritePosition == std::string::npos || scratchPosition > tableWritePosition ||
        tableHazard.source.find("local __llvm_values = {}") != std::string::npos ||
        compiledTableHazard.empty() || compiledTableHazard.front() == '\0')
    {
        std::cerr << "LLVM table-address hazard round-trip failed: "
                  << tableHazard.error << '\n' << tableHazard.source << '\n';
        return 23;
    }

    const std::string observedTableInput =
        "local __frames = {}\n"
        "local __observed_tables = {}\n"
        "__observed_tables[\"0x1234\"] = {}\n"
        "__frames[1] = {}\n"
        "__frames[1].v0 = __observed_tables[\"0x1234\"]\n"
        "__frames[1].v0[\"answer\"] = 41\n"
        "__frames[1].v1 = __frames[1].v0[\"answer\"] + 1\n"
        "print(__frames[1].v0, __frames[1].v1)\n";
    const LlvmLuauOptimizationResult observedTable =
        optimizeLuauAssemblyWithLlvm(observedTableInput);
    const std::string compiledObservedTable = observedTable.ok
        ? Luau::compile(observedTable.source)
        : std::string{};
    if (!observedTable.ok ||
        observedTable.source.find("__observed_tables[\"0x1234\"]") == std::string::npos ||
        observedTable.source.find("42") == std::string::npos ||
        compiledObservedTable.empty() || compiledObservedTable.front() == '\0')
    {
        std::cerr << "LLVM observed table-address round-trip failed: "
                  << observedTable.error << '\n' << observedTable.source << '\n';
        return 25;
    }

    std::string wideRegionInput =
        "local __frames = {}\n"
        "__frames[1] = {}\n";
    for (int value = 0; value < 400; ++value)
        wideRegionInput += "__frames[1].v" + std::to_string(value) + " = " +
            std::to_string(value) + "\n";
    wideRegionInput += "print(__frames[1].v399)\n";
    const LlvmLuauOptimizationResult wideRegion =
        optimizeLuauAssemblyWithLlvm(wideRegionInput);
    const std::string compiledWideRegion = wideRegion.ok
        ? Luau::compile(wideRegion.source)
        : std::string{};
    if (!wideRegion.ok ||
        wideRegion.source.find("__llvm_values") != std::string::npos ||
        wideRegion.source.find("__frames[1].v399") == std::string::npos ||
        wideRegion.source.find("399") == std::string::npos ||
        compiledWideRegion.empty() || compiledWideRegion.front() == '\0')
    {
        std::cerr << "LLVM wide-region register-safe lowering failed: "
                  << wideRegion.error << '\n' << wideRegion.source << '\n';
        return 26;
    }

    std::string multiBlockInput =
        "local __frames = {}\n"
        "__frames[1] = {}\n";
    for (int value = 0; value < 5000; ++value)
        multiBlockInput += "__frames[1].v0 = " + std::to_string(value) + "\n";
    multiBlockInput += "print(__frames[1].v0)\n";
    const LlvmLuauOptimizationResult multiBlock =
        optimizeLuauAssemblyWithLlvm(multiBlockInput);
    const std::string compiledMultiBlock = multiBlock.ok
        ? Luau::compile(multiBlock.source)
        : std::string{};
    if (!multiBlock.ok || multiBlock.stats.optimizedBlocks < 2 ||
        multiBlock.source.size() >= multiBlockInput.size() / 10 ||
        multiBlock.source.find("4999") == std::string::npos ||
        compiledMultiBlock.empty() || compiledMultiBlock.front() == '\0')
    {
        std::cerr << "LLVM bounded multi-block round-trip failed: "
                  << multiBlock.error << '\n';
        return 24;
    }

    RuntimeDecompileSnapshot commentFreeLiveSnapshot = liveSnapshot;
    commentFreeLiveSnapshot.includeComments = false;
    const ReassemblyDecompileResult commentFreeLive =
        decompileRuntimeSnapshot(commentFreeLiveSnapshot);
    const std::string compiledCommentFreeLive = commentFreeLive.ok
        ? Luau::compile(commentFreeLive.source)
        : std::string{};
    if (!commentFreeLive.ok ||
        commentFreeLive.source.find("-- symbolize:") != std::string::npos ||
        commentFreeLive.source.find("VARIABLE_CREATION") != std::string::npos ||
        commentFreeLive.source.find("--[[return]]") == std::string::npos ||
        compiledCommentFreeLive.empty() || compiledCommentFreeLive.front() == '\0')
    {
        std::cerr << "comment-free full runtime report failed: "
                  << commentFreeLive.error << '\n' << commentFreeLive.source << '\n';
        return 20;
    }

    const std::filesystem::path liveOutput =
        std::filesystem::temp_directory_path() / "custom-luau-runtime-snapshot-test.lua";
    error.clear();
    if (!writeDecompiledArtifact(liveSnapshot, liveOutput, error))
    {
        std::cerr << error << '\n';
        return 13;
    }
    std::ifstream liveStream(liveOutput, std::ios::binary);
    const std::string liveText(
        (std::istreambuf_iterator<char>(liveStream)),
        std::istreambuf_iterator<char>()
    );
    std::filesystem::remove(liveOutput, ignored);
    if (liveText != live.source)
        return 14;

    SegmentedDecompileSnapshot snapshot;
    snapshot.compiledBytecode = makeLuauBytecode();
    snapshot.luauVersion = "0.731";
    snapshot.chunkName = "@segment-test";
    snapshot.totalExecutedInstructions = 99;
    snapshot.instructions.push_back({0, 1, 1, 7, 0, 0, 0, -1, ad(4, 0, 42), 0, true});
    snapshot.instructions.push_back({1, 2, 1, 8, 0, 0, 1, -1, abc(22, 0, 2, 0), 0, true});
    SegmentedCallRecord noisyCall;
    noisyCall.executionInstruction = 1;
    noisyCall.threadId = 1;
    noisyCall.frameSerial = 7;
    noisyCall.functionIndex = 0;
    noisyCall.pc = 0;
    noisyCall.functionExpression = "select";
    noisyCall.argumentExpressions = {"\"#\"", "\"decoder noise\""};
    snapshot.calls.push_back(std::move(noisyCall));
    SegmentedCallRecord observedCall;
    observedCall.executionInstruction = 2;
    observedCall.threadId = 1;
    observedCall.frameSerial = 7;
    observedCall.functionIndex = 0;
    observedCall.pc = 1;
    observedCall.functionExpression = "print";
    observedCall.argumentExpressions = {"\"hello from runtime\""};
    snapshot.calls.push_back(std::move(observedCall));
    snapshot.nextInstructionCursor = 2;
    snapshot.nextCallCursor = 2;

    const ReassemblyDecompileResult segmented = decompileSegmentedSnapshot(snapshot, 3);
    if (!segmented.ok ||
        segmented.source.find("segment: 3") == std::string::npos ||
        segmented.source.find("__decompiled_slice_") == std::string::npos ||
        segmented.source.find("print(\"hello from runtime\")") == std::string::npos ||
        segmented.source.find("if false then") == std::string::npos ||
        segmented.source.find("high-signal behavior calls: 1") == std::string::npos ||
        segmented.source.find("High-signal observed behavior") == std::string::npos ||
        segmented.source.find("newly discovered instructions: 2") == std::string::npos ||
        segmented.source.find("T1/F7") == std::string::npos ||
        segmented.source.find("T1/F8") == std::string::npos ||
        segmented.source.find("__decompiled_slice_", segmented.source.find("__decompiled_slice_") + 1) != std::string::npos ||
        segmented.source.find("print(\"hello from runtime\")") > segmented.source.find("__decompiled_slice_") ||
        segmented.source.find("print(\"hello from runtime\")") >
            segmented.source.find("select(\"#\", \"decoder noise\")"))
    {
        std::cerr << segmented.error << '\n' << segmented.source << '\n';
        return 8;
    }

    SegmentedDecompileSnapshot commentFreeSnapshot = snapshot;
    commentFreeSnapshot.includeComments = false;
    const ReassemblyDecompileResult commentFreeSegment =
        decompileSegmentedSnapshot(commentFreeSnapshot, 3);
    const std::string compiledCommentFreeSegment = commentFreeSegment.ok
        ? Luau::compile(commentFreeSegment.source)
        : std::string{};
    if (!commentFreeSegment.ok ||
        commentFreeSegment.source.find("CustomLuau segmented") != std::string::npos ||
        commentFreeSegment.source.find("-- sequence") != std::string::npos ||
        commentFreeSegment.source.find("-- prototype:") != std::string::npos ||
        commentFreeSegment.source.find("High-signal observed behavior") != std::string::npos ||
        commentFreeSegment.source.find("print(\"hello from runtime\")") == std::string::npos ||
        compiledCommentFreeSegment.empty() || compiledCommentFreeSegment.front() == '\0')
    {
        std::cerr << "comment-free segmented report failed: "
                  << commentFreeSegment.error << '\n'
                  << commentFreeSegment.source << '\n';
        return 21;
    }

    const std::filesystem::path segmentedOutput =
        std::filesystem::temp_directory_path() / "custom-luau-decompiled-seg-3.lua";
    error.clear();
    if (!writeSegmentedDecompiledArtifact(snapshot, 3, segmentedOutput, error))
    {
        std::cerr << error << '\n';
        return 9;
    }
    std::ifstream segmentedStream(segmentedOutput, std::ios::binary);
    const std::string segmentedText(
        (std::istreambuf_iterator<char>(segmentedStream)),
        std::istreambuf_iterator<char>()
    );
    std::filesystem::remove(segmentedOutput, ignored);
    if (segmentedText != segmented.source)
        return 10;

    SegmentedDecompileSnapshot emptySnapshot;
    emptySnapshot.compiledBytecode = makeLuauBytecode();
    emptySnapshot.luauVersion = "0.731";
    emptySnapshot.chunkName = "@empty-segment-test";
    emptySnapshot.totalExecutedInstructions = 100;
    const ReassemblyDecompileResult emptySegment = decompileSegmentedSnapshot(emptySnapshot, 4);
    if (!emptySegment.ok ||
        emptySegment.source.find("segment: 4") == std::string::npos ||
        emptySegment.source.find("newly discovered instructions: 0") == std::string::npos ||
        emptySegment.source.find("No newly discovered instruction bodies were available") == std::string::npos)
    {
        std::cerr << emptySegment.error << '\n' << emptySegment.source << '\n';
        return 11;
    }

    snapshot.cumulative = true;
    snapshot.finalSnapshot = true;
    const ReassemblyDecompileResult finalSegment = decompileSegmentedSnapshot(snapshot, 5);
    if (!finalSegment.ok ||
        finalSegment.source.find("snapshot: final") == std::string::npos ||
        finalSegment.source.find("scope: cumulative") == std::string::npos ||
        finalSegment.source.find("all discovered executed instructions: 2") == std::string::npos ||
        finalSegment.source.find("all runtime calls observed: 2") == std::string::npos)
    {
        std::cerr << finalSegment.error << '\n' << finalSegment.source << '\n';
        return 15;
    }

    SegmentedDecompileSnapshot returnSliceSnapshot;
    returnSliceSnapshot.compiledBytecode = makeDynamicCallReturnLuauBytecode();
    returnSliceSnapshot.luauVersion = "0.731";
    returnSliceSnapshot.chunkName = "@segmented-return-syntax-test";
    returnSliceSnapshot.totalExecutedInstructions = 3;
    returnSliceSnapshot.instructions.push_back(
        {0, 1, 1, 1, 0, 0, 0, -1, abc(63, 0, 0, 0), 0, true}
    );
    returnSliceSnapshot.instructions.push_back(
        {1, 2, 1, 1, 0, 0, 1, -1, abc(21, 0, 0, 0), 0, true}
    );
    returnSliceSnapshot.instructions.push_back(
        {2, 3, 1, 1, 0, 0, 2, -1, abc(22, 0, 0, 0), 0, true}
    );
    const ReassemblyDecompileResult returnSlice =
        decompileSegmentedSnapshot(returnSliceSnapshot, 6);
    const std::string compiledReturnSlice =
        returnSlice.ok ? Luau::compile(returnSlice.source) : std::string{};
    if (!returnSlice.ok ||
        returnSlice.source.find("--[[return]] v0(") == std::string::npos ||
        compiledReturnSlice.empty() || compiledReturnSlice.front() == '\0')
    {
        std::cerr << "segmented CALL/RETURN inventory is not valid Luau: "
                  << returnSlice.error << '\n'
                  << (!returnSlice.ok ||
                      returnSlice.source.find("--[[return]] v0(") == std::string::npos
                        ? returnSlice.source
                        : compiledReturnSlice.size() > 1
                        ? compiledReturnSlice.substr(1)
                        : returnSlice.source)
                  << '\n';
        return 18;
    }

    medal::DecompileOptions fallbackOptions;
    fallbackOptions.format = medal::BytecodeFormat::Luau;
    fallbackOptions.luau_opcode_key = 1;
    fallbackOptions.include_banner = false;
    fallbackOptions.prefer_structured_control_flow = false;
    const medal::DecompileResult largeFallback =
        medal::decompile(makeLargeFallbackLuauBytecode(1200), fallbackOptions);
    if (!largeFallback.success || largeFallback.source.find("if __pc <=") == std::string::npos)
    {
        std::cerr << "large state-machine fallback was not bucketed\n";
        return 16;
    }
    if (!decompiledSourceUsesDispatcherScaffolding(largeFallback.source) ||
        decompiledSourceUsesDispatcherScaffolding("local value = 1\nprint(value)\n"))
    {
        std::cerr << "autonomous dispatcher replay policy was not detected correctly\n";
        return 19;
    }
    const std::string compiledFallback = Luau::compile(largeFallback.source);
    if (compiledFallback.empty() || compiledFallback.front() == '\0')
    {
        std::cerr << "large state-machine fallback is not valid Luau: "
                  << (compiledFallback.size() > 1 ? compiledFallback.substr(1) : std::string{"no compiler diagnostic"})
                  << '\n';
        return 17;
    }

    const std::string scopedFallbackBytecode = Luau::compile(
        "local values = {}\n"
        "values.answer = 42\n"
        "print(values.answer)\n",
        bytecodeCompileOptions
    );
    medal::DecompileOptions scopedFallbackOptions = fallbackOptions;
    scopedFallbackOptions.preserve_debug_names = true;
    const medal::DecompileResult scopedFallback = medal::decompile(
        std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(scopedFallbackBytecode.data()),
            scopedFallbackBytecode.size()
        ),
        scopedFallbackOptions
    );
    const std::size_t scopedDeclaration = scopedFallback.source.find("local v0");
    const std::size_t scopedDispatcher = scopedFallback.source.find("local __pc");
    if (!scopedFallback.success || scopedDeclaration == std::string::npos ||
        scopedDispatcher == std::string::npos || scopedDeclaration > scopedDispatcher ||
        scopedFallback.source.find("local values") != std::string::npos ||
        scopedFallback.source.find("v0.answer = v1") == std::string::npos)
    {
        std::cerr << "state-machine fallback did not preserve stable physical-register storage\n"
                  << scopedFallback.source << '\n';
        return 43;
    }

    const ReassemblyDecompileResult cancelledResult = decompileReassemblyContainer(
        container,
        [] { return true; }
    );
    if (cancelledResult.ok || !cancelledResult.cancelled)
        return 5;

    const std::filesystem::path cancelledOutput =
        std::filesystem::temp_directory_path() / "custom-luau-decompiled-cancelled-test.lua";
    {
        std::ofstream existing(cancelledOutput, std::ios::binary | std::ios::trunc);
        existing << "previous completed pass\n";
    }
    bool cancelled = false;
    error.clear();
    if (writeDecompiledArtifact(
            container,
            cancelledOutput,
            error,
            nullptr,
            [] { return true; },
            &cancelled
        ) || !cancelled)
    {
        return 6;
    }
    std::ifstream cancelledStream(cancelledOutput, std::ios::binary);
    const std::string cancelledText(
        (std::istreambuf_iterator<char>(cancelledStream)),
        std::istreambuf_iterator<char>()
    );
    std::filesystem::remove(cancelledOutput, ignored);
    if (cancelledText != "previous completed pass\n")
        return 7;

    std::cout << "CLRBIN-to-Medal decompiler and cancellation regressions passed\n";
    return 0;
}
