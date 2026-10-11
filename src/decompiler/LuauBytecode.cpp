// A port of Medal's luau-lifter deserializer (deserializer/*.rs,
// instruction.rs, op_code.rs). Every length is checked against the input
// left before anything is reserved, so a hostile size field fails instead of
// allocating.
#include "LuauBytecode.hpp"

#include <cstring>
#include <limits>

namespace medal::luau
{

namespace
{

constexpr const char* kOpCodeNames[] = {"LOP_NOP", "LOP_BREAK", "LOP_LOADNIL", "LOP_LOADB", "LOP_LOADN", "LOP_LOADK", "LOP_MOVE",
    "LOP_GETGLOBAL", "LOP_SETGLOBAL", "LOP_GETUPVAL", "LOP_SETUPVAL", "LOP_CLOSEUPVALS", "LOP_GETIMPORT", "LOP_GETTABLE", "LOP_SETTABLE",
    "LOP_GETTABLEKS", "LOP_SETTABLEKS", "LOP_GETTABLEN", "LOP_SETTABLEN", "LOP_NEWCLOSURE", "LOP_NAMECALL", "LOP_CALL", "LOP_RETURN",
    "LOP_JUMP", "LOP_JUMPBACK", "LOP_JUMPIF", "LOP_JUMPIFNOT", "LOP_JUMPIFEQ", "LOP_JUMPIFLE", "LOP_JUMPIFLT", "LOP_JUMPIFNOTEQ",
    "LOP_JUMPIFNOTLE", "LOP_JUMPIFNOTLT", "LOP_ADD", "LOP_SUB", "LOP_MUL", "LOP_DIV", "LOP_MOD", "LOP_POW", "LOP_ADDK", "LOP_SUBK",
    "LOP_MULK", "LOP_DIVK", "LOP_MODK", "LOP_POWK", "LOP_AND", "LOP_OR", "LOP_ANDK", "LOP_ORK", "LOP_CONCAT", "LOP_NOT", "LOP_MINUS",
    "LOP_LENGTH", "LOP_NEWTABLE", "LOP_DUPTABLE", "LOP_SETLIST", "LOP_FORNPREP", "LOP_FORNLOOP", "LOP_FORGLOOP", "LOP_FORGPREP_INEXT",
    "LOP_FASTCALL3", "LOP_FORGPREP_NEXT", "LOP_NATIVECALL", "LOP_GETVARARGS", "LOP_DUPCLOSURE", "LOP_PREPVARARGS", "LOP_LOADKX",
    "LOP_JUMPX", "LOP_FASTCALL", "LOP_COVERAGE", "LOP_CAPTURE", "LOP_SUBRK", "LOP_DIVRK", "LOP_FASTCALL1", "LOP_FASTCALL2",
    "LOP_FASTCALL2K", "LOP_FORGPREP", "LOP_JUMPXEQKNIL", "LOP_JUMPXEQKB", "LOP_JUMPXEQKN", "LOP_JUMPXEQKS", "LOP_IDIV", "LOP_IDIVK",
    "LOP_GETUDATAKS", "LOP_SETUDATAKS", "LOP_NAMECALLUDATA", "LOP_NEWCLASSMEMBER", "LOP_CALLFB", "LOP_CMPPROTO"};
static_assert(sizeof(kOpCodeNames) / sizeof(kOpCodeNames[0]) == static_cast<std::size_t>(OpCode::COUNT));

int minimumVersion(OpCode op)
{
    switch (op)
    {
    case OpCode::SUBRK:
    case OpCode::DIVRK:
        return 5;
    case OpCode::FASTCALL3:
        return 6;
    case OpCode::GETUDATAKS:
    case OpCode::SETUDATAKS:
    case OpCode::NAMECALLUDATA:
        return 9;
    case OpCode::NEWCLASSMEMBER:
        return 10;
    case OpCode::CALLFB:
    case OpCode::CMPPROTO:
        return 11;
    default:
        return 4;
    }
}

class Reader
{
public:
    explicit Reader(std::string_view data)
        : data_(data)
    {
    }
    std::size_t remaining() const { return data_.size() - offset_; }
    std::size_t offset() const { return offset_; }
    [[noreturn]] void fail(const std::string& what) const
    {
        throw BytecodeError(what + " at byte " + std::to_string(offset_));
    }
    std::uint8_t u8()
    {
        if (remaining() < 1)
            fail("unexpected end of bytecode");
        return static_cast<std::uint8_t>(data_[offset_++]);
    }
    template<class T>
    T fixed()
    {
        if (remaining() < sizeof(T))
            fail("unexpected end of bytecode");
        T value;
        std::memcpy(&value, data_.data() + offset_, sizeof(T));
        offset_ += sizeof(T);
        return value;
    }
    std::uint64_t leb128u64()
    {
        std::uint64_t result = 0;
        unsigned shift = 0;
        while (true)
        {
            const std::uint8_t byte = u8();
            if (shift >= 64 || (shift == 63 && (byte & 0x7e) != 0))
                fail("LEB128 value overflows 64 bits");
            result |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
            if ((byte & 0x80) == 0)
                return result;
            shift += 7;
        }
    }
    std::size_t leb128()
    {
        const std::uint64_t value = leb128u64();
        if (value > std::numeric_limits<std::size_t>::max())
            fail("LEB128 value overflows usize");
        return static_cast<std::size_t>(value);
    }
    std::string_view take(std::size_t length)
    {
        if (remaining() < length)
            fail("unexpected end of bytecode");
        std::string_view out = data_.substr(offset_, length);
        offset_ += length;
        return out;
    }
    // a declared count larger than the bytes left cannot be honest
    void checkCount(std::size_t count) const
    {
        if (count > remaining())
            fail("declared count " + std::to_string(count) + " exceeds the remaining input");
    }
    // parse_list_len: every item must consume input
    template<class F>
    auto listLen(std::size_t length, F&& parse) -> std::vector<decltype(parse())>
    {
        checkCount(length);
        std::vector<decltype(parse())> items;
        items.reserve(length);
        for (std::size_t i = 0; i < length; ++i)
        {
            const std::size_t before = offset_;
            items.push_back(parse());
            if (offset_ <= before)
                fail("list item consumed no input");
        }
        return items;
    }
    template<class F>
    auto list(F&& parse)
    {
        const std::size_t length = leb128();
        return listLen(length, std::forward<F>(parse));
    }

private:
    std::string_view data_;
    std::size_t offset_ = 0;
};

Instruction decodeInstruction(std::uint32_t word, std::uint8_t encodeKey, int version)
{
    const auto opcode = static_cast<std::uint8_t>(static_cast<std::uint8_t>(word & 0xff) * encodeKey);
    if (opcode >= static_cast<std::uint8_t>(OpCode::COUNT))
        throw BytecodeError("unsupported opcode ordinal " + std::to_string(opcode));
    Instruction instruction;
    instruction.op = static_cast<OpCode>(opcode);
    if (version < minimumVersion(instruction.op))
        throw BytecodeError(std::string(opCodeName(instruction.op)) + " requires bytecode version " +
                            std::to_string(minimumVersion(instruction.op)) + ", got " + std::to_string(version));
    instruction.encoding = opCodeEncoding(instruction.op);
    instruction.a = static_cast<std::uint8_t>((word >> 8) & 0xff);
    switch (instruction.encoding)
    {
    case Encoding::Abc:
        instruction.b = static_cast<std::uint8_t>((word >> 16) & 0xff);
        instruction.c = static_cast<std::uint8_t>((word >> 24) & 0xff);
        break;
    case Encoding::Ad:
        instruction.d = static_cast<std::int16_t>(static_cast<std::uint16_t>((word >> 16) & 0xffff));
        break;
    case Encoding::E:
        instruction.a = 0;
        instruction.e = static_cast<std::int32_t>(word) >> 8;
        break;
    }
    return instruction;
}

std::vector<Instruction> decodeInstructions(const std::vector<std::uint32_t>& words, std::uint8_t encodeKey, int version)
{
    std::vector<Instruction> instructions;
    instructions.reserve(words.size());
    std::size_t pc = 0;
    while (pc < words.size())
    {
        Instruction instruction = decodeInstruction(words[pc], encodeKey, version);
        if (opCodeHasAux(instruction.op))
        {
            if (pc + 1 >= words.size())
                throw BytecodeError(std::string("missing AUX word after ") + opCodeName(instruction.op) + " at pc " + std::to_string(pc));
            if (instruction.encoding == Encoding::E)
                throw BytecodeError(std::string(opCodeName(instruction.op)) + " cannot carry AUX");
            instruction.aux = words[pc + 1];
            instructions.push_back(instruction);
            instructions.push_back(Instruction{}); // NOP placeholder for the AUX word
            pc += 2;
        }
        else
        {
            instructions.push_back(instruction);
            pc += 1;
        }
    }
    return instructions;
}

Constant parseConstant(Reader& reader, int version)
{
    Constant constant;
    const std::uint8_t tag = reader.u8();
    int minimum = 4;
    switch (tag)
    {
    case 7:
        minimum = 5;
        break;
    case 8:
        minimum = 7;
        break;
    case 9:
        minimum = 8;
        break;
    case 10:
        minimum = 10;
        break;
    default:
        break;
    }
    if (version < minimum)
        reader.fail("constant kind " + std::to_string(tag) + " requires bytecode version " + std::to_string(minimum));
    switch (tag)
    {
    case 0:
        constant.kind = Constant::Kind::Nil;
        break;
    case 1:
        constant.kind = Constant::Kind::Boolean;
        constant.boolean = reader.u8() != 0;
        break;
    case 2:
        constant.kind = Constant::Kind::Number;
        constant.number = reader.fixed<double>();
        break;
    case 3:
        constant.kind = Constant::Kind::String;
        constant.index = reader.leb128();
        break;
    case 4:
        constant.kind = Constant::Kind::Import;
        constant.index = reader.fixed<std::uint32_t>();
        break;
    case 5:
    {
        constant.kind = Constant::Kind::Table;
        const auto keys = reader.list([&] { return reader.leb128(); });
        for (std::size_t key : keys)
            constant.tableEntries.emplace_back(key, std::nullopt);
        break;
    }
    case 6:
        constant.kind = Constant::Kind::Closure;
        constant.index = reader.leb128();
        break;
    case 7:
        constant.kind = Constant::Kind::VectorF;
        for (float& component : constant.vectorF)
            component = reader.fixed<float>();
        break;
    case 8:
    {
        constant.kind = Constant::Kind::Table;
        const std::size_t count = reader.leb128();
        reader.checkCount(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            const std::size_t key = reader.leb128();
            const std::int32_t value = reader.fixed<std::int32_t>();
            constant.tableEntries.emplace_back(key, value < 0 ? std::nullopt : std::optional<std::size_t>(static_cast<std::size_t>(value)));
        }
        break;
    }
    case 9:
    {
        constant.kind = Constant::Kind::Integer;
        const bool negative = reader.u8() != 0;
        const std::uint64_t magnitude = reader.leb128u64();
        if (!negative)
        {
            if (magnitude > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                reader.fail("integer constant overflows");
            constant.integer = static_cast<std::int64_t>(magnitude);
        }
        else if (magnitude == (std::uint64_t(1) << 63))
            constant.integer = std::numeric_limits<std::int64_t>::min();
        else
        {
            if (magnitude > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                reader.fail("integer constant overflows");
            constant.integer = -static_cast<std::int64_t>(magnitude);
        }
        break;
    }
    case 10:
    {
        constant.kind = Constant::Kind::ClassShape;
        constant.index = reader.leb128();
        const std::size_t propertyCount = reader.leb128();
        const std::size_t methodCount = reader.leb128();
        constant.properties = reader.listLen(propertyCount, [&] { return reader.leb128(); });
        constant.methods = reader.listLen(methodCount, [&] { return reader.leb128(); });
        break;
    }
    case 11:
        constant.kind = Constant::Kind::VectorD;
        for (double& component : constant.vectorD)
            component = reader.fixed<double>();
        break;
    default:
        reader.fail("unknown constant kind " + std::to_string(tag));
    }
    return constant;
}

BytecodeFunction parseFunction(Reader& reader, std::uint8_t encodeKey, int version)
{
    BytecodeFunction function;
    function.maxStackSize = reader.u8();
    function.numParameters = reader.u8();
    function.numUpvalues = reader.u8();
    function.isVararg = reader.u8() != 0;
    function.flags = reader.u8();
    reader.list([&] { return reader.u8(); }); // type information
    const auto words = reader.list([&] { return reader.fixed<std::uint32_t>(); });
    if (words.empty())
        reader.fail("prototype has no instructions");
    function.instructions = decodeInstructions(words, encodeKey, version);
    function.constants = reader.list([&] { return parseConstant(reader, version); });
    function.functions = reader.list([&] { return reader.leb128(); });
    function.lineDefined = reader.leb128();
    function.functionName = reader.leb128();
    if (reader.u8() != 0)
    {
        function.lineGapLog2 = reader.u8();
        function.lineInfoDelta = reader.listLen(words.size(), [&] { return reader.u8(); });
        const std::size_t gap = *function.lineGapLog2;
        const std::size_t intervals = gap >= 64 ? 1 : ((words.size() - 1) >> gap) + 1;
        function.absLineInfoDelta = reader.listLen(intervals, [&] { return reader.fixed<std::int32_t>(); });
    }
    if (reader.u8() != 0)
    {
        const std::size_t localCount = reader.leb128();
        reader.checkCount(localCount);
        for (std::size_t i = 0; i < localCount; ++i)
        {
            DebugLocal local;
            local.name = reader.leb128();
            local.startPc = reader.leb128();
            local.endPc = reader.leb128();
            local.reg = reader.u8();
            function.debugLocals.push_back(local);
        }
        const std::size_t upvalueCount = reader.leb128();
        reader.checkCount(upvalueCount);
        for (std::size_t i = 0; i < upvalueCount; ++i)
            function.debugUpvalues.push_back(reader.leb128());
    }
    if (version >= 11)
    {
        const std::size_t feedbackCount = reader.leb128();
        reader.checkCount(feedbackCount);
        for (std::size_t i = 0; i < feedbackCount; ++i)
        {
            reader.u8();
            reader.leb128();
        }
    }
    if (version >= 12 && (function.flags & 0x08) != 0)
        reader.leb128u64(); // inlining cost
    return function;
}

} // namespace

const char* opCodeName(OpCode op)
{
    const auto index = static_cast<std::size_t>(op);
    return index < static_cast<std::size_t>(OpCode::COUNT) ? kOpCodeNames[index] : "LOP__COUNT";
}

Encoding opCodeEncoding(OpCode op)
{
    switch (op)
    {
    case OpCode::LOADN:
    case OpCode::LOADK:
    case OpCode::GETIMPORT:
    case OpCode::NEWCLOSURE:
    case OpCode::JUMP:
    case OpCode::JUMPBACK:
    case OpCode::JUMPIF:
    case OpCode::JUMPIFNOT:
    case OpCode::JUMPIFEQ:
    case OpCode::JUMPIFLE:
    case OpCode::JUMPIFLT:
    case OpCode::JUMPIFNOTEQ:
    case OpCode::JUMPIFNOTLE:
    case OpCode::JUMPIFNOTLT:
    case OpCode::DUPTABLE:
    case OpCode::FORNPREP:
    case OpCode::FORNLOOP:
    case OpCode::FORGLOOP:
    case OpCode::FORGPREP_INEXT:
    case OpCode::FORGPREP_NEXT:
    case OpCode::NATIVECALL:
    case OpCode::DUPCLOSURE:
    case OpCode::LOADKX:
    case OpCode::FORGPREP:
    case OpCode::JUMPXEQKNIL:
    case OpCode::JUMPXEQKB:
    case OpCode::JUMPXEQKN:
    case OpCode::JUMPXEQKS:
    case OpCode::CMPPROTO:
        return Encoding::Ad;
    case OpCode::JUMPX:
    case OpCode::COVERAGE:
        return Encoding::E;
    default:
        return Encoding::Abc;
    }
}

bool opCodeHasAux(OpCode op)
{
    switch (op)
    {
    case OpCode::GETGLOBAL:
    case OpCode::SETGLOBAL:
    case OpCode::GETIMPORT:
    case OpCode::GETTABLEKS:
    case OpCode::SETTABLEKS:
    case OpCode::NAMECALL:
    case OpCode::JUMPIFEQ:
    case OpCode::JUMPIFLE:
    case OpCode::JUMPIFLT:
    case OpCode::JUMPIFNOTEQ:
    case OpCode::JUMPIFNOTLE:
    case OpCode::JUMPIFNOTLT:
    case OpCode::NEWTABLE:
    case OpCode::SETLIST:
    case OpCode::FORGLOOP:
    case OpCode::FASTCALL3:
    case OpCode::LOADKX:
    case OpCode::FASTCALL2:
    case OpCode::FASTCALL2K:
    case OpCode::JUMPXEQKNIL:
    case OpCode::JUMPXEQKB:
    case OpCode::JUMPXEQKN:
    case OpCode::JUMPXEQKS:
    case OpCode::GETUDATAKS:
    case OpCode::SETUDATAKS:
    case OpCode::NAMECALLUDATA:
    case OpCode::NEWCLASSMEMBER:
    case OpCode::CALLFB:
    case OpCode::CMPPROTO:
        return true;
    default:
        return false;
    }
}

Chunk deserialize(std::string_view bytecode, std::uint8_t encodeKey)
{
    Reader reader(bytecode);
    const std::uint8_t status = reader.u8();
    if (status == 0)
        throw BytecodeError(std::string(bytecode.substr(1)));
    if (status < 4 || status > 12)
        throw BytecodeError("unsupported bytecode version: " + std::to_string(status));
    Chunk chunk;
    chunk.version = status;
    const int version = status;
    const std::uint8_t typesVersion = reader.u8();
    if (typesVersion < 1 || typesVersion > 3)
        reader.fail("unsupported type version " + std::to_string(typesVersion));
    chunk.stringTable = reader.list([&] {
        const std::size_t length = reader.leb128();
        return std::string(reader.take(length));
    });
    if (typesVersion == 3)
    {
        while (reader.u8() != 0)
            reader.leb128();
    }
    const std::size_t functionCount = reader.leb128();
    reader.checkCount(functionCount);
    chunk.functions.reserve(functionCount);
    for (std::size_t i = 0; i < functionCount; ++i)
    {
        if (version >= 12)
        {
            const std::size_t prototypeSize = reader.leb128();
            Reader prototype(reader.take(prototypeSize));
            chunk.functions.push_back(parseFunction(prototype, encodeKey, version));
        }
        else
            chunk.functions.push_back(parseFunction(reader, encodeKey, version));
    }
    chunk.main = reader.leb128();
    if (chunk.main >= chunk.functions.size())
        reader.fail("main prototype " + std::to_string(chunk.main) + " does not exist");
    if (reader.remaining() != 0)
        throw BytecodeError("bytecode chunk has " + std::to_string(reader.remaining()) + " unexplained trailing byte(s)");
    return chunk;
}

} // namespace medal::luau
