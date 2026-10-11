// Medal's luau-lifter deserializer: Luau bytecode (versions 4 to 12, type
// versions 1 to 3) parsed into prototypes, with every AUX word followed by a
// NOP placeholder so instruction indices stay word indices.
#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace medal::luau
{

enum class OpCode : std::uint8_t
{
    NOP,
    BREAK,
    LOADNIL,
    LOADB,
    LOADN,
    LOADK,
    MOVE,
    GETGLOBAL,
    SETGLOBAL,
    GETUPVAL,
    SETUPVAL,
    CLOSEUPVALS,
    GETIMPORT,
    GETTABLE,
    SETTABLE,
    GETTABLEKS,
    SETTABLEKS,
    GETTABLEN,
    SETTABLEN,
    NEWCLOSURE,
    NAMECALL,
    CALL,
    RETURN,
    JUMP,
    JUMPBACK,
    JUMPIF,
    JUMPIFNOT,
    JUMPIFEQ,
    JUMPIFLE,
    JUMPIFLT,
    JUMPIFNOTEQ,
    JUMPIFNOTLE,
    JUMPIFNOTLT,
    ADD,
    SUB,
    MUL,
    DIV,
    MOD,
    POW,
    ADDK,
    SUBK,
    MULK,
    DIVK,
    MODK,
    POWK,
    AND,
    OR,
    ANDK,
    ORK,
    CONCAT,
    NOT,
    MINUS,
    LENGTH,
    NEWTABLE,
    DUPTABLE,
    SETLIST,
    FORNPREP,
    FORNLOOP,
    FORGLOOP,
    FORGPREP_INEXT,
    FASTCALL3,
    FORGPREP_NEXT,
    NATIVECALL,
    GETVARARGS,
    DUPCLOSURE,
    PREPVARARGS,
    LOADKX,
    JUMPX,
    FASTCALL,
    COVERAGE,
    CAPTURE,
    SUBRK,
    DIVRK,
    FASTCALL1,
    FASTCALL2,
    FASTCALL2K,
    FORGPREP,
    JUMPXEQKNIL,
    JUMPXEQKB,
    JUMPXEQKN,
    JUMPXEQKS,
    IDIV,
    IDIVK,
    GETUDATAKS,
    SETUDATAKS,
    NAMECALLUDATA,
    NEWCLASSMEMBER,
    CALLFB,
    CMPPROTO,
    COUNT,
};

enum class Encoding
{
    Abc,
    Ad,
    E,
};

const char* opCodeName(OpCode op);
Encoding opCodeEncoding(OpCode op);
bool opCodeHasAux(OpCode op);

struct Instruction
{
    Encoding encoding = Encoding::Abc;
    OpCode op = OpCode::NOP;
    std::uint8_t a = 0;
    std::uint8_t b = 0;
    std::uint8_t c = 0;
    std::int16_t d = 0;
    std::int32_t e = 0;
    std::uint32_t aux = 0;
};

struct Constant
{
    enum class Kind
    {
        Nil,
        Boolean,
        Number,
        String,
        Import,
        Table,
        Closure,
        VectorF,
        Integer,
        ClassShape,
        VectorD,
    };
    Kind kind = Kind::Nil;
    bool boolean = false;
    double number = 0;
    std::int64_t integer = 0;
    std::size_t index = 0; // String / Import / Closure / ClassShape class name
    std::vector<std::pair<std::size_t, std::optional<std::size_t>>> tableEntries;
    std::vector<std::size_t> properties;
    std::vector<std::size_t> methods;
    float vectorF[4] = {0, 0, 0, 0};
    double vectorD[4] = {0, 0, 0, 0};
};

struct DebugLocal
{
    std::size_t name = 0;
    std::size_t startPc = 0;
    std::size_t endPc = 0;
    std::uint8_t reg = 0;
};

struct BytecodeFunction
{
    std::uint8_t maxStackSize = 0;
    std::uint8_t numParameters = 0;
    std::uint8_t numUpvalues = 0;
    bool isVararg = false;
    std::uint8_t flags = 0;
    std::vector<Instruction> instructions;
    std::vector<Constant> constants;
    std::vector<std::size_t> functions;
    std::size_t lineDefined = 0;
    std::size_t functionName = 0;
    std::optional<std::uint8_t> lineGapLog2;
    std::optional<std::vector<std::uint8_t>> lineInfoDelta;
    std::optional<std::vector<std::int32_t>> absLineInfoDelta;
    std::vector<DebugLocal> debugLocals;
    std::vector<std::size_t> debugUpvalues;
};

struct Chunk
{
    std::uint8_t version = 0;
    std::vector<std::string> stringTable;
    std::vector<BytecodeFunction> functions;
    std::size_t main = 0;
};

class BytecodeError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

// Throws BytecodeError. A status byte of 0 is a compile error; its message is
// thrown as is. `encodeKey` multiplies every opcode (Roblox client bytecode
// uses 203).
Chunk deserialize(std::string_view bytecode, std::uint8_t encodeKey = 1);

} // namespace medal::luau
