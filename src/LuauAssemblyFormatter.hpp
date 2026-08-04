#pragma once

#include <cstdint>
#include <string>

// Formats one Luau bytecode instruction as an annotation-free assembly line.
// The auxiliary word must be supplied for opcodes that use AUX; it is ignored
// for all other opcodes. The returned string never contains a trailing newline.
std::string formatLuauAssemblyInstruction(std::uint32_t instruction, std::uint32_t auxiliary);
