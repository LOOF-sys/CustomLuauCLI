#pragma once

#include <cstdint>
#include <memory>
#include <string>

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

// *** INSTANCE TRACING. *** (owner, 2026-10-16) What the Roblox environment
// answers the engine about its instances, so an operation on one is an event
// by what it does to the DataModel rather than by its T-symbols: C-symbolic
// when the instance is in `game`, SC-symbolic (shadow-concrete) while one the
// program made is not. Instances are the environment's own shared pointers,
// opaque here. See docs/DEBUGGER.md, "Instance tracing".
struct InstanceOracle
{
    // The metatables of an Instance userdata and of an RBXScriptSignal (the
    // tables themselves, compared by address).
    const void* instanceMetatable = nullptr;
    const void* signalMetatable = nullptr;
    // An Instance userdata's block -> its instance; a signal's -> the
    // instance it belongs to, and its name in `signal`. Empty when gone.
    std::shared_ptr<void> (*instanceOf)(void* block) = nullptr;
    std::shared_ptr<void> (*signalOf)(void* block, std::string* signal) = nullptr;
    std::uint64_t (*idOf)(const void* instance) = nullptr;
    // The id the next instance made will have: one made during a call has
    // at least the id answered before it.
    std::uint64_t (*nextId)() = nullptr;
    // Whether the instance is `game` or descends from it.
    bool (*underGame)(const void* instance) = nullptr;
    // Whether `instance` is `ancestor` or descends from it.
    bool (*within)(const void* instance, const void* ancestor) = nullptr;
    // Whether `function` is still connected to the instance's signal
    // `member` (signal), or still its callback member `member` (OnInvoke...).
    bool (*connected)(lua_State* L, const void* instance, const std::string& member, bool signal, const void* function) = nullptr;
    // The C function behind Instance.new.
    int (*instanceNew)(lua_State* L) = nullptr;
};
void setInstanceOracle(const InstanceOracle* oracle) noexcept;

// The environment's DataModel changed: a ModelEventType (by its order in
// RobloxModel.hpp) on `instance`, with `related` the child added or removed,
// the new parent, ... Kept for the engine to classify what the running
// instruction did, and to see an instance it watches reach `game`.
void noteModelEvent(int type, const std::shared_ptr<void>& instance, const std::shared_ptr<void>& related);
} // namespace roblox::symbolic
