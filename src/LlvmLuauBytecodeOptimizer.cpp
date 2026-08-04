#include "LlvmLuauBytecodeOptimizer.hpp"

#include <Luau/Bytecode.h>
#include <Luau/BytecodeBuilder.h>
#include <Luau/BytecodeGraph.h>
#include <Luau/BytecodeUtils.h>
#include <Luau/Sccp.h>

#include <algorithm>
#include <bit>
#include <bitset>
#include <cstring>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace
{
class Reader
{
public:
    explicit Reader(std::span<const std::uint8_t> bytes)
        : bytes_(bytes)
    {
    }

    std::uint8_t u8()
    {
        require(1);
        return bytes_[offset_++];
    }

    std::uint32_t u32()
    {
        require(4);
        std::uint32_t value = 0;
        std::memcpy(&value, bytes_.data() + offset_, sizeof(value));
        offset_ += sizeof(value);
        return value;
    }

    std::uint32_t varUint()
    {
        std::uint32_t value = 0;
        unsigned shift = 0;
        for (unsigned index = 0; index < 5; ++index)
        {
            const std::uint8_t byte = u8();
            if (shift == 28 && (byte & 0xf0u) != 0)
                throw std::runtime_error("Luau bytecode varint exceeds 32 bits");
            value |= static_cast<std::uint32_t>(byte & 0x7fu) << shift;
            if ((byte & 0x80u) == 0)
                return value;
            shift += 7;
        }
        throw std::runtime_error("unterminated Luau bytecode varint");
    }

    std::uint64_t varUint64()
    {
        std::uint64_t value = 0;
        unsigned shift = 0;
        for (unsigned index = 0; index < 10; ++index)
        {
            const std::uint8_t byte = u8();
            if (shift == 63 && (byte & 0xfeu) != 0)
                throw std::runtime_error("Luau bytecode varint exceeds 64 bits");
            value |= static_cast<std::uint64_t>(byte & 0x7fu) << shift;
            if ((byte & 0x80u) == 0)
                return value;
            shift += 7;
        }
        throw std::runtime_error("unterminated Luau bytecode 64-bit varint");
    }

    void skip(std::uint64_t count)
    {
        if (count > std::numeric_limits<std::size_t>::max())
            throw std::runtime_error("Luau bytecode field is too large");
        require(static_cast<std::size_t>(count));
        offset_ += static_cast<std::size_t>(count);
    }

    std::string bytes(std::size_t count)
    {
        require(count);
        std::string result(
            reinterpret_cast<const char*>(bytes_.data() + offset_),
            count
        );
        offset_ += count;
        return result;
    }

    std::size_t offset() const noexcept
    {
        return offset_;
    }

    std::size_t size() const noexcept
    {
        return bytes_.size();
    }

    void seek(std::size_t offset)
    {
        if (offset > bytes_.size())
            throw std::runtime_error("Luau bytecode seek exceeds the input");
        offset_ = offset;
    }

private:
    void require(std::size_t count) const
    {
        if (count > bytes_.size() - offset_)
            throw std::runtime_error("truncated Luau bytecode");
    }

    std::span<const std::uint8_t> bytes_;
    std::size_t offset_ = 0;
};

void skipConstant(Reader& reader)
{
    switch (reader.u8())
    {
    case LBC_CONSTANT_NIL:
        return;
    case LBC_CONSTANT_BOOLEAN:
        reader.skip(1);
        return;
    case LBC_CONSTANT_NUMBER:
        reader.skip(sizeof(double));
        return;
    case LBC_CONSTANT_VECTOR:
        reader.skip(sizeof(float) * 4);
        return;
    case LBC_CONSTANT_VECTORD:
        reader.skip(sizeof(double) * 4);
        return;
    case LBC_CONSTANT_STRING:
    case LBC_CONSTANT_CLOSURE:
        (void)reader.varUint();
        return;
    case LBC_CONSTANT_IMPORT:
        reader.skip(sizeof(std::uint32_t));
        return;
    case LBC_CONSTANT_TABLE:
    {
        const std::uint32_t count = reader.varUint();
        for (std::uint32_t index = 0; index < count; ++index)
            (void)reader.varUint();
        return;
    }
    case LBC_CONSTANT_TABLE_WITH_CONSTANTS:
    {
        const std::uint32_t count = reader.varUint();
        for (std::uint32_t index = 0; index < count; ++index)
        {
            (void)reader.varUint();
            reader.skip(sizeof(std::int32_t));
        }
        return;
    }
    case LBC_CONSTANT_CLASS_SHAPE:
    {
        (void)reader.varUint();
        const std::uint32_t properties = reader.varUint();
        const std::uint32_t methods = reader.varUint();
        for (std::uint64_t index = 0;
             index < static_cast<std::uint64_t>(properties) + methods;
             ++index)
        {
            (void)reader.varUint();
        }
        return;
    }
    case LBC_CONSTANT_INTEGER:
        reader.skip(1);
        (void)reader.varUint64();
        return;
    default:
        throw std::runtime_error("unsupported constant in Luau bytecode");
    }
}

void skipFunction(Reader& reader, std::uint8_t version)
{
    reader.skip(4);
    std::uint8_t flags = 0;
    if (version >= 4)
        flags = reader.u8();

    if (version >= 4)
        reader.skip(reader.varUint());

    const std::uint32_t codeSize = reader.varUint();
    reader.skip(static_cast<std::uint64_t>(codeSize) * sizeof(std::uint32_t));

    const std::uint32_t constantCount = reader.varUint();
    for (std::uint32_t index = 0; index < constantCount; ++index)
        skipConstant(reader);

    const std::uint32_t childCount = reader.varUint();
    for (std::uint32_t index = 0; index < childCount; ++index)
        (void)reader.varUint();

    (void)reader.varUint();
    (void)reader.varUint();

    if (reader.u8() != 0)
    {
        const std::uint8_t lineGapLog2 = reader.u8();
        reader.skip(codeSize);
        const std::uint64_t intervals = codeSize == 0
            ? 0
            : ((static_cast<std::uint64_t>(codeSize) - 1) >> lineGapLog2) + 1;
        reader.skip(intervals * sizeof(std::int32_t));
    }

    if (reader.u8() != 0)
    {
        const std::uint32_t localCount = reader.varUint();
        for (std::uint32_t index = 0; index < localCount; ++index)
        {
            (void)reader.varUint();
            (void)reader.varUint();
            (void)reader.varUint();
            reader.skip(1);
        }
        const std::uint32_t upvalueCount = reader.varUint();
        for (std::uint32_t index = 0; index < upvalueCount; ++index)
            (void)reader.varUint();
    }

    if (version >= 11)
    {
        const std::uint32_t feedbackCount = reader.varUint();
        for (std::uint32_t index = 0; index < feedbackCount; ++index)
        {
            reader.skip(1);
            (void)reader.varUint();
        }
    }
    if (version >= 12 && (flags & LPF_INLINABLE) != 0)
        (void)reader.varUint64();
}

struct ParsedChunk
{
    std::vector<std::string> strings;
    std::vector<std::string> functions;
    std::uint32_t mainFunction = 0;
};

ParsedChunk parseChunk(std::span<const std::uint8_t> bytecode)
{
    Reader reader(bytecode);
    const std::uint8_t version = reader.u8();
    if (version == 0)
        throw std::runtime_error("Luau compiler returned error bytecode");
    if (version < 4 || version > LBC_VERSION_TARGET)
        throw std::runtime_error("unsupported Luau bytecode version " + std::to_string(version));

    const std::uint8_t typeVersion = reader.u8();
    const std::uint32_t stringCount = reader.varUint();
    ParsedChunk parsed;
    parsed.strings.reserve(stringCount);
    for (std::uint32_t index = 0; index < stringCount; ++index)
        parsed.strings.push_back(reader.bytes(reader.varUint()));

    if (typeVersion == 3)
    {
        while (reader.u8() != 0)
            (void)reader.varUint();
    }

    const std::uint32_t functionCount = reader.varUint();
    parsed.functions.reserve(functionCount);
    for (std::uint32_t index = 0; index < functionCount; ++index)
    {
        if (version >= 12)
        {
            const std::uint32_t size = reader.varUint();
            parsed.functions.push_back(reader.bytes(size));
        }
        else
        {
            const std::size_t begin = reader.offset();
            skipFunction(reader, version);
            const std::size_t end = reader.offset();
            parsed.functions.emplace_back(
                reinterpret_cast<const char*>(bytecode.data() + begin),
                end - begin
            );
        }
    }

    parsed.mainFunction = reader.varUint();
    if (parsed.mainFunction >= parsed.functions.size() || reader.offset() != reader.size())
        throw std::runtime_error("invalid Luau bytecode function table");
    return parsed;
}

std::optional<std::string> operandExpression(
    Luau::Bytecode::CompTimeBcFunction& function,
    Luau::Bytecode::BcOp operand,
    std::uint64_t instructionBase
)
{
    using namespace Luau::Bytecode;
    switch (operand.kind)
    {
    case BcOpKind::Inst:
        return "v" + std::to_string(instructionBase + operand.index);
    case BcOpKind::Imm:
    {
        const BcImm& immediate = function.immOp(operand);
        if (immediate.kind == BcImmKind::Boolean)
            return immediate.valueBoolean ? "true" : "false";
        if (immediate.kind == BcImmKind::Int)
            return std::to_string(immediate.valueInt);
        return std::nullopt;
    }
    case BcOpKind::VmConst:
    {
        const BcVmConst& constant = function.constOp(operand);
        std::ostringstream text;
        switch (constant.kind)
        {
        case BcVmConstKind::Nil:
            return "nil";
        case BcVmConstKind::Boolean:
            return constant.valueBoolean ? "true" : "false";
        case BcVmConstKind::Number:
            text << std::setprecision(17) << constant.valueNumber;
            return text.str();
        case BcVmConstKind::Integer:
            return std::to_string(constant.valueInteger);
        default:
            return std::nullopt;
        }
    }
    default:
        return std::nullopt;
    }
}

std::string llvmAssemblyForGraphs(
    std::vector<Luau::Bytecode::CompTimeBcFunction>& functions,
    std::uint32_t mainFunction,
    std::vector<std::string>& functionNames,
    const LlvmLuauProgressCallback& progressCallback
)
{
    using namespace Luau::Bytecode;
    constexpr std::uint64_t progressInterval = 100'000;
    std::uint64_t totalInstructions = 0;
    for (const CompTimeBcFunction& function : functions)
        totalInstructions += function.instructions.size();
    std::uint64_t processedInstructions = 0;
    std::uint64_t nextProgress = progressInterval;
    if (progressCallback)
        progressCallback("converting graph IR to LLVM trace input", 0, totalInstructions);

    std::ostringstream assembly;
    functionNames.assign(functions.size(), {});
    std::vector<int> functionDepth(functions.size(), -1);
    if (mainFunction < functionDepth.size())
        functionDepth[mainFunction] = 0;
    for (std::size_t pass = 0; pass < functions.size(); ++pass)
    {
        bool changed = false;
        for (std::size_t parent = 0; parent < functions.size(); ++parent)
        {
            if (functionDepth[parent] < 0)
                continue;
            for (const std::uint32_t child : functions[parent].protos)
            {
                if (child >= functionDepth.size())
                    continue;
                const int candidate = functionDepth[parent] + 1;
                if (functionDepth[child] < 0 || candidate < functionDepth[child])
                {
                    functionDepth[child] = candidate;
                    changed = true;
                }
            }
        }
        if (!changed)
            break;
    }
    for (int& depth : functionDepth)
        if (depth < 0)
            depth = 1;

    std::uint64_t instructionBase = 1;
    for (std::size_t functionIndex = 0; functionIndex < functions.size(); ++functionIndex)
    {
        CompTimeBcFunction& function = functions[functionIndex];
        std::string functionName;
        if (functionIndex == mainFunction)
            functionName = "main";
        else
        {
            const int innerDepth = std::max(0, functionDepth[functionIndex] - 1);
            for (int depth = 0; depth < innerDepth; ++depth)
                functionName += "inner_";
            functionName += "generated_" + std::to_string(functionIndex + 1);
        }
        functionNames[functionIndex] = functionName;
        assembly << "--!custom-luau-llvm-function " << functionName << ' '
                 << static_cast<unsigned>(function.numparams) << '\n';
        bool emittedFunctionValue = false;
        for (std::uint32_t index = 0; index < function.instructions.size(); ++index)
        {
            const BcInst& instruction = function.instructions[index];
            std::optional<std::string> expression;
            if ((instruction.op == LOP_LOADK || instruction.op == LOP_LOADKX ||
                 instruction.op == LOP_LOADN || instruction.op == LOP_LOADB ||
                 instruction.op == LOP_MOVE) && !instruction.ops.empty())
            {
                expression = operandExpression(function, instruction.ops[0], instructionBase);
            }
            else if ((instruction.op == LOP_ADD || instruction.op == LOP_SUB ||
                      instruction.op == LOP_MUL || instruction.op == LOP_DIV ||
                      instruction.op == LOP_MOD || instruction.op == LOP_POW ||
                      instruction.op == LOP_IDIV) && instruction.ops.size() >= 2)
            {
                const auto left = operandExpression(function, instruction.ops[0], instructionBase);
                const auto right = operandExpression(function, instruction.ops[1], instructionBase);
                if (left && right)
                {
                    const char* symbol = instruction.op == LOP_ADD ? "+" :
                        instruction.op == LOP_SUB ? "-" :
                        instruction.op == LOP_MUL ? "*" :
                        instruction.op == LOP_DIV ? "/" :
                        instruction.op == LOP_MOD ? "%" :
                        instruction.op == LOP_POW ? "^" : "//";
                    expression = "(" + *left + " " + symbol + " " + *right + ")";
                }
            }
            else if ((instruction.op == LOP_MINUS || instruction.op == LOP_NOT) &&
                     !instruction.ops.empty())
            {
                if (const auto value = operandExpression(function, instruction.ops[0], instructionBase))
                    expression = instruction.op == LOP_MINUS ? "-(" + *value + ")" : "not (" + *value + ")";
            }

            if (expression)
            {
                assembly << 'v' << instructionBase + index << " = " << *expression << '\n';
                emittedFunctionValue = true;
            }
            else if (instruction.op != LOP_NOP)
            {
                // Unsupported/dynamic bytecode is still part of this Lua
                // function's IR. Preserve an exact opaque identity through the
                // LLVM module as a side-effecting line barrier; otherwise a
                // closure containing only calls, tables, jumps, or returns
                // appears as an empty synthetic function and cannot be mapped
                // back to its prototype after optimization.
                assembly << "__luau_bytecode_f" << functionIndex
                         << "_i" << index
                         << "_op" << static_cast<unsigned>(instruction.op)
                         << "_argc" << instruction.ops.size() << '\n';
                emittedFunctionValue = true;
            }
            ++processedInstructions;
            if (progressCallback && processedInstructions >= nextProgress)
            {
                progressCallback(
                    "converting graph IR to LLVM trace input",
                    processedInstructions,
                    totalInstructions
                );
                nextProgress = processedInstructions + progressInterval;
            }
        }
        if (!emittedFunctionValue)
            assembly << 'v' << instructionBase << " = 0\n";
        instructionBase += function.instructions.size() + 1;
    }
    if (assembly.tellp() == std::streampos(0))
        assembly << "v1 = 0\n";
    if (progressCallback)
        progressCallback(
            "converting graph IR to LLVM trace input",
            totalInstructions,
            totalInstructions
        );
    return assembly.str();
}

bool removableDeadProducer(LuauOpcode opcode)
{
    switch (opcode)
    {
    case LOP_NOP:
    case LOP_LOADNIL:
    case LOP_LOADB:
    case LOP_LOADN:
    case LOP_LOADK:
    case LOP_LOADKX:
    case LOP_MOVE:
    case LOP_GETUPVAL:
        return true;
    default:
        return false;
    }
}

bool isAutonomousRequiredInstruction(LuauOpcode opcode)
{
    switch (opcode)
    {
    // Calls are the concrete roots of autonomous reconstruction. NAMECALL and
    // FASTCALL are kept with their CALL companion so lowering cannot change
    // how that already-approved boundary is resolved.
    case LOP_NAMECALL:
    case LOP_NAMECALLUDATA:
    case LOP_CALL:
    case LOP_CALLFB:
    case LOP_FASTCALL:
    case LOP_FASTCALL1:
    case LOP_FASTCALL2:
    case LOP_FASTCALL2K:
    case LOP_FASTCALL3:
    case LOP_NATIVECALL:

    // Writes can be externally observable through globals, upvalues, tables,
    // userdata, and class members even when their produced value is unused.
    case LOP_SETGLOBAL:
    case LOP_SETUPVAL:
    case LOP_CLOSEUPVALS:
    case LOP_SETTABLE:
    case LOP_SETTABLEKS:
    case LOP_SETTABLEN:
    case LOP_SETLIST:
    case LOP_SETUDATAKS:
    case LOP_NEWCLASSMEMBER:

    // Closure/frame construction and returns define function ownership and
    // lifetime.  Losing any of these sites recreates the earlier empty/flat
    // inner-function failure.
    case LOP_NEWCLOSURE:
    case LOP_DUPCLOSURE:
    case LOP_CAPTURE:
    case LOP_PREPVARARGS:
    case LOP_RETURN:

    // The autonomous contract retains lexical control markers even when SCCP
    // can resolve a reconstructed predicate.  These sites are what the final
    // decompiler uses to recover if/loop structure.
    case LOP_JUMP:
    case LOP_JUMPBACK:
    case LOP_JUMPIF:
    case LOP_JUMPIFNOT:
    case LOP_JUMPIFEQ:
    case LOP_JUMPIFLE:
    case LOP_JUMPIFLT:
    case LOP_JUMPIFNOTEQ:
    case LOP_JUMPIFNOTLE:
    case LOP_JUMPIFNOTLT:
    case LOP_JUMPX:
    case LOP_JUMPXEQKNIL:
    case LOP_JUMPXEQKB:
    case LOP_JUMPXEQKN:
    case LOP_JUMPXEQKS:
    case LOP_FORNPREP:
    case LOP_FORNLOOP:
    case LOP_FORGPREP:
    case LOP_FORGPREP_INEXT:
    case LOP_FORGPREP_NEXT:
    case LOP_FORGLOOP:
        return true;
    default:
        return false;
    }
}

bool autonomousInstructionSitesSurvived(
    const Luau::Bytecode::CompTimeBcFunction& function,
    std::span<const LuauOpcode> originalOpcodes
)
{
    using namespace Luau::Bytecode;
    std::vector<std::uint8_t> emitted(function.instructions.size(), 0);
    for (const BcBlock& block : function.blocks)
    {
        if ((block.flags & BcBlockFlag::Dead) != 0)
            continue;
        for (BcOp operation : block.ops)
        {
            if (operation.kind == BcOpKind::Inst && operation.index < emitted.size())
                emitted[operation.index] = 1;
        }
    }

    const std::size_t comparable = std::min(originalOpcodes.size(), function.instructions.size());
    for (std::size_t index = 0; index < originalOpcodes.size(); ++index)
    {
        const LuauOpcode original = originalOpcodes[index];
        if (!isAutonomousRequiredInstruction(original))
            continue;
        if (index >= comparable || emitted[index] == 0 || function.instructions[index].op != original)
            return false;
    }
    return true;
}

std::uint64_t eliminateDeadValueProducers(Luau::Bytecode::CompTimeBcFunction& function)
{
    using namespace Luau::Bytecode;
    std::vector<BcOp> pending;
    std::vector<std::uint8_t> removed(function.instructions.size(), 0);
    for (BcBlock& block : function.blocks)
    {
        if ((block.flags & BcBlockFlag::Dead) != 0)
            continue;
        for (BcOp operation : block.ops)
        {
            BcInst& instruction = function.instOp(operation);
            if (instruction.uses.empty() && removableDeadProducer(instruction.op))
                pending.push_back(operation);
        }
    }

    std::uint64_t removedCount = 0;
    while (!pending.empty())
    {
        const BcOp operation = pending.back();
        pending.pop_back();
        if (operation.kind != BcOpKind::Inst || operation.index >= removed.size() ||
            removed[operation.index] != 0)
        {
            continue;
        }

        BcInst& instruction = function.instOp(operation);
        if (!instruction.uses.empty() || !removableDeadProducer(instruction.op))
            continue;

        removed[operation.index] = 1;
        ++removedCount;
        const BcOps operands = instruction.ops;
        for (BcOp operand : operands)
        {
            function.eraseUse(operation, operand);
            if (operand.kind == BcOpKind::Inst && operand.index < removed.size() &&
                removed[operand.index] == 0)
            {
                BcInst& producer = function.instOp(operand);
                if (producer.uses.empty() && removableDeadProducer(producer.op))
                    pending.push_back(operand);
            }
        }
    }

    if (removedCount != 0)
    {
        for (BcBlock& block : function.blocks)
        {
            block.ops.remove_if([&](BcOp operation) {
                return operation.kind == BcOpKind::Inst &&
                    operation.index < removed.size() && removed[operation.index] != 0;
            });
        }
    }
    return removedCount;
}

struct FunctionCodeSpan
{
    std::size_t byteOffset = 0;
    std::uint32_t wordCount = 0;
    std::uint8_t maxStackSize = 0;
};

FunctionCodeSpan readFunctionCodeSpan(Reader& reader, std::uint8_t version)
{
    const std::uint8_t maxStackSize = reader.u8();
    reader.skip(3);
    std::uint8_t flags = 0;
    if (version >= 4)
        flags = reader.u8();
    if (version >= 4)
        reader.skip(reader.varUint());

    const std::uint32_t codeSize = reader.varUint();
    const std::size_t codeOffset = reader.offset();
    reader.skip(static_cast<std::uint64_t>(codeSize) * sizeof(std::uint32_t));

    const std::uint32_t constantCount = reader.varUint();
    for (std::uint32_t index = 0; index < constantCount; ++index)
        skipConstant(reader);

    const std::uint32_t childCount = reader.varUint();
    for (std::uint32_t index = 0; index < childCount; ++index)
        (void)reader.varUint();
    (void)reader.varUint();
    (void)reader.varUint();

    if (reader.u8() != 0)
    {
        const std::uint8_t lineGapLog2 = reader.u8();
        reader.skip(codeSize);
        const std::uint64_t intervals = codeSize == 0
            ? 0
            : ((static_cast<std::uint64_t>(codeSize) - 1) >> lineGapLog2) + 1;
        reader.skip(intervals * sizeof(std::int32_t));
    }
    if (reader.u8() != 0)
    {
        const std::uint32_t localCount = reader.varUint();
        for (std::uint32_t index = 0; index < localCount; ++index)
        {
            (void)reader.varUint();
            (void)reader.varUint();
            (void)reader.varUint();
            reader.skip(1);
        }
        const std::uint32_t upvalueCount = reader.varUint();
        for (std::uint32_t index = 0; index < upvalueCount; ++index)
            (void)reader.varUint();
    }
    if (version >= 11)
    {
        const std::uint32_t feedbackCount = reader.varUint();
        for (std::uint32_t index = 0; index < feedbackCount; ++index)
        {
            reader.skip(1);
            (void)reader.varUint();
        }
    }
    if (version >= 12 && (flags & LPF_INLINABLE) != 0)
        (void)reader.varUint64();
    return {codeOffset, codeSize, maxStackSize};
}

std::vector<FunctionCodeSpan> locateFunctionCode(
    std::span<const std::uint8_t> bytecode,
    std::uint8_t& version
)
{
    Reader reader(bytecode);
    version = reader.u8();
    if (version == 0 || version < 4 || version > LBC_VERSION_TARGET)
        throw std::runtime_error("unsupported Luau bytecode version for instruction slicing");
    const std::uint8_t typeVersion = reader.u8();
    const std::uint32_t stringCount = reader.varUint();
    for (std::uint32_t index = 0; index < stringCount; ++index)
        reader.skip(reader.varUint());
    if (typeVersion == 3)
    {
        while (reader.u8() != 0)
            (void)reader.varUint();
    }

    const std::uint32_t functionCount = reader.varUint();
    std::vector<FunctionCodeSpan> spans;
    spans.reserve(functionCount);
    for (std::uint32_t index = 0; index < functionCount; ++index)
    {
        if (version >= 12)
        {
            const std::uint32_t bytes = reader.varUint();
            const std::size_t functionOffset = reader.offset();
            if (bytes > reader.size() - functionOffset)
                throw std::runtime_error("truncated length-prefixed Luau function");
            Reader function(bytecode.subspan(functionOffset, bytes));
            FunctionCodeSpan span = readFunctionCodeSpan(function, version);
            if (function.offset() != function.size())
                throw std::runtime_error("invalid length-prefixed Luau function");
            span.byteOffset += functionOffset;
            spans.push_back(span);
            reader.skip(bytes);
        }
        else
        {
            spans.push_back(readFunctionCodeSpan(reader, version));
        }
    }
    (void)reader.varUint();
    if (reader.offset() != reader.size())
        throw std::runtime_error("invalid trailing data in Luau bytecode container");
    return spans;
}

bool isRewritableConditional(LuauOpcode opcode)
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

bool isRequiredFunctionStructuralInstruction(LuauOpcode opcode)
{
    // PREPVARARGS establishes the variadic frame layout before any ordinary
    // register producer executes. It has no value-result edge for the
    // autonomous history walker to select, but replacing it with NOP changes
    // VM frame semantics and can corrupt otherwise retained register values.
    return opcode == LOP_PREPVARARGS;
}

struct StaticRegisterUsage
{
    std::bitset<256> reads;
    std::bitset<256> writes;
};

StaticRegisterUsage staticRegisterUsage(
    std::span<const std::uint32_t> words,
    std::uint32_t pc,
    std::uint8_t maxStackSize
)
{
    StaticRegisterUsage usage;
    const std::uint32_t instruction = words[pc];
    const LuauOpcode opcode = static_cast<LuauOpcode>(LUAU_INSN_OP(instruction));
    const int a = LUAU_INSN_A(instruction);
    const int b = LUAU_INSN_B(instruction);
    const int c = LUAU_INSN_C(instruction);
    const std::uint32_t auxiliary = Luau::getOpLength(opcode) > 1 && pc + 1 < words.size()
        ? words[pc + 1]
        : 0;
    auto read = [&](int reg) {
        if (reg >= 0 && reg < maxStackSize)
            usage.reads.set(static_cast<std::size_t>(reg));
    };
    auto write = [&](int reg) {
        if (reg >= 0 && reg < maxStackSize)
            usage.writes.set(static_cast<std::size_t>(reg));
    };
    auto readRange = [&](int first, int count) {
        for (int index = 0; index < count; ++index)
            read(first + index);
    };
    auto writeRange = [&](int first, int count) {
        for (int index = 0; index < count; ++index)
            write(first + index);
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
        readRange(a, std::max(0, static_cast<int>(maxStackSize) - a)); break;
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
        const int arguments = b == 0
            ? std::max(0, static_cast<int>(maxStackSize) - a - 1)
            : std::max(0, b - 1);
        const int returns = c == 0
            ? std::max(0, static_cast<int>(maxStackSize) - a)
            : std::max(0, c - 1);
        read(a);
        readRange(a + 1, arguments);
        writeRange(a, returns);
        break;
    }
    case LOP_RETURN:
        readRange(a, b == 0
            ? std::max(0, static_cast<int>(maxStackSize) - a)
            : std::max(0, b - 1));
        break;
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
        read(a); readRange(b, c == 0
            ? std::max(0, static_cast<int>(maxStackSize) - b)
            : std::max(0, c - 1));
        break;
    case LOP_FORNPREP:
        read(a); read(a + 1); read(a + 2); break;
    case LOP_FORNLOOP:
        read(a); read(a + 1); read(a + 2); write(a + 2); break;
    case LOP_FORGPREP: case LOP_FORGPREP_INEXT: case LOP_FORGPREP_NEXT:
        read(a); read(a + 1); read(a + 2); write(a + 2); break;
    case LOP_FORGLOOP:
        read(a); read(a + 1); read(a + 2);
        writeRange(a + 2, std::max(1, static_cast<int>(auxiliary & 0xffu) + 1));
        break;
    case LOP_GETVARARGS:
        writeRange(a, b == 0
            ? std::max(0, static_cast<int>(maxStackSize) - a)
            : std::max(0, b - 1));
        break;
    case LOP_FASTCALL1:
        read(b); break;
    case LOP_FASTCALL2:
        read(b); read(static_cast<int>(auxiliary & 0xffu)); break;
    case LOP_FASTCALL2K:
        read(b); break;
    case LOP_FASTCALL3:
        read(b);
        read(static_cast<int>(LUAU_INSN_AUX_A(auxiliary)));
        read(static_cast<int>(LUAU_INSN_AUX_B(auxiliary)));
        break;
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
    return usage;
}

void closeSelectedBasicBlockDependencies(
    std::span<const std::uint32_t> words,
    std::uint8_t maxStackSize,
    std::unordered_set<std::uint32_t>& allowed
)
{
    if (words.empty())
        return;

    std::vector<std::uint32_t> instructionPcs;
    std::vector<std::uint32_t> blockStarts{0};
    for (std::uint32_t pc = 0; pc < words.size();)
    {
        instructionPcs.push_back(pc);
        const LuauOpcode opcode = static_cast<LuauOpcode>(LUAU_INSN_OP(words[pc]));
        const std::uint32_t length = static_cast<std::uint32_t>(Luau::getOpLength(opcode));
        const std::uint32_t next = pc + length;
        const int target = Luau::getJumpTarget(words[pc], pc);
        if (target >= 0 && static_cast<std::uint32_t>(target) < words.size())
            blockStarts.push_back(static_cast<std::uint32_t>(target));
        if ((target >= 0 || !Luau::isFallthrough(opcode)) && next < words.size())
            blockStarts.push_back(next);
        pc = next;
    }
    blockStarts.push_back(static_cast<std::uint32_t>(words.size()));
    std::sort(blockStarts.begin(), blockStarts.end());
    blockStarts.erase(std::unique(blockStarts.begin(), blockStarts.end()), blockStarts.end());

    for (std::size_t blockIndex = 0; blockIndex + 1 < blockStarts.size(); ++blockIndex)
    {
        const std::uint32_t begin = blockStarts[blockIndex];
        const std::uint32_t end = blockStarts[blockIndex + 1];
        const auto first = std::lower_bound(instructionPcs.begin(), instructionPcs.end(), begin);
        const auto last = std::lower_bound(instructionPcs.begin(), instructionPcs.end(), end);
        std::bitset<256> needed;
        for (auto iterator = last; iterator != first;)
        {
            --iterator;
            const std::uint32_t pc = *iterator;
            const StaticRegisterUsage usage = staticRegisterUsage(words, pc, maxStackSize);
            bool selected = allowed.contains(pc);
            if (!selected && (usage.writes & needed).any())
            {
                allowed.insert(pc);
                selected = true;
            }
            if (selected)
            {
                needed &= ~usage.writes;
                needed |= usage.reads;
            }
        }
    }
}
}

LuauBytecodeSliceResult sliceLuauBytecodeByLocations(
    std::span<const std::uint8_t> bytecode,
    std::span<const std::uint64_t> encodedLocations,
    std::span<const LuauObservedBranch> observedBranches,
    bool preserveObservedConditions
)
{
    LuauBytecodeSliceResult result;
    if (bytecode.empty())
    {
        result.error = "cannot slice an empty Luau bytecode container";
        return result;
    }

    try
    {
        std::uint8_t version = 0;
        const std::vector<FunctionCodeSpan> functions = locateFunctionCode(bytecode, version);
        (void)version;
        std::vector<std::unordered_set<std::uint32_t>> allowed(functions.size());
        std::vector<std::unordered_map<std::uint32_t, std::uint8_t>> branchOutcomes(functions.size());
        for (std::uint64_t encoded : encodedLocations)
        {
            const std::uint32_t function = static_cast<std::uint32_t>(encoded >> 32u);
            const std::uint32_t pc = static_cast<std::uint32_t>(encoded);
            if (function >= functions.size() || pc >= functions[function].wordCount)
            {
                result.error = "an allowed autonomous instruction points outside the Luau bytecode container";
                return result;
            }
            allowed[function].insert(pc);
        }
        for (const LuauObservedBranch& branch : observedBranches)
        {
            const std::uint32_t function = static_cast<std::uint32_t>(branch.encodedLocation >> 32u);
            const std::uint32_t pc = static_cast<std::uint32_t>(branch.encodedLocation);
            if (function >= functions.size() || pc >= functions[function].wordCount)
            {
                result.error = "an observed autonomous branch points outside the Luau bytecode container";
                return result;
            }
            std::uint8_t& flags = branchOutcomes[function][pc];
            if (branch.observedFallthrough)
                flags |= 1u;
            if (branch.observedTarget)
                flags |= 2u;
            if (preserveObservedConditions)
                allowed[function].insert(pc);
        }

        result.bytecode.assign(bytecode.begin(), bytecode.end());
        for (std::uint32_t functionIndex = 0; functionIndex < functions.size(); ++functionIndex)
        {
            const FunctionCodeSpan& span = functions[functionIndex];
            std::vector<std::uint32_t> words(span.wordCount);
            if (!words.empty())
            {
                std::memcpy(
                    words.data(),
                    bytecode.data() + span.byteOffset,
                    words.size() * sizeof(std::uint32_t)
                );
            }

            std::unordered_set<std::uint32_t> instructionStarts;
            std::uint32_t terminalReturn = std::numeric_limits<std::uint32_t>::max();
            for (std::uint32_t pc = 0; pc < words.size();)
            {
                instructionStarts.insert(pc);
                const LuauOpcode opcode = static_cast<LuauOpcode>(LUAU_INSN_OP(words[pc]));
                const int length = Luau::getOpLength(opcode);
                if (length <= 0 || static_cast<std::uint64_t>(pc) + length > words.size())
                    throw std::runtime_error("invalid instruction width in Luau bytecode container");
                if (opcode == LOP_RETURN)
                    terminalReturn = pc;
                pc += static_cast<std::uint32_t>(length);
            }
            for (std::uint32_t pc : allowed[functionIndex])
            {
                if (!instructionStarts.contains(pc))
                    throw std::runtime_error("an allowed instruction points at an auxiliary bytecode word");
            }
            for (const auto& [pc, flags] : branchOutcomes[functionIndex])
            {
                (void)flags;
                if (!instructionStarts.contains(pc) ||
                    !isRewritableConditional(static_cast<LuauOpcode>(LUAU_INSN_OP(words[pc]))))
                {
                    throw std::runtime_error("an observed branch does not point at a pure conditional instruction");
                }
            }

            // Add structural companions, then close register dependencies
            // within each basic block. The dynamic history remains the
            // authority across branches; this local closure prevents a newly
            // retained NAMECALL/CALL or closure setup from reading registers
            // whose immediately reaching producers were filtered out.
            while (true)
            {
                const std::size_t sizeBefore = allowed[functionIndex].size();
                std::vector<std::uint32_t> selected(
                    allowed[functionIndex].begin(), allowed[functionIndex].end());
                for (std::uint32_t pc : selected)
                {
                    const LuauOpcode opcode =
                        static_cast<LuauOpcode>(LUAU_INSN_OP(words[pc]));
                    if (opcode == LOP_NEWCLOSURE)
                    {
                        std::uint32_t next = pc +
                            static_cast<std::uint32_t>(Luau::getOpLength(opcode));
                        while (next < words.size() &&
                            LUAU_INSN_OP(words[next]) == LOP_CAPTURE)
                        {
                            allowed[functionIndex].insert(next);
                            next += static_cast<std::uint32_t>(
                                Luau::getOpLength(LOP_CAPTURE)
                            );
                        }
                    }
                    if (opcode == LOP_NAMECALL || opcode == LOP_NAMECALLUDATA)
                    {
                        const std::uint32_t call = pc +
                            static_cast<std::uint32_t>(Luau::getOpLength(opcode));
                        if (call < words.size() && instructionStarts.contains(call))
                        {
                            const LuauOpcode callOpcode =
                                static_cast<LuauOpcode>(LUAU_INSN_OP(words[call]));
                            if (callOpcode == LOP_CALL || callOpcode == LOP_CALLFB)
                                allowed[functionIndex].insert(call);
                        }
                    }
                    if (opcode == LOP_FASTCALL || opcode == LOP_FASTCALL1 ||
                        opcode == LOP_FASTCALL2 || opcode == LOP_FASTCALL2K ||
                        opcode == LOP_FASTCALL3)
                    {
                        const std::uint32_t fallback =
                            pc + 1u + LUAU_INSN_C(words[pc]);
                        if (fallback < words.size() &&
                            instructionStarts.contains(fallback))
                        {
                            allowed[functionIndex].insert(fallback);
                        }
                    }
                }
                closeSelectedBasicBlockDependencies(
                    words,
                    span.maxStackSize,
                    allowed[functionIndex]
                );
                if (allowed[functionIndex].size() == sizeBefore)
                    break;
            }

            // Exact execution slices traditionally concretize single-outcome
            // predicates so a filtered path cannot become reachable. A
            // structured autonomous survivor instead retains the original
            // predicate: it is a lexical/control-flow marker and its register
            // producers were closed above just like any other selected use.
            if (!preserveObservedConditions)
            {
                for (const auto& [pc, flags] : branchOutcomes[functionIndex])
                {
                    if (flags == 1u)
                    {
                        const LuauOpcode opcode = static_cast<LuauOpcode>(LUAU_INSN_OP(words[pc]));
                        const std::uint32_t length = static_cast<std::uint32_t>(Luau::getOpLength(opcode));
                        allowed[functionIndex].erase(pc);
                        for (std::uint32_t word = 0; word < length; ++word)
                            words[pc + word] = static_cast<std::uint32_t>(LOP_NOP);
                    }
                    else if (flags == 2u)
                    {
                        const LuauOpcode opcode = static_cast<LuauOpcode>(LUAU_INSN_OP(words[pc]));
                        const std::uint32_t length = static_cast<std::uint32_t>(Luau::getOpLength(opcode));
                        const std::int32_t displacement = LUAU_INSN_D(words[pc]);
                        words[pc] = static_cast<std::uint32_t>(LOP_JUMP) |
                            (static_cast<std::uint32_t>(static_cast<std::uint16_t>(displacement)) << 16u);
                        for (std::uint32_t word = 1; word < length; ++word)
                            words[pc + word] = static_cast<std::uint32_t>(LOP_NOP);
                        allowed[functionIndex].insert(pc);
                    }
                }
            }

            for (std::uint32_t pc = 0; pc < words.size();)
            {
                const LuauOpcode opcode = static_cast<LuauOpcode>(LUAU_INSN_OP(words[pc]));
                const std::uint32_t length = static_cast<std::uint32_t>(Luau::getOpLength(opcode));
                // Preserve the function's final RETURN as a verifier/safety
                // terminator, but do not retain every earlier RETURN. An
                // unexecuted early return is ordinary filtered control flow;
                // keeping it can terminate a path whose guarding branch was
                // removed from the survivor graph.
                const bool keep = allowed[functionIndex].contains(pc) ||
                    pc == terminalReturn || isRequiredFunctionStructuralInstruction(opcode);
                if (keep)
                    ++result.retainedInstructions;
                else
                {
                    ++result.removedInstructions;
                    for (std::uint32_t word = 0; word < length; ++word)
                        words[pc + word] = static_cast<std::uint32_t>(LOP_NOP);
                }
                pc += length;
            }
            if (!words.empty())
            {
                std::memcpy(
                    result.bytecode.data() + span.byteOffset,
                    words.data(),
                    words.size() * sizeof(std::uint32_t)
                );
            }
        }
        result.ok = true;
        return result;
    }
    catch (const std::exception& exception)
    {
        result.error = exception.what();
        result.bytecode.clear();
        return result;
    }
}

LuauBytecodeSliceResult sliceLuauBytecodeByFunctions(
    std::span<const std::uint8_t> bytecode,
    std::span<const std::uint64_t> encodedLocations
)
{
    LuauBytecodeSliceResult result;
    if (bytecode.empty())
    {
        result.error = "cannot slice an empty Luau bytecode container";
        return result;
    }

    try
    {
        std::uint8_t version = 0;
        const std::vector<FunctionCodeSpan> functions = locateFunctionCode(bytecode, version);
        (void)version;
        std::vector<bool> retainedFunctions(functions.size(), false);
        std::vector<std::vector<std::uint32_t>> selectedPcs(functions.size());
        for (std::uint64_t encoded : encodedLocations)
        {
            const std::uint32_t function = static_cast<std::uint32_t>(encoded >> 32u);
            const std::uint32_t pc = static_cast<std::uint32_t>(encoded);
            if (function >= functions.size() || pc >= functions[function].wordCount)
            {
                result.error = "an allowed autonomous instruction points outside the Luau bytecode container";
                return result;
            }
            retainedFunctions[function] = true;
            selectedPcs[function].push_back(pc);
        }

        result.bytecode.assign(bytecode.begin(), bytecode.end());
        for (std::uint32_t functionIndex = 0; functionIndex < functions.size(); ++functionIndex)
        {
            const FunctionCodeSpan& span = functions[functionIndex];
            std::vector<std::uint32_t> words(span.wordCount);
            if (!words.empty())
            {
                std::memcpy(
                    words.data(),
                    bytecode.data() + span.byteOffset,
                    words.size() * sizeof(std::uint32_t)
                );
            }

            std::unordered_set<std::uint32_t> instructionStarts;
            std::uint32_t terminalReturn = std::numeric_limits<std::uint32_t>::max();
            for (std::uint32_t pc = 0; pc < words.size();)
            {
                instructionStarts.insert(pc);
                const LuauOpcode opcode = static_cast<LuauOpcode>(LUAU_INSN_OP(words[pc]));
                const int length = Luau::getOpLength(opcode);
                if (length <= 0 || static_cast<std::uint64_t>(pc) + length > words.size())
                    throw std::runtime_error("invalid instruction width in Luau bytecode container");
                if (opcode == LOP_RETURN)
                    terminalReturn = pc;
                pc += static_cast<std::uint32_t>(length);
            }
            for (std::uint32_t pc : selectedPcs[functionIndex])
            {
                if (!instructionStarts.contains(pc))
                    throw std::runtime_error("an allowed instruction points at an auxiliary bytecode word");
            }

            for (std::uint32_t pc = 0; pc < words.size();)
            {
                const LuauOpcode opcode = static_cast<LuauOpcode>(LUAU_INSN_OP(words[pc]));
                const std::uint32_t length = static_cast<std::uint32_t>(Luau::getOpLength(opcode));
                const bool keep = retainedFunctions[functionIndex] || pc == terminalReturn;
                if (keep)
                    ++result.retainedInstructions;
                else
                {
                    ++result.removedInstructions;
                    for (std::uint32_t word = 0; word < length; ++word)
                        words[pc + word] = static_cast<std::uint32_t>(LOP_NOP);
                }
                pc += length;
            }
            if (!words.empty())
            {
                std::memcpy(
                    result.bytecode.data() + span.byteOffset,
                    words.data(),
                    words.size() * sizeof(std::uint32_t)
                );
            }
        }
        result.ok = true;
        return result;
    }
    catch (const std::exception& exception)
    {
        result.error = exception.what();
        result.bytecode.clear();
        return result;
    }
}

LlvmLuauBytecodeOptimizationResult optimizeLuauBytecodeWithLlvm(
    std::span<const std::uint8_t> bytecode,
    const std::function<bool()>& cancellationRequested,
    const LlvmLuauProgressCallback& progressCallback,
    LlvmLuauBytecodeOptimizationOptions options
)
{
    LlvmLuauBytecodeOptimizationResult result;
    result.bytecodeStats.inputBytes = bytecode.size();
    if (cancellationRequested && cancellationRequested())
    {
        result.cancelled = true;
        result.error = "LLVM bytecode optimization cancelled";
        return result;
    }

    std::string stage = "parsing the Luau bytecode container";
    try
    {
        if (progressCallback)
            progressCallback(stage, 0, 1);
        ParsedChunk parsed = parseChunk(bytecode);
        if (progressCallback)
            progressCallback(stage, 1, 1);
        std::vector<std::string_view> stringViews;
        stringViews.reserve(parsed.strings.size());
        for (const std::string& string : parsed.strings)
            stringViews.push_back(string);

        std::vector<Luau::Bytecode::CompTimeBcFunction> functions;
        functions.reserve(parsed.functions.size());
        if (progressCallback)
            progressCallback("lifting Luau bytecode functions into graph IR", 0, parsed.functions.size());
        for (std::size_t functionIndex = 0;
             functionIndex < parsed.functions.size();
             ++functionIndex)
        {
            stage = "lifting Luau bytecode function " +
                std::to_string(functionIndex) + " into graph IR";
            std::string& functionBytes = parsed.functions[functionIndex];
            std::optional<Luau::Bytecode::CompTimeBcFunction> function =
                Luau::Bytecode::fromFunctionBytecode(functionBytes, stringViews);
            if (!function)
            {
                std::ostringstream message;
                message << "unable to convert Luau bytecode function "
                        << functionIndex << " of " << parsed.functions.size()
                        << " into graph IR (serialized function size "
                        << functionBytes.size() << " bytes)";
                result.error = message.str();
                return result;
            }
            result.bytecodeStats.graphInstructionCount += function->instructions.size();
            functions.push_back(std::move(*function));
            if (progressCallback &&
                ((functionIndex + 1) % 64 == 0 || functionIndex + 1 == parsed.functions.size()))
            {
                progressCallback(
                    "lifting Luau bytecode functions into graph IR",
                    functionIndex + 1,
                    parsed.functions.size()
                );
            }
        }
        result.bytecodeStats.functionCount = functions.size();

        stage = "optimizing the lifted bytecode graph IR with LLVM";
        LlvmLuauOptimizationOptions llvmOptions;
        llvmOptions.optimizeTableMemory = false;
        llvmOptions.progressCallback = progressCallback;
        std::vector<std::string> llvmFunctionNames;
        LlvmLuauOptimizationResult llvm = optimizeLuauAssemblyWithLlvm(
            llvmAssemblyForGraphs(
                functions,
                parsed.mainFunction,
                llvmFunctionNames,
                progressCallback
            ),
            cancellationRequested,
            std::move(llvmOptions)
        );
        if (!llvm.ok)
        {
            result.cancelled = llvm.cancelled;
            result.error = llvm.error.empty()
                ? "LLVM rejected the Luau bytecode graph IR"
                : std::move(llvm.error);
            return result;
        }
        std::unordered_map<std::string_view, std::size_t> llvmFunctionIndices;
        llvmFunctionIndices.reserve(llvmFunctionNames.size());
        for (std::size_t index = 0; index < llvmFunctionNames.size(); ++index)
            llvmFunctionIndices.emplace(llvmFunctionNames[index], index);
        std::vector<std::uint8_t> llvmFunctionMapped(functions.size(), 0);
        std::istringstream optimizedIrTrace(llvm.source);
        std::string optimizedIrLine;
        constexpr std::string_view functionMarker =
            "--!custom-luau-llvm-function ";
        while (std::getline(optimizedIrTrace, optimizedIrLine))
        {
            const std::string_view line = optimizedIrLine;
            if (!line.starts_with(functionMarker))
                continue;
            const std::string_view descriptor = line.substr(functionMarker.size());
            const std::size_t separator = descriptor.find(' ');
            const std::string_view name = descriptor.substr(0, separator);
            if (const auto found = llvmFunctionIndices.find(name);
                found != llvmFunctionIndices.end())
            {
                llvmFunctionMapped[found->second] = 1;
            }
        }
        result.bytecodeStats.llvmMappedFunctionCount =
            static_cast<std::uint64_t>(std::count(
                llvmFunctionMapped.begin(), llvmFunctionMapped.end(), std::uint8_t{1}));
        if (result.bytecodeStats.llvmMappedFunctionCount != functions.size())
        {
            result.error = "LLVM-to-Luau mapping lost one or more function/prototype boundaries";
            return result;
        }
        result.llvmLibrary = std::move(llvm.llvmLibrary);
        result.llvmStats = llvm.stats;

        std::vector<std::uint64_t> rewrittenByFunction(functions.size(), 0);
        std::vector<std::uint8_t> retainedWithoutGraphRewrite(functions.size(), 0);
        std::uint64_t processedGraphInstructions = 0;
        if (progressCallback)
            progressCallback(
                "folding constants and dead graph producers",
                0,
                result.bytecodeStats.graphInstructionCount
            );
        for (std::size_t functionIndex = 0;
             functionIndex < functions.size();
             ++functionIndex)
        {
            stage = "folding constants in graph IR function " +
                std::to_string(functionIndex);
            Luau::Bytecode::CompTimeBcFunction& function = functions[functionIndex];
            std::vector<LuauOpcode> before;
            before.reserve(function.instructions.size());
            bool sparseControlFlow = false;
            for (const Luau::Bytecode::BcInst& instruction : function.instructions)
            {
                before.push_back(instruction.op);
                sparseControlFlow = sparseControlFlow || instruction.op == LOP_NOP;
            }

            // Autonomous slicing deliberately leaves NOP holes while retaining
            // original PCs and jump displacements. Luau's SCCP/dead-producer
            // passes assume an ordinary compiler-produced graph; mutating a
            // sparse graph can remove open-call/upvalue state or turn a finite
            // path into a loop. It still completes the required graph-IR ->
            // LLVM -> Luau bytecode round trip, but only applies graph mutation
            // to complete functions where those assumptions hold.
            //
            // Upstream SCCP also becomes prohibitively expensive on a synthetic
            // multi-million-instruction survivor with more constants than its
            // compact K opcodes can encode. Such a rewrite is guaranteed to be
            // rejected by the preflight below and replaced with the original
            // graph. Retain it up front after LLVM has processed the complete
            // trace, instead of spending minutes computing a discarded result.
            constexpr std::size_t maxLocalSccpInstructions = 1'000'000;
            constexpr std::size_t compactConstantLimit = 256;
            const bool guaranteedEncodingPressure =
                function.instructions.size() > maxLocalSccpInstructions &&
                function.constants.size() > compactConstantLimit;
            if (!sparseControlFlow && !guaranteedEncodingPressure)
            {
                Luau::Bytecode::BcVmConstImpl constants(function);
                Luau::Bytecode::foldConstants(function, constants);
                rewrittenByFunction[functionIndex] += eliminateDeadValueProducers(function);
            }
            else if (guaranteedEncodingPressure)
            {
                retainedWithoutGraphRewrite[functionIndex] = 1;
                ++result.bytecodeStats.fallbackFunctions;
                if (progressCallback)
                    progressCallback(
                        "retaining oversized constant-pressure graph without local SCCP",
                        functionIndex + 1,
                        functions.size()
                    );
            }

            if (options.preserveAutonomousSites &&
                !autonomousInstructionSitesSurvived(function, before))
            {
                std::optional<Luau::Bytecode::CompTimeBcFunction> original =
                    Luau::Bytecode::fromFunctionBytecode(
                        parsed.functions[functionIndex],
                        stringViews
                    );
                if (!original)
                {
                    result.error = "unable to restore autonomous instruction sites in graph IR function " +
                        std::to_string(functionIndex) + " of " +
                        std::to_string(functions.size());
                    return result;
                }
                function = std::move(*original);
                rewrittenByFunction[functionIndex] = 0;
                if (!retainedWithoutGraphRewrite[functionIndex])
                {
                    retainedWithoutGraphRewrite[functionIndex] = 1;
                    ++result.bytecodeStats.fallbackFunctions;
                }
                if (progressCallback)
                    progressCallback(
                        "retaining autonomous effect/control sites rejected by SCCP",
                        functionIndex + 1,
                        functions.size()
                    );
            }
            const std::size_t comparable = std::min(before.size(), function.instructions.size());
            for (std::size_t index = 0; index < comparable; ++index)
                if (before[index] != function.instructions[index].op)
                    ++rewrittenByFunction[functionIndex];
            processedGraphInstructions += function.instructions.size();
            if (progressCallback &&
                (processedGraphInstructions == result.bytecodeStats.graphInstructionCount ||
                 function.instructions.size() >= 100'000 ||
                 (functionIndex + 1) % 64 == 0))
            {
                progressCallback(
                    "folding constants and dead graph producers",
                    processedGraphInstructions,
                    result.bytecodeStats.graphInstructionCount
                );
            }
        }

        // Graph constant folding can legally discover a value whose constant
        // id is too large for the compact opcode selected by upstream SCCP.
        // The graph is semantically valid, but Luau's serializer then refuses
        // to encode that individual function.  Preflight each function before
        // appending it to the shared builder (which cannot roll back a failed
        // beginFunction), and retain the exact unmutated graph for only the
        // affected function.  LLVM has still processed the complete lifted IR;
        // this merely declines an unsafe local graph rewrite.
        if (progressCallback)
            progressCallback("preflighting graph IR bytecode encoding", 0, functions.size());
        for (std::size_t functionIndex = 0;
             functionIndex < functions.size();
             ++functionIndex)
        {
            if (Luau::Bytecode::toFunctionBytecode(functions[functionIndex]).empty())
            {
                std::optional<Luau::Bytecode::CompTimeBcFunction> original =
                    Luau::Bytecode::fromFunctionBytecode(
                        parsed.functions[functionIndex],
                        stringViews
                    );
                if (!original || Luau::Bytecode::toFunctionBytecode(*original).empty())
                {
                    result.error = "unable to lower either the optimized or original graph IR function " +
                        std::to_string(functionIndex) + " of " +
                        std::to_string(functions.size()) + " into Luau bytecode";
                    return result;
                }

                functions[functionIndex] = std::move(*original);
                rewrittenByFunction[functionIndex] = 0;
                if (!retainedWithoutGraphRewrite[functionIndex])
                    ++result.bytecodeStats.fallbackFunctions;
            }
            if (progressCallback &&
                ((functionIndex + 1) % 64 == 0 || functionIndex + 1 == functions.size()))
            {
                progressCallback(
                    "preflighting graph IR bytecode encoding",
                    functionIndex + 1,
                    functions.size()
                );
            }
        }

        if (progressCallback)
            progressCallback("preflighting graph IR bytecode encoding", functions.size(), functions.size());

        for (const std::uint64_t rewritten : rewrittenByFunction)
            result.bytecodeStats.rewrittenInstructions += rewritten;

        Luau::BytecodeBuilder builder;
        if (progressCallback)
            progressCallback("lowering graph IR functions to Luau bytecode", 0, functions.size());
        for (std::size_t functionIndex = 0;
             functionIndex < functions.size();
             ++functionIndex)
        {
            stage = "lowering graph IR function " +
                std::to_string(functionIndex) + " into Luau bytecode";
            Luau::Bytecode::CompTimeBcFunction& function = functions[functionIndex];
            if (Luau::Bytecode::toFunctionBytecode(builder, function).empty())
            {
                result.error = "unable to lower optimized graph IR function " +
                    std::to_string(functionIndex) + " of " +
                    std::to_string(functions.size()) + " into Luau bytecode";
                return result;
            }
            if (progressCallback &&
                ((functionIndex + 1) % 64 == 0 || functionIndex + 1 == functions.size()))
            {
                progressCallback(
                    "lowering graph IR functions to Luau bytecode",
                    functionIndex + 1,
                    functions.size()
                );
            }
        }
        stage = "serializing optimized Luau bytecode";
        if (progressCallback)
            progressCallback(stage, 0, 1);
        builder.setMainFunction(parsed.mainFunction);
        builder.finalize();
        const std::string& optimized = builder.getBytecode();
        if (optimized.empty() || optimized.front() == '\0')
        {
            result.error = "optimized Luau bytecode serialization failed";
            return result;
        }
        result.bytecode.assign(optimized.begin(), optimized.end());
        result.bytecodeStats.outputBytes = result.bytecode.size();
        result.ok = true;
        if (progressCallback)
            progressCallback(stage, 1, 1);
        return result;
    }
    catch (const std::exception& exception)
    {
        result.error = stage + ": " + exception.what();
        return result;
    }
}
