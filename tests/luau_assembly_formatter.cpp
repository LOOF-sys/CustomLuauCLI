#include "LuauAssemblyFormatter.hpp"

#include "Luau/Bytecode.h"

#include <cstdint>
#include <iostream>
#include <string>

namespace
{
std::uint32_t abc(LuauOpcode opcode, unsigned a, unsigned b, unsigned c)
{
    return static_cast<std::uint32_t>(opcode) | (a << 8) | (b << 16) | (c << 24);
}

std::uint32_t ad(LuauOpcode opcode, unsigned a, int d)
{
    return static_cast<std::uint32_t>(opcode) | (a << 8) | (static_cast<std::uint32_t>(static_cast<std::uint16_t>(d)) << 16);
}

std::uint32_t encE(LuauOpcode opcode, int e)
{
    return static_cast<std::uint32_t>(opcode) | (static_cast<std::uint32_t>(e) << 8);
}

bool expect(std::string actual, const char* expected)
{
    if (actual == expected)
        return true;

    std::cerr << "expected: " << expected << "\nactual:   " << actual << '\n';
    return false;
}
} // namespace

int main()
{
    if (!expect(formatLuauAssemblyInstruction(ad(LOP_LOADK, 2, 17), 0), "LOADK R2 K17")) return 1;
    if (!expect(formatLuauAssemblyInstruction(abc(LOP_GETTABLEKS, 1, 4, 9), 23), "GETTABLEKS R1 R4 K23")) return 2;
    if (!expect(formatLuauAssemblyInstruction(ad(LOP_JUMPIF, 3, -8), 0), "JUMPIF R3 -8")) return 3;
    if (!expect(formatLuauAssemblyInstruction(abc(LOP_CALL, 5, 0, 0), 0), "CALL R5 -1 -1")) return 4;
    if (!expect(formatLuauAssemblyInstruction(abc(LOP_NEWTABLE, 6, 4, 0), 12), "NEWTABLE R6 8 12")) return 5;
    if (!expect(formatLuauAssemblyInstruction(abc(LOP_FASTCALL3, 9, 2, 4), 3u | (7u << 8)), "FASTCALL3 9 R2 R3 R7 +4")) return 6;
    if (!expect(formatLuauAssemblyInstruction(abc(LOP_CAPTURE, LCT_UPVAL, 5, 0), 0), "CAPTURE UPVAL U5")) return 7;
    if (!expect(formatLuauAssemblyInstruction(ad(LOP_JUMPXEQKS, 8, 6), 44u | 0x80000000u), "JUMPXEQKS R8 K44 +6 NOT")) return 8;
    if (!expect(formatLuauAssemblyInstruction(encE(LOP_JUMPX, -70000), 0), "JUMPX -70000")) return 9;
    if (!expect(formatLuauAssemblyInstruction(ad(LOP_CMPPROTO, 2, 10), 55), "CMPPROTO R2 P55 +10")) return 10;

    std::cout << "Luau assembly formatter regressions passed\n";
    return 0;
}
