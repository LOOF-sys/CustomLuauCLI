#include "LuauAssemblyFormatter.hpp"

#include "Luau/Bytecode.h"

#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>

namespace
{
std::string relativeOffset(int offset)
{
    return offset >= 0 ? "+" + std::to_string(offset) : std::to_string(offset);
}

std::uint64_t decodedHashSize(unsigned encoded)
{
    if (encoded == 0)
        return 0;

    // Valid compiler-produced Luau bytecode keeps this exponent in range.
    // Keep malformed input deterministic without invoking an oversized shift.
    return encoded <= 64 ? (std::uint64_t{1} << (encoded - 1)) : 0;
}

void appendBinaryRegisterInstruction(std::ostringstream& out, const char* opcode, unsigned a, unsigned b, unsigned c)
{
    out << opcode << " R" << a << " R" << b << " R" << c;
}

void appendRegisterConstantInstruction(std::ostringstream& out, const char* opcode, unsigned a, unsigned b, unsigned c)
{
    out << opcode << " R" << a << " R" << b << " K" << c;
}

void appendComparisonJump(std::ostringstream& out, const char* opcode, unsigned a, std::uint32_t auxiliary, int offset)
{
    out << opcode << " R" << a << " R" << LUAU_INSN_AUX_A(auxiliary) << ' ' << relativeOffset(offset);
}
} // namespace

std::string formatLuauAssemblyInstruction(std::uint32_t instruction, std::uint32_t auxiliary)
{
    const int opcode = LUAU_INSN_OP(instruction);
    const unsigned a = LUAU_INSN_A(instruction);
    const unsigned b = LUAU_INSN_B(instruction);
    const unsigned c = LUAU_INSN_C(instruction);
    const int d = LUAU_INSN_D(instruction);
    const int e = LUAU_INSN_E(instruction);

    std::ostringstream out;
    switch (opcode)
    {
    case LOP_NOP:
        out << "NOP";
        break;
    case LOP_BREAK:
        out << "BREAK";
        break;
    case LOP_LOADNIL:
        out << "LOADNIL R" << a;
        break;
    case LOP_LOADB:
        out << "LOADB R" << a << ' ' << b;
        if (c != 0)
            out << ' ' << relativeOffset(static_cast<int>(c));
        break;
    case LOP_LOADN:
        out << "LOADN R" << a << ' ' << d;
        break;
    case LOP_LOADK:
        out << "LOADK R" << a << " K" << d;
        break;
    case LOP_MOVE:
        out << "MOVE R" << a << " R" << b;
        break;
    case LOP_GETGLOBAL:
        out << "GETGLOBAL R" << a << " K" << auxiliary;
        break;
    case LOP_SETGLOBAL:
        out << "SETGLOBAL R" << a << " K" << auxiliary;
        break;
    case LOP_GETUPVAL:
        out << "GETUPVAL R" << a << " U" << b;
        break;
    case LOP_SETUPVAL:
        out << "SETUPVAL R" << a << " U" << b;
        break;
    case LOP_CLOSEUPVALS:
        out << "CLOSEUPVALS R" << a;
        break;
    case LOP_GETIMPORT:
        out << "GETIMPORT R" << a << " K" << d;
        break;
    case LOP_GETTABLE:
        appendBinaryRegisterInstruction(out, "GETTABLE", a, b, c);
        break;
    case LOP_SETTABLE:
        appendBinaryRegisterInstruction(out, "SETTABLE", a, b, c);
        break;
    case LOP_GETTABLEKS:
        out << "GETTABLEKS R" << a << " R" << b << " K" << auxiliary;
        break;
    case LOP_SETTABLEKS:
        out << "SETTABLEKS R" << a << " R" << b << " K" << auxiliary;
        break;
    case LOP_GETTABLEN:
        out << "GETTABLEN R" << a << " R" << b << ' ' << (c + 1);
        break;
    case LOP_SETTABLEN:
        out << "SETTABLEN R" << a << " R" << b << ' ' << (c + 1);
        break;
    case LOP_NEWCLOSURE:
        out << "NEWCLOSURE R" << a << " P" << d;
        break;
    case LOP_NAMECALL:
        out << "NAMECALL R" << a << " R" << b << " K" << auxiliary;
        break;
    case LOP_CALL:
        out << "CALL R" << a << ' ' << (static_cast<int>(b) - 1) << ' ' << (static_cast<int>(c) - 1);
        break;
    case LOP_CALLFB:
        out << "CALLFB R" << a << ' ' << (static_cast<int>(b) - 1) << ' ' << (static_cast<int>(c) - 1)
            << " FB" << auxiliary;
        break;
    case LOP_RETURN:
        out << "RETURN R" << a << ' ' << (static_cast<int>(b) - 1);
        break;
    case LOP_JUMP:
        out << "JUMP " << relativeOffset(d);
        break;
    case LOP_JUMPBACK:
        out << "JUMPBACK " << relativeOffset(d);
        break;
    case LOP_JUMPIF:
        out << "JUMPIF R" << a << ' ' << relativeOffset(d);
        break;
    case LOP_JUMPIFNOT:
        out << "JUMPIFNOT R" << a << ' ' << relativeOffset(d);
        break;
    case LOP_JUMPIFEQ:
        appendComparisonJump(out, "JUMPIFEQ", a, auxiliary, d);
        break;
    case LOP_JUMPIFLE:
        appendComparisonJump(out, "JUMPIFLE", a, auxiliary, d);
        break;
    case LOP_JUMPIFLT:
        appendComparisonJump(out, "JUMPIFLT", a, auxiliary, d);
        break;
    case LOP_JUMPIFNOTEQ:
        appendComparisonJump(out, "JUMPIFNOTEQ", a, auxiliary, d);
        break;
    case LOP_JUMPIFNOTLE:
        appendComparisonJump(out, "JUMPIFNOTLE", a, auxiliary, d);
        break;
    case LOP_JUMPIFNOTLT:
        appendComparisonJump(out, "JUMPIFNOTLT", a, auxiliary, d);
        break;
    case LOP_ADD:
        appendBinaryRegisterInstruction(out, "ADD", a, b, c);
        break;
    case LOP_SUB:
        appendBinaryRegisterInstruction(out, "SUB", a, b, c);
        break;
    case LOP_MUL:
        appendBinaryRegisterInstruction(out, "MUL", a, b, c);
        break;
    case LOP_DIV:
        appendBinaryRegisterInstruction(out, "DIV", a, b, c);
        break;
    case LOP_MOD:
        appendBinaryRegisterInstruction(out, "MOD", a, b, c);
        break;
    case LOP_POW:
        appendBinaryRegisterInstruction(out, "POW", a, b, c);
        break;
    case LOP_IDIV:
        appendBinaryRegisterInstruction(out, "IDIV", a, b, c);
        break;
    case LOP_ADDK:
        appendRegisterConstantInstruction(out, "ADDK", a, b, c);
        break;
    case LOP_SUBK:
        appendRegisterConstantInstruction(out, "SUBK", a, b, c);
        break;
    case LOP_MULK:
        appendRegisterConstantInstruction(out, "MULK", a, b, c);
        break;
    case LOP_DIVK:
        appendRegisterConstantInstruction(out, "DIVK", a, b, c);
        break;
    case LOP_MODK:
        appendRegisterConstantInstruction(out, "MODK", a, b, c);
        break;
    case LOP_POWK:
        appendRegisterConstantInstruction(out, "POWK", a, b, c);
        break;
    case LOP_IDIVK:
        appendRegisterConstantInstruction(out, "IDIVK", a, b, c);
        break;
    case LOP_SUBRK:
        out << "SUBRK R" << a << " K" << b << " R" << c;
        break;
    case LOP_DIVRK:
        out << "DIVRK R" << a << " K" << b << " R" << c;
        break;
    case LOP_AND:
        appendBinaryRegisterInstruction(out, "AND", a, b, c);
        break;
    case LOP_OR:
        appendBinaryRegisterInstruction(out, "OR", a, b, c);
        break;
    case LOP_ANDK:
        appendRegisterConstantInstruction(out, "ANDK", a, b, c);
        break;
    case LOP_ORK:
        appendRegisterConstantInstruction(out, "ORK", a, b, c);
        break;
    case LOP_CONCAT:
        appendBinaryRegisterInstruction(out, "CONCAT", a, b, c);
        break;
    case LOP_NOT:
        out << "NOT R" << a << " R" << b;
        break;
    case LOP_MINUS:
        out << "MINUS R" << a << " R" << b;
        break;
    case LOP_LENGTH:
        out << "LENGTH R" << a << " R" << b;
        break;
    case LOP_NEWTABLE:
        out << "NEWTABLE R" << a << ' ' << decodedHashSize(b) << ' ' << auxiliary;
        break;
    case LOP_DUPTABLE:
        out << "DUPTABLE R" << a << " K" << d;
        break;
    case LOP_SETLIST:
        out << "SETLIST R" << a << " R" << b << ' ' << (static_cast<int>(c) - 1) << ' ' << auxiliary;
        break;
    case LOP_FORNPREP:
        out << "FORNPREP R" << a << ' ' << relativeOffset(d);
        break;
    case LOP_FORNLOOP:
        out << "FORNLOOP R" << a << ' ' << relativeOffset(d);
        break;
    case LOP_FORGLOOP:
        out << "FORGLOOP R" << a << ' ' << relativeOffset(d) << ' ' << (auxiliary & 0xffu);
        if ((auxiliary & 0x80000000u) != 0)
            out << " INEXT";
        break;
    case LOP_FORGPREP_INEXT:
        out << "FORGPREP_INEXT R" << a << ' ' << relativeOffset(d);
        break;
    case LOP_FASTCALL3:
        out << "FASTCALL3 " << a << " R" << b << " R" << LUAU_INSN_AUX_A(auxiliary)
            << " R" << LUAU_INSN_AUX_B(auxiliary) << ' ' << relativeOffset(static_cast<int>(c));
        break;
    case LOP_FORGPREP_NEXT:
        out << "FORGPREP_NEXT R" << a << ' ' << relativeOffset(d);
        break;
    case LOP_NATIVECALL:
        out << "NATIVECALL";
        break;
    case LOP_GETVARARGS:
        out << "GETVARARGS R" << a << ' ' << (static_cast<int>(b) - 1);
        break;
    case LOP_DUPCLOSURE:
        out << "DUPCLOSURE R" << a << " K" << d;
        break;
    case LOP_PREPVARARGS:
        out << "PREPVARARGS " << a;
        break;
    case LOP_LOADKX:
        out << "LOADKX R" << a << " K" << auxiliary;
        break;
    case LOP_JUMPX:
        out << "JUMPX " << relativeOffset(e);
        break;
    case LOP_FASTCALL:
        out << "FASTCALL " << a << ' ' << relativeOffset(static_cast<int>(c));
        break;
    case LOP_COVERAGE:
        out << "COVERAGE";
        break;
    case LOP_CAPTURE:
        if (a == LCT_UPVAL)
            out << "CAPTURE UPVAL U" << b;
        else if (a == LCT_REF)
            out << "CAPTURE REF R" << b;
        else if (a == LCT_VAL)
            out << "CAPTURE VAL R" << b;
        else
            out << "CAPTURE " << a << " R" << b;
        break;
    case LOP_FASTCALL1:
        out << "FASTCALL1 " << a << " R" << b << ' ' << relativeOffset(static_cast<int>(c));
        break;
    case LOP_FASTCALL2:
        out << "FASTCALL2 " << a << " R" << b << " R" << LUAU_INSN_AUX_A(auxiliary)
            << ' ' << relativeOffset(static_cast<int>(c));
        break;
    case LOP_FASTCALL2K:
        out << "FASTCALL2K " << a << " R" << b << " K" << auxiliary
            << ' ' << relativeOffset(static_cast<int>(c));
        break;
    case LOP_FORGPREP:
        out << "FORGPREP R" << a << ' ' << relativeOffset(d);
        break;
    case LOP_JUMPXEQKNIL:
        out << "JUMPXEQKNIL R" << a << ' ' << relativeOffset(d);
        if (LUAU_INSN_AUX_NOT(auxiliary))
            out << " NOT";
        break;
    case LOP_JUMPXEQKB:
        out << "JUMPXEQKB R" << a << ' ' << LUAU_INSN_AUX_KB(auxiliary) << ' ' << relativeOffset(d);
        if (LUAU_INSN_AUX_NOT(auxiliary))
            out << " NOT";
        break;
    case LOP_JUMPXEQKN:
        out << "JUMPXEQKN R" << a << " K" << LUAU_INSN_AUX_KV(auxiliary) << ' ' << relativeOffset(d);
        if (LUAU_INSN_AUX_NOT(auxiliary))
            out << " NOT";
        break;
    case LOP_JUMPXEQKS:
        out << "JUMPXEQKS R" << a << " K" << LUAU_INSN_AUX_KV(auxiliary) << ' ' << relativeOffset(d);
        if (LUAU_INSN_AUX_NOT(auxiliary))
            out << " NOT";
        break;
    case LOP_GETUDATAKS:
        out << "GETUDATAKS R" << a << " R" << b << " K" << LUAU_INSN_AUX_KV16(auxiliary);
        break;
    case LOP_SETUDATAKS:
        out << "SETUDATAKS R" << a << " R" << b << " K" << LUAU_INSN_AUX_KV16(auxiliary);
        break;
    case LOP_NAMECALLUDATA:
        out << "NAMECALLUDATA R" << a << " R" << b << " K" << LUAU_INSN_AUX_KV16(auxiliary);
        break;
    case LOP_NEWCLASSMEMBER:
        out << "NEWCLASSMEMBER R" << a << " R" << c << " K" << auxiliary;
        break;
    case LOP_CMPPROTO:
        out << "CMPPROTO R" << a << " P" << auxiliary << ' ' << relativeOffset(d);
        break;
    default:
        out << "UNKNOWN 0x" << std::hex << std::setw(8) << std::setfill('0') << instruction
            << " 0x" << std::setw(8) << auxiliary;
        break;
    }

    return out.str();
}
