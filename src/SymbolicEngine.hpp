#pragma once

#include <cstdint>

struct lua_State;

// The debugger's symbolic-execution accelerator: the `symbolic` table in the
// --debugger environment. See docs/DEBUGGER.md, "Symbolic execution".
//
// It runs inside the debugger's step hook, natively, on every instruction of
// the guest while enabled. It shadows every register, table slot and upvalue
// with the node that produced its value, so a value read from the virtual
// machine's context (a "vreg") can be followed through every Luau instruction
// that touches it -- transparently, until a write back to that context or a
// call makes it concrete, at which point the whole chain of contributing
// instructions is emitted as devirtualized output.
namespace roblox::symbolic
{
// symbolic.accelerate(true) is in effect.
[[nodiscard]] bool enabled() noexcept;

// Every VM level is its own engine (symbolic.vregs/vcontext(LX, cb, ...)); L1
// is the outermost. enabled() and speculating() are true when any level is.

// A speculative path (symbolic.jcc) is executing. Everything the debugger
// would normally report -- registrations, the environment log, the
// interrupt-driven scheduler -- must stay silent: the state it would see is
// thrown away when the path ends.
[[nodiscard]] bool speculating() noexcept;

// Creates the `symbolic` table in the debugger's memory category and parks it
// in the registry, the same way `xdebug` is.
void install(lua_State* L);

// Pushes the `symbolic` table (nil when install() never ran).
void pushApi(lua_State* L);

// Called by the debugger's step hook for every instruction, before any
// registration fires. Commits the previous instruction's effects and decodes
// this one.
void beforeInstruction(lua_State* L);

// Called after the registrations for the instruction have run. Performs a jcc
// exploration that a handler (or the autojcc option) asked for.
void afterInstruction(lua_State* L);

// The conditional jump about to execute in L's current frame.
struct JccView
{
    bool conditional = false;
    // Its condition reads a transparently-symbolized value -- at some level;
    // bit LX-1 of `levels` for each level it is symbolic at.
    bool symbolic = false;
    std::uint32_t levels = 0;
    // Instruction indices into the prototype's code.
    int pc = -1;
    int target = -1;
    int fallthrough = -1;
    // 1 = the jump will be taken, 0 = it will fall through, -1 = cannot be
    // decided without running a metamethod or a generator.
    int predicted = -1;
};
[[nodiscard]] JccView currentJcc(lua_State* L);

[[nodiscard]] bool isConditionalJump(int opcode) noexcept;
} // namespace roblox::symbolic
