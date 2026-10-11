// A port of Medal's luau-lifter/src/lifter.rs: one prototype's bytecode into
// a graph of blocks of statements. Registers become one local per register
// (SSA construction splits them later); every statement records the
// instructions it came from, which is what naming reads debug names through.
#include "Decompiler.hpp"

#include <algorithm>
#include <map>
#include <unordered_map>

namespace medal
{

namespace
{

using luau::BytecodeFunction;
using luau::Constant;
using luau::Encoding;
using luau::Instruction;
using luau::OpCode;
using cfg::BlockEdge;
using cfg::BranchType;
using cfg::OriginSet;

const luau::DebugLocal* wholeFunctionDebugLocal(const std::vector<luau::DebugLocal>& locals, std::size_t reg, std::size_t instructionCount)
{
    const luau::DebugLocal* found = nullptr;
    for (const luau::DebugLocal& local : locals)
    {
        if (local.reg != reg || local.startPc != 0 || local.endPc != instructionCount || local.startPc >= local.endPc)
            continue;
        if (found)
            return nullptr;
        found = &local;
    }
    return found;
}

bool isTerminator(const Instruction& instruction)
{
    switch (instruction.op)
    {
    case OpCode::RETURN:
        return true;
    case OpCode::LOADB:
        return instruction.c != 0;
    case OpCode::JUMP:
    case OpCode::JUMPBACK:
    case OpCode::CMPPROTO:
    case OpCode::JUMPIF:
    case OpCode::JUMPIFNOT:
    case OpCode::JUMPIFEQ:
    case OpCode::JUMPIFLE:
    case OpCode::JUMPIFLT:
    case OpCode::JUMPIFNOTEQ:
    case OpCode::JUMPIFNOTLE:
    case OpCode::JUMPIFNOTLT:
    case OpCode::JUMPXEQKNIL:
    case OpCode::JUMPXEQKB:
    case OpCode::JUMPXEQKN:
    case OpCode::JUMPXEQKS:
    case OpCode::FORNPREP:
    case OpCode::FORNLOOP:
    case OpCode::FORGPREP:
    case OpCode::FORGLOOP:
    case OpCode::FORGPREP_INEXT:
    case OpCode::FORGPREP_NEXT:
    case OpCode::JUMPX:
        return true;
    default:
        return false;
    }
}

class Lifter
{
public:
    Lifter(const luau::Chunk& chunk, std::size_t functionId)
        : chunk_(chunk)
        , id_(functionId)
        , proto_(chunk.functions.at(functionId))
        , function_(functionId)
    {
    }

    LiftedFunction lift()
    {
        liftFunction();
        LiftedFunction out;
        out.function = std::move(function_);
        out.upvalues = std::move(upvalues_);
        out.children = std::move(children_);
        return out;
    }

private:
    const luau::Chunk& chunk_;
    std::size_t id_;
    const BytecodeFunction& proto_;
    cfg::Function function_;
    std::map<std::size_t, NodeIndex> blocks_;
    std::vector<std::pair<FunctionPtr, std::size_t>> children_;
    std::unordered_map<std::size_t, RcLocal> registers_;
    std::unordered_map<std::size_t, Literal> constants_;
    std::vector<RcLocal> upvalues_;

    [[noreturn]] void error(std::optional<std::size_t> instruction, const char* invariant, std::string detail) const
    {
        throw DecompileError(DecompilePhase::Lift, id_, instruction, invariant, std::move(detail));
    }

    std::size_t instructionCount() const { return proto_.instructions.size(); }

    RcLocal upvalue(std::uint8_t index, std::size_t instruction) const
    {
        if (index >= upvalues_.size())
            error(instruction, "upvalue index within declared upvalues",
                "instruction references upvalue index " + std::to_string(index) + " but the prototype declares " +
                    std::to_string(upvalues_.size()) + " upvalue(s)");
        return upvalues_[index];
    }

    std::size_t jumpTarget(std::size_t base, std::int64_t offset, std::size_t instruction) const
    {
        const std::int64_t target = static_cast<std::int64_t>(base) + offset;
        if (target < 0 || static_cast<std::size_t>(target) > instructionCount())
            error(instruction, "jump target within instruction stream",
                "branch offset " + std::to_string(offset) + " from instruction " + std::to_string(base) + " does not land within 0..=" +
                    std::to_string(instructionCount()));
        return static_cast<std::size_t>(target);
    }

    void ensureBlock(std::size_t start)
    {
        if (!blocks_.count(start))
            blocks_.emplace(start, function_.newBlock());
    }

    NodeIndex blockToNode(std::size_t instruction) const
    {
        const auto it = blocks_.find(instruction);
        if (it == blocks_.end())
            error(std::nullopt, "resolved block for instruction index",
                "instruction index " + std::to_string(instruction) + " was not discovered as a block boundary");
        return it->second;
    }

    // the block a branch lands on, relative to the instruction after it
    NodeIndex branchNode(std::size_t pc, std::int64_t offset) const
    {
        const std::int64_t target = static_cast<std::int64_t>(pc) + 1 + offset;
        if (target < 0)
            error(pc, "jump target within instruction stream", "branch lands before the first instruction");
        return blockToNode(static_cast<std::size_t>(target));
    }

    std::optional<std::string> debugName(std::size_t stringIndex) const
    {
        if (stringIndex == 0 || stringIndex > chunk_.stringTable.size())
            return std::nullopt;
        const std::string& bytes = chunk_.stringTable[stringIndex - 1];
        if (!isValidIdentifier(bytes))
            return std::nullopt;
        return bytes;
    }

    RcLocal registerLocal(std::size_t index)
    {
        if (const auto it = registers_.find(index); it != registers_.end())
            return it->second;
        std::optional<std::string> name;
        if (const luau::DebugLocal* local = wholeFunctionDebugLocal(proto_.debugLocals, index, instructionCount()))
            name = debugName(local->name);
        RcLocal local = RcLocal::fresh(std::move(name));
        std::vector<cfg::DebugLifetime> lifetimes;
        for (const luau::DebugLocal& debugLocal : proto_.debugLocals)
        {
            if (debugLocal.reg != index || debugLocal.name == 0 || debugLocal.name > chunk_.stringTable.size())
                continue;
            lifetimes.push_back(cfg::DebugLifetime{chunk_.stringTable[debugLocal.name - 1], debugLocal.startPc, debugLocal.endPc});
        }
        function_.setRegisterFamily(local, cfg::RegisterFamily(id_, index, std::move(lifetimes)));
        registers_.emplace(index, local);
        return local;
    }

    RValue reg(std::size_t index) { return RValue(registerLocal(index)); }
    LValue regL(std::size_t index) { return LValue(registerLocal(index)); }

    const Constant& rawConstant(std::size_t index, std::size_t instruction) const
    {
        if (index >= proto_.constants.size())
            error(instruction, "constant index within declared constants",
                "instruction references constant index " + std::to_string(index) + " but the prototype declares " +
                    std::to_string(proto_.constants.size()) + " constant(s)");
        return proto_.constants[index];
    }

    const std::string& stringTableEntry(std::size_t stringIndex, std::size_t instruction) const
    {
        if (stringIndex == 0 || stringIndex > chunk_.stringTable.size())
            error(instruction, "string table index within declared strings",
                "instruction references string index " + std::to_string(stringIndex) + " but the string table declares " +
                    std::to_string(chunk_.stringTable.size()) + " entr(ies)");
        return chunk_.stringTable[stringIndex - 1];
    }

    Literal constant(std::size_t index, std::size_t instruction)
    {
        if (const auto it = constants_.find(index); it != constants_.end())
            return it->second;
        const Constant& raw = rawConstant(index, instruction);
        Literal literal;
        switch (raw.kind)
        {
        case Constant::Kind::Nil:
            literal = Literal::nil();
            break;
        case Constant::Kind::Boolean:
            literal = Literal::fromBool(raw.boolean);
            break;
        case Constant::Kind::Number:
            literal = Literal::fromNumber(raw.number);
            break;
        case Constant::Kind::Integer:
            literal = Literal::fromInteger(raw.integer);
            break;
        case Constant::Kind::String:
            literal = Literal::fromString(stringTableEntry(raw.index, instruction));
            break;
        case Constant::Kind::VectorF:
            literal = Literal::fromVector(raw.vectorF[0], raw.vectorF[1], raw.vectorF[2]);
            break;
        case Constant::Kind::VectorD:
            literal = Literal::fromVectorD(raw.vectorD[0], raw.vectorD[1], raw.vectorD[2]);
            break;
        default:
            error(instruction, "constant kind supported at this operand",
                "constant index " + std::to_string(index) + " is a kind this opcode cannot use");
        }
        constants_.emplace(index, literal);
        return literal;
    }

    std::string constantString(std::size_t index, std::size_t instruction) const
    {
        const Constant& raw = rawConstant(index, instruction);
        if (raw.kind != Constant::Kind::String)
            error(instruction, "constant kind supported at this operand", "constant index " + std::to_string(index) + " is not a string");
        return stringTableEntry(raw.index, instruction);
    }

    Bytes constantBytes(std::size_t index, std::size_t instruction)
    {
        Literal literal = constant(index, instruction);
        if (!literal.isString())
            error(instruction, "constant kind supported at this operand",
                "constant index " + std::to_string(index) + " is not a string");
        return literal.string;
    }

    static std::pair<RValue, std::uint8_t> takeOpenResult(std::optional<std::pair<RValue, std::uint8_t>>& top, std::size_t instruction,
        const Lifter& self)
    {
        if (!top)
            self.error(instruction, "open multi-value result available",
                "instruction consumes an open-ended result (b/c == 0) but no preceding call or vararg expression left one pending");
        auto result = std::move(*top);
        top.reset();
        return result;
    }

    void discoverBlocks();
    void liftFunction();
    void liftBlock(std::size_t blockStart, std::size_t blockEnd, Block& statements, std::vector<OriginSet>& origins,
        std::vector<std::pair<NodeIndex, BlockEdge>>& edges);
    void pushIf(Block& statements, RValue condition) { statements.push_back(makeIf(std::move(condition), Block(), Block())); }
};

void Lifter::discoverBlocks()
{
    blocks_.emplace(0, function_.newBlock());
    for (std::size_t pc = 0; pc < instructionCount(); ++pc)
    {
        const Instruction& instruction = proto_.instructions[pc];
        switch (instruction.op)
        {
        case OpCode::LOADB:
            if (instruction.c != 0)
                ensureBlock(jumpTarget(pc + 1, instruction.c, pc));
            break;
        case OpCode::JUMP:
        case OpCode::JUMPBACK:
        case OpCode::JUMPIF:
        case OpCode::JUMPIFNOT:
        case OpCode::CMPPROTO:
        case OpCode::FORNPREP:
        case OpCode::FORGPREP:
        case OpCode::FORGPREP_NEXT:
        case OpCode::FORGPREP_INEXT:
        case OpCode::FORGLOOP:
        {
            const std::size_t dest = jumpTarget(pc + 1, instruction.d, pc);
            ensureBlock(pc + 1);
            ensureBlock(dest);
            break;
        }
        case OpCode::JUMPIFEQ:
        case OpCode::JUMPIFLE:
        case OpCode::JUMPIFLT:
        case OpCode::JUMPIFNOTEQ:
        case OpCode::JUMPIFNOTLE:
        case OpCode::JUMPIFNOTLT:
        case OpCode::JUMPXEQKNIL:
        case OpCode::JUMPXEQKB:
        case OpCode::JUMPXEQKN:
        case OpCode::JUMPXEQKS:
        {
            const std::size_t dest = jumpTarget(pc + 1, instruction.d, pc);
            ensureBlock(pc + 2);
            ensureBlock(dest);
            break;
        }
        case OpCode::FORNLOOP:
        {
            const std::size_t dest = jumpTarget(pc + 1, instruction.d, pc);
            ensureBlock(pc);
            ensureBlock(pc + 1);
            ensureBlock(dest);
            break;
        }
        case OpCode::JUMPX:
        {
            const std::size_t dest = jumpTarget(pc + 1, instruction.e, pc);
            ensureBlock(pc + 1);
            ensureBlock(dest);
            break;
        }
        default:
            break;
        }
    }
}

void Lifter::liftFunction()
{
    discoverBlocks();
    const std::size_t count = instructionCount();
    if (count == 0)
        error(std::nullopt, "prototype has instructions", "the prototype's instruction stream is empty, so it has no entry block");

    // half-open ranges; a boundary at exactly `count` is the implicit
    // end-of-function block a trailing branch can name
    std::vector<std::pair<std::size_t, std::size_t>> ranges;
    std::size_t blockEnd = count;
    for (auto it = blocks_.rbegin(); it != blocks_.rend(); ++it)
    {
        const std::size_t blockStart = it->first;
        if (blockStart > count)
            error(std::nullopt, "block boundary within instruction stream",
                "block starts at instruction " + std::to_string(blockStart) + " but the prototype only has " + std::to_string(count) +
                    " instruction(s)");
        ranges.emplace_back(blockStart, blockEnd);
        if (blockStart != 0)
            blockEnd = blockStart;
    }

    for (std::size_t index = 0; index < proto_.numUpvalues; ++index)
    {
        std::optional<std::string> name;
        if (index < proto_.debugUpvalues.size())
            name = debugName(proto_.debugUpvalues[index]);
        upvalues_.push_back(RcLocal::fresh(std::move(name)));
    }
    for (std::size_t i = 0; i < proto_.numParameters; ++i)
        function_.parameters.push_back(registerLocal(i));
    function_.isVariadic = proto_.isVararg;

    for (const auto& [start, end] : ranges)
    {
        const NodeIndex node = blockToNode(start);
        Block statements;
        std::vector<OriginSet> origins;
        std::vector<std::pair<NodeIndex, BlockEdge>> edges;
        liftBlock(start, end, statements, origins, edges);
        Block& block = *function_.block(node);
        block.insert(block.end(), std::make_move_iterator(statements.begin()), std::make_move_iterator(statements.end()));
        function_.setStatementOrigins(node, std::move(origins));
        function_.setEdges(node, std::move(edges));
    }

    const NodeIndex entry = function_.newBlock();
    function_.setEdges(entry, {{blockToNode(0), BlockEdge(BranchType::Unconditional)}});
    function_.setEntry(entry);
}

void Lifter::liftBlock(std::size_t blockStart, std::size_t blockEnd, Block& statements, std::vector<OriginSet>& origins,
    std::vector<std::pair<NodeIndex, BlockEdge>>& edges)
{
    std::optional<std::pair<RValue, std::uint8_t>> top;
    std::size_t cursor = blockStart;
    const auto nextInstruction = [&](std::size_t from, const char* invariant, const char* detail) {
        if (cursor >= blockEnd)
            error(from, invariant, detail);
        return cursor++;
    };
    const auto multiRegisters = [&](std::size_t from, std::size_t to) {
        std::vector<RValue> values;
        for (std::size_t r = from; r < to; ++r)
            values.push_back(reg(r));
        return values;
    };
    const auto multiTargets = [&](std::size_t from, std::size_t to) {
        std::vector<LValue> values;
        for (std::size_t r = from; r < to; ++r)
            values.push_back(regL(r));
        return values;
    };
    const auto assign = [&](LValue target, RValue value) { statements.push_back(Assign({std::move(target)}, {std::move(value)})); };

    while (cursor < blockEnd)
    {
        const std::size_t pc = cursor++;
        const Instruction instruction = proto_.instructions[pc];
        OriginSet emitted{pc};
        bool originsAttached = false;
        bool terminate = false;
        const std::uint8_t a = instruction.a;
        const std::uint8_t b = instruction.b;
        const std::uint8_t c = instruction.c;
        const std::uint32_t aux = instruction.aux;
        const std::int16_t d = instruction.d;

        switch (instruction.op)
        {
        case OpCode::PREPVARARGS:
        case OpCode::NOP:
        case OpCode::FASTCALL:
        case OpCode::FASTCALL1:
        case OpCode::FASTCALL2:
        case OpCode::FASTCALL2K:
        case OpCode::FASTCALL3:
            break;
        case OpCode::MOVE:
            assign(regL(a), reg(b));
            break;
        case OpCode::GETUPVAL:
            assign(regL(a), RValue(upvalue(b, pc)));
            break;
        case OpCode::SETUPVAL:
            assign(LValue(upvalue(b, pc)), reg(a));
            break;
        case OpCode::LOADNIL:
            assign(regL(a), Literal::nil());
            break;
        case OpCode::LOADB:
            assign(regL(a), Literal::fromBool(b != 0));
            if (c != 0)
                edges.emplace_back(blockToNode(pc + 2), BlockEdge(BranchType::Unconditional));
            break;
        case OpCode::NEWTABLE:
            assign(regL(a), Table{});
            break;
        case OpCode::GETGLOBAL:
            assign(regL(a), Global(constantBytes(aux, pc)));
            break;
        case OpCode::SETGLOBAL:
            assign(LValue(Global(constantBytes(aux, pc))), reg(a));
            break;
        case OpCode::GETTABLE:
            assign(regL(a), Index(reg(b), reg(c)));
            break;
        case OpCode::GETTABLEKS:
        case OpCode::GETUDATAKS:
        {
            const std::uint32_t keyIndex = instruction.op == OpCode::GETUDATAKS ? (aux & 0xffff) : aux;
            assign(regL(a), Index(reg(b), constant(keyIndex, pc)));
            break;
        }
        case OpCode::GETTABLEN:
            assign(regL(a), Index(reg(b), Literal::fromNumber(static_cast<double>(c + 1))));
            break;
        case OpCode::SETTABLE:
            assign(LValue(Index(reg(b), reg(c))), reg(a));
            break;
        case OpCode::SETTABLEKS:
        case OpCode::SETUDATAKS:
        {
            const std::uint32_t keyIndex = instruction.op == OpCode::SETUDATAKS ? (aux & 0xffff) : aux;
            assign(LValue(Index(reg(b), constant(keyIndex, pc))), reg(a));
            break;
        }
        case OpCode::SETTABLEN:
            assign(LValue(Index(reg(b), Literal::fromNumber(static_cast<double>(c + 1)))), reg(a));
            break;
        case OpCode::ADD:
        case OpCode::SUB:
        case OpCode::MUL:
        case OpCode::DIV:
        case OpCode::MOD:
        case OpCode::POW:
        case OpCode::IDIV:
        case OpCode::ADDK:
        case OpCode::SUBK:
        case OpCode::MULK:
        case OpCode::DIVK:
        case OpCode::MODK:
        case OpCode::POWK:
        case OpCode::IDIVK:
        {
            BinaryOperation op = BinaryOperation::Add;
            bool constantRight = false;
            switch (instruction.op)
            {
            case OpCode::ADDK:
                constantRight = true;
                [[fallthrough]];
            case OpCode::ADD:
                op = BinaryOperation::Add;
                break;
            case OpCode::SUBK:
                constantRight = true;
                [[fallthrough]];
            case OpCode::SUB:
                op = BinaryOperation::Sub;
                break;
            case OpCode::MULK:
                constantRight = true;
                [[fallthrough]];
            case OpCode::MUL:
                op = BinaryOperation::Mul;
                break;
            case OpCode::DIVK:
                constantRight = true;
                [[fallthrough]];
            case OpCode::DIV:
                op = BinaryOperation::Div;
                break;
            case OpCode::MODK:
                constantRight = true;
                [[fallthrough]];
            case OpCode::MOD:
                op = BinaryOperation::Mod;
                break;
            case OpCode::POWK:
                constantRight = true;
                [[fallthrough]];
            case OpCode::POW:
                op = BinaryOperation::Pow;
                break;
            case OpCode::IDIVK:
                constantRight = true;
                [[fallthrough]];
            default:
                op = BinaryOperation::IDiv;
                break;
            }
            RValue right = constantRight ? RValue(constant(c, pc)) : reg(c);
            assign(regL(a), Binary(reg(b), std::move(right), op));
            break;
        }
        case OpCode::SUBRK:
        case OpCode::DIVRK:
            assign(regL(a), Binary(constant(b, pc), reg(c), instruction.op == OpCode::SUBRK ? BinaryOperation::Sub : BinaryOperation::Div));
            break;
        case OpCode::NOT:
        case OpCode::MINUS:
        case OpCode::LENGTH:
        {
            const UnaryOperation op = instruction.op == OpCode::NOT     ? UnaryOperation::Not
                                      : instruction.op == OpCode::MINUS ? UnaryOperation::Negate
                                                                        : UnaryOperation::Length;
            assign(regL(a), Unary(reg(b), op));
            break;
        }
        case OpCode::RETURN:
        {
            Return ret;
            if (b != 0)
                ret.values = multiRegisters(a, static_cast<std::size_t>(a) + b - 1);
            else
            {
                auto open = takeOpenResult(top, pc, *this);
                ret.values = multiRegisters(a, open.second);
                ret.values.push_back(std::move(open.first));
            }
            statements.push_back(std::move(ret));
            terminate = true;
            break;
        }
        case OpCode::NAMECALL:
        case OpCode::NAMECALLUDATA:
        {
            const std::uint8_t namecallBase = a;
            const RcLocal object = registerLocal(b);
            const std::uint32_t keyIndex = instruction.op == OpCode::NAMECALLUDATA ? (aux & 0xffff) : aux;
            std::string method = constantBytes(keyIndex, pc);
            const std::size_t nopIndex = nextInstruction(pc, "namecall followed by a nop placeholder",
                "NAMECALL/NAMECALLUDATA is the last instruction in its block, but the compiler always follows it with a NOP placeholder and a CALL");
            if (proto_.instructions[nopIndex].op != OpCode::NOP)
                error(nopIndex, "namecall followed by a nop placeholder", "expected LOP_NOP after NAMECALL");
            const std::size_t callIndex = nextInstruction(pc, "namecall followed by a call instruction",
                "NAMECALL/NAMECALLUDATA's NOP placeholder is the last instruction in its block, but a CALL or CALLFB must follow");
            emitted.insert(callIndex);
            const Instruction& call = proto_.instructions[callIndex];
            if (call.op != OpCode::CALL && call.op != OpCode::CALLFB)
                error(callIndex, "namecall followed by a call instruction", "expected LOP_CALL or LOP_CALLFB after NAMECALL's NOP");
            if (call.a != namecallBase)
                error(callIndex, "namecall call base matches method receiver",
                    "CALL/CALLFB base register " + std::to_string(call.a) + " does not match the NAMECALL base register " +
                        std::to_string(namecallBase));
            std::vector<RValue> arguments;
            if (call.b != 0)
                arguments = multiRegisters(static_cast<std::size_t>(call.a) + 2, static_cast<std::size_t>(call.a) + call.b);
            else
            {
                auto open = takeOpenResult(top, callIndex, *this);
                arguments = multiRegisters(static_cast<std::size_t>(call.a) + 2, open.second);
                arguments.push_back(std::move(open.first));
            }
            MethodCall methodCall(RValue(object), std::move(method), std::move(arguments));
            if (call.c != 0)
            {
                if (call.c == 1)
                    statements.push_back(std::move(methodCall));
                else
                    statements.push_back(Assign(multiTargets(call.a, static_cast<std::size_t>(call.a) + call.c - 1),
                        {selectIntoRvalue(Select(std::move(methodCall)), ResultDemand::Exact(call.c - 1))}));
            }
            else
                top = std::make_pair(selectIntoRvalue(Select(std::move(methodCall)), ResultDemand::Open()), call.a);
            break;
        }
        case OpCode::CALL:
        case OpCode::CALLFB:
        {
            std::vector<RValue> arguments;
            if (b != 0)
                arguments = multiRegisters(static_cast<std::size_t>(a) + 1, static_cast<std::size_t>(a) + b);
            else
            {
                auto open = takeOpenResult(top, pc, *this);
                arguments = multiRegisters(static_cast<std::size_t>(a) + 1, open.second);
                arguments.push_back(std::move(open.first));
            }
            Call callValue(reg(a), std::move(arguments));
            if (c != 0)
            {
                if (c == 1)
                    statements.push_back(std::move(callValue));
                else
                    statements.push_back(Assign(multiTargets(a, static_cast<std::size_t>(a) + c - 1),
                        {selectIntoRvalue(Select(std::move(callValue)), ResultDemand::Exact(c - 1))}));
            }
            else
                top = std::make_pair(selectIntoRvalue(Select(std::move(callValue)), ResultDemand::Open()), a);
            break;
        }
        case OpCode::CLOSEUPVALS:
        {
            Close close;
            for (std::size_t r = a; r < proto_.maxStackSize; ++r)
                close.locals.push_back(registerLocal(r));
            statements.push_back(std::move(close));
            break;
        }
        case OpCode::NEWCLASSMEMBER:
        {
            const RcLocal cls = registerLocal(a);
            const RcLocal value = registerLocal(c);
            const std::string memberName = constantString(aux, pc);
            std::optional<RValue> inlineMethod;
            if (!statements.empty())
                if (const Assign* last = statements.back().as<Assign>();
                    last && last->left.size() == 1 && last->right.size() == 1 && last->left[0].is<RcLocal>() &&
                    *last->left[0].as<RcLocal>() == value && last->right[0].is<Closure>())
                    inlineMethod = last->right[0];
            RValue method = RValue(value);
            if (inlineMethod)
            {
                statements.pop_back();
                emitted.insert(origins.back().begin(), origins.back().end());
                origins.pop_back();
                method = std::move(*inlineMethod);
            }
            std::optional<std::size_t> classIndex;
            for (std::size_t i = statements.size(); i-- > 0;)
                if (const Class* existing = statements[i].as<Class>(); existing && existing->target == cls)
                {
                    classIndex = i;
                    break;
                }
            if (classIndex)
            {
                statements[*classIndex].as<Class>()->methods.push_back(ClassMethod{memberName, std::move(method)});
                origins[*classIndex].insert(emitted.begin(), emitted.end());
                originsAttached = true;
            }
            else
                assign(LValue(Index(RValue(cls), Literal::fromString(memberName))), std::move(method));
            break;
        }
        case OpCode::SETLIST:
        {
            SetList setList;
            setList.objectLocal = registerLocal(a);
            setList.index = aux;
            if (c != 0)
                setList.values = multiRegisters(b, static_cast<std::size_t>(b) + c - 1);
            else
            {
                auto open = takeOpenResult(top, pc, *this);
                setList.values = multiRegisters(b, open.second);
                setList.tail = std::move(open.first);
            }
            statements.push_back(std::move(setList));
            break;
        }
        case OpCode::CONCAT:
        {
            if (c < b || c - b + 1 < 2)
                error(pc, "concat operand range has at least two registers", "LOP_CONCAT operand range b..=c has fewer than 2 registers");
            RValue concat = Binary(reg(static_cast<std::size_t>(c) - 1), reg(c), BinaryOperation::Concat);
            for (std::size_t r = static_cast<std::size_t>(c) - 1; r-- > b;)
                concat = Binary(reg(r), std::move(concat), BinaryOperation::Concat);
            assign(regL(a), std::move(concat));
            break;
        }
        case OpCode::AND:
        case OpCode::OR:
            assign(regL(a), Binary(reg(b), reg(c), instruction.op == OpCode::AND ? BinaryOperation::And : BinaryOperation::Or));
            break;
        case OpCode::ANDK:
        case OpCode::ORK:
            assign(regL(a), Binary(reg(b), constant(c, pc), instruction.op == OpCode::ANDK ? BinaryOperation::And : BinaryOperation::Or));
            break;
        case OpCode::GETVARARGS:
            if (b > 1)
                statements.push_back(
                    Assign(multiTargets(a, static_cast<std::size_t>(a) + b - 1), {selectIntoRvalue(Select(VarArg{}), ResultDemand::Exact(b - 1))}));
            else if (b == 0)
                top = std::make_pair(selectIntoRvalue(Select(VarArg{}), ResultDemand::Open()), a);
            break;
        case OpCode::LOADK:
            assign(regL(a), constant(static_cast<std::size_t>(static_cast<std::uint16_t>(d)), pc));
            break;
        case OpCode::LOADKX:
        {
            const Constant& raw = rawConstant(aux, pc);
            if (raw.kind == Constant::Kind::ClassShape)
            {
                Class cls;
                cls.target = registerLocal(a);
                cls.sourceName = constantString(raw.index, pc);
                for (std::size_t property : raw.properties)
                    cls.properties.push_back(constantString(property, pc));
                statements.push_back(std::move(cls));
            }
            else
                assign(regL(a), constant(aux, pc));
            break;
        }
        case OpCode::LOADN:
            assign(regL(a), Literal::fromNumber(static_cast<double>(d)));
            break;
        case OpCode::GETIMPORT:
        {
            const std::uint32_t length = (aux >> 30) & 3;
            RValue expression = Global::compilerImport(constantBytes((aux >> 20) & 1023, pc));
            if (length > 1)
                expression = Index(std::move(expression), constant((aux >> 10) & 1023, pc));
            if (length > 2)
                expression = Index(std::move(expression), constant(aux & 1023, pc));
            assign(regL(a), std::move(expression));
            break;
        }
        case OpCode::JUMPIFNOT:
            pushIf(statements, reg(a));
            edges.emplace_back(blockToNode(pc + 1), BlockEdge(BranchType::Then));
            edges.emplace_back(branchNode(pc, d), BlockEdge(BranchType::Else));
            break;
        case OpCode::JUMPIF:
            pushIf(statements, reg(a));
            edges.emplace_back(branchNode(pc, d), BlockEdge(BranchType::Then));
            edges.emplace_back(blockToNode(pc + 1), BlockEdge(BranchType::Else));
            break;
        case OpCode::JUMPIFNOTEQ:
        case OpCode::JUMPIFNOTLE:
        case OpCode::JUMPIFNOTLT:
        case OpCode::JUMPIFEQ:
        case OpCode::JUMPIFLE:
        case OpCode::JUMPIFLT:
        {
            const BinaryOperation op = (instruction.op == OpCode::JUMPIFNOTEQ || instruction.op == OpCode::JUMPIFEQ) ? BinaryOperation::Equal
                                       : (instruction.op == OpCode::JUMPIFNOTLE || instruction.op == OpCode::JUMPIFLE)
                                           ? BinaryOperation::LessThanOrEqual
                                           : BinaryOperation::LessThan;
            pushIf(statements, Binary(reg(a), reg(aux), op));
            const bool negated = instruction.op == OpCode::JUMPIFNOTEQ || instruction.op == OpCode::JUMPIFNOTLE || instruction.op == OpCode::JUMPIFNOTLT;
            if (negated)
            {
                edges.emplace_back(blockToNode(pc + 2), BlockEdge(BranchType::Then));
                edges.emplace_back(branchNode(pc, d), BlockEdge(BranchType::Else));
            }
            else
            {
                edges.emplace_back(branchNode(pc, d), BlockEdge(BranchType::Then));
                edges.emplace_back(blockToNode(pc + 2), BlockEdge(BranchType::Else));
            }
            break;
        }
        case OpCode::JUMP:
        case OpCode::JUMPBACK:
        case OpCode::CMPPROTO:
            // CMPPROTO guards an inlined path with a runtime-only prototype
            // identity; the generic fallback it jumps to is the source
            edges.emplace_back(branchNode(pc, d), BlockEdge(BranchType::Unconditional));
            break;
        case OpCode::JUMPXEQKNIL:
        case OpCode::JUMPXEQKB:
        case OpCode::JUMPXEQKN:
        case OpCode::JUMPXEQKS:
        {
            RValue literal;
            if (instruction.op == OpCode::JUMPXEQKNIL)
                literal = Literal::nil();
            else if (instruction.op == OpCode::JUMPXEQKB)
                literal = Literal::fromBool((aux & 1) != 0);
            else
                literal = constant(aux & ((1u << 24) - 1), pc);
            pushIf(statements, Binary(reg(a), std::move(literal), BinaryOperation::Equal));
            if ((aux & (1u << 31)) != 0)
            {
                edges.emplace_back(branchNode(pc, d), BlockEdge(BranchType::Else));
                edges.emplace_back(blockToNode(pc + 2), BlockEdge(BranchType::Then));
            }
            else
            {
                edges.emplace_back(branchNode(pc, d), BlockEdge(BranchType::Then));
                edges.emplace_back(blockToNode(pc + 2), BlockEdge(BranchType::Else));
            }
            break;
        }
        case OpCode::FORNPREP:
        {
            const RcLocal limit = registerLocal(a);
            const RcLocal step = registerLocal(static_cast<std::size_t>(a) + 1);
            const RcLocal counter = registerLocal(static_cast<std::size_t>(a) + 2);
            statements.push_back(NumForInit::make(counter, limit, step));
            std::optional<NodeIndex> loopNode;
            std::size_t matches = 0;
            for (NodeIndex predecessor : function_.predecessorBlocks(blockToNode(pc + 1)))
            {
                const Block* block = function_.block(predecessor);
                if (block && !block->empty() && block->back().is<NumForNext>())
                {
                    loopNode = predecessor;
                    ++matches;
                }
            }
            if (matches != 1)
                error(pc, "unique numeric-for loop predecessor",
                    "FORNPREP's loop target does not have exactly one predecessor block ending in NumForNext");
            edges.emplace_back(*loopNode, BlockEdge(BranchType::Unconditional));
            break;
        }
        case OpCode::FORNLOOP:
        {
            const RcLocal limit = registerLocal(a);
            const RcLocal step = registerLocal(static_cast<std::size_t>(a) + 1);
            const RcLocal counter = registerLocal(static_cast<std::size_t>(a) + 2);
            statements.push_back(NumForNext::make(counter, RValue(limit), RValue(step)));
            edges.emplace_back(branchNode(pc, d), BlockEdge(BranchType::Then));
            edges.emplace_back(blockToNode(pc + 1), BlockEdge(BranchType::Else));
            break;
        }
        case OpCode::FORGPREP:
        case OpCode::FORGPREP_INEXT:
        case OpCode::FORGPREP_NEXT:
        {
            const RcLocal generator = registerLocal(a);
            const RcLocal state = registerLocal(static_cast<std::size_t>(a) + 1);
            const RcLocal counter = registerLocal(static_cast<std::size_t>(a) + 2);
            statements.push_back(GenericForInit::make(generator, state, counter));
            const std::size_t loopIndex = jumpTarget(pc + 1, d, pc);
            if (loopIndex >= instructionCount() || proto_.instructions[loopIndex].op != OpCode::FORGLOOP)
                error(pc, "forgprep target is a forgloop", "FORGPREP target instruction " + std::to_string(loopIndex) + " is not LOP_FORGLOOP");
            edges.emplace_back(blockToNode(loopIndex), BlockEdge(BranchType::Unconditional));
            break;
        }
        case OpCode::FORGLOOP:
        {
            const RcLocal generator = registerLocal(a);
            const RcLocal state = registerLocal(static_cast<std::size_t>(a) + 1);
            const RcLocal control = registerLocal(static_cast<std::size_t>(a) + 2);
            std::vector<RcLocal> results;
            for (std::size_t r = static_cast<std::size_t>(a) + 3; r < static_cast<std::size_t>(a) + 3 + (aux & 0xff); ++r)
                results.push_back(registerLocal(r));
            statements.push_back(GenericForNext::make(std::move(results), RValue(generator), state, control));
            edges.emplace_back(branchNode(pc, d), BlockEdge(BranchType::Then));
            edges.emplace_back(blockToNode(pc + 1), BlockEdge(BranchType::Else));
            break;
        }
        case OpCode::DUPTABLE:
        {
            const std::size_t constantIndex = static_cast<std::uint16_t>(d);
            if (constantIndex >= proto_.constants.size() || proto_.constants[constantIndex].kind != Constant::Kind::Table)
                error(pc, "constant kind supported at this operand", "DUPTABLE constant index " + std::to_string(constantIndex) + " is not a table");
            const auto entries = proto_.constants[constantIndex].tableEntries;
            Table table;
            for (const auto& [keyIndex, valueIndex] : entries)
            {
                RValue key = constant(keyIndex, pc);
                RValue value = Literal::nil();
                // a template slot with no constant value keeps the key's
                // position for the store that fills it later
                if (valueIndex && !(*valueIndex < proto_.constants.size() && proto_.constants[*valueIndex].kind == Constant::Kind::Nil))
                    value = constant(*valueIndex, pc);
                table.fields.push_back(TableField{std::move(key), std::move(value)});
            }
            assign(regL(a), std::move(table));
            break;
        }
        case OpCode::NEWCLOSURE:
        case OpCode::DUPCLOSURE:
        {
            const RcLocal dest = registerLocal(a);
            if (d < 0)
                error(pc, "closure operand is non-negative", "closure references child index " + std::to_string(d));
            const std::size_t operand = static_cast<std::size_t>(d);
            std::size_t funcIndex = 0;
            if (instruction.op == OpCode::NEWCLOSURE)
            {
                if (operand >= proto_.functions.size())
                    error(pc, "closure index within declared children",
                        "instruction references child " + std::to_string(operand) + " but the prototype declares " +
                            std::to_string(proto_.functions.size()) + " child function(s)");
                funcIndex = proto_.functions[operand];
            }
            else
            {
                const Constant& raw = rawConstant(operand, pc);
                if (raw.kind != Constant::Kind::Closure)
                    error(pc, "DUPCLOSURE operand names a closure constant", "constant " + std::to_string(operand) + " is not a closure");
                funcIndex = raw.index;
            }
            if (funcIndex >= chunk_.functions.size())
                error(pc, "closure target within prototype table",
                    "closure names prototype " + std::to_string(funcIndex) + " but the bytecode contains " +
                        std::to_string(chunk_.functions.size()) + " prototype(s)");
            const BytecodeFunction& child = chunk_.functions[funcIndex];
            std::vector<Upvalue> captured;
            for (std::size_t captureIndex = 0; captureIndex < child.numUpvalues; ++captureIndex)
            {
                const std::size_t capturePc = nextInstruction(pc, "newclosure followed by one capture per upvalue",
                    "closure declares more upvalues than the block has instructions left to capture them");
                emitted.insert(capturePc);
                const Instruction& capture = proto_.instructions[capturePc];
                if (capture.op != OpCode::CAPTURE)
                    error(capturePc, "newclosure followed by one capture per upvalue",
                        "expected LOP_CAPTURE while capturing upvalue " + std::to_string(captureIndex));
                Upvalue upvalue;
                switch (capture.a)
                {
                case 0:
                    upvalue.kind = Upvalue::Kind::Copy;
                    upvalue.local = registerLocal(capture.b);
                    break;
                case 1:
                    upvalue.kind = Upvalue::Kind::Ref;
                    upvalue.local = registerLocal(capture.b);
                    break;
                case 2:
                    upvalue.kind = Upvalue::Kind::Ref;
                    upvalue.local = this->upvalue(capture.b, capturePc);
                    break;
                default:
                    error(capturePc, "supported capture kind", "LOP_CAPTURE type " + std::to_string(capture.a) + " is not 0, 1 or 2");
                }
                captured.push_back(std::move(upvalue));
            }
            auto astFunction = std::make_shared<Function>();
            astFunction->name = debugName(child.functionName);
            children_.emplace_back(astFunction, funcIndex);
            Closure closure;
            closure.function = astFunction;
            closure.upvalues = std::move(captured);
            assign(LValue(dest), std::move(closure));
            break;
        }
        case OpCode::JUMPX:
            edges.emplace_back(branchNode(pc, instruction.e), BlockEdge(BranchType::Unconditional));
            break;
        default:
            error(pc, "supported opcode", std::string(luau::opCodeName(instruction.op)) + " is not a supported instruction");
        }
        if (!originsAttached)
            while (origins.size() < statements.size())
                origins.push_back(emitted);
        if (terminate)
            break;
    }

    const std::size_t lastIndex = cursor > 0 ? cursor - 1 : 0;
    if (edges.empty() && !isTerminator(proto_.instructions[lastIndex]))
    {
        if (lastIndex + 1 == instructionCount())
        {
            statements.push_back(Comment{"warning: block does not return"});
            origins.push_back(OriginSet{lastIndex});
        }
        else
            edges.emplace_back(blockToNode(lastIndex + 1), BlockEdge(BranchType::Unconditional));
    }
}

} // namespace

LiftedFunction liftPrototype(const luau::Chunk& chunk, std::size_t functionId)
{
    if (functionId >= chunk.functions.size())
        throw DecompileError(DecompilePhase::Lift, functionId, std::nullopt, "prototype exists", "no prototype " + std::to_string(functionId));
    return Lifter(chunk, functionId).lift();
}

} // namespace medal
