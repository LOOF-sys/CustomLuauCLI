#pragma once

#include <cstddef>
#include <cstdint>

struct lua_State;

namespace roblox
{
// *** THE HOST'S GARBAGE IS COLLECTED APART FROM THE GUEST'S. *** (owner,
// 2026-10-11) The guest is the debugged script; the host is the debugger and
// the debugger's script. They share one Luau heap, but while the host runs the
// guest's collector does nothing (DebuggerAllocationScope), and before the
// guest is re-entered the host's own garbage is freed here: every object in
// the host's memory category that nothing reaches.
//
// Before this, the host's garbage waited for the guest's collector, which runs
// at the pace of the GUEST's allocation: a callback per event (csymcb, the jcc
// callback, a timer paging symbolized()) left its context and data tables
// behind, and a guest that allocated little never finished a cycle -- one
// Luraph run reached 9.9 GB with the engine's own stores at 430 MB.
//
// Nothing of the guest's is touched. Every guest object, reachable or not, is
// a root here, so a guest object is never freed and never left pointing at
// something freed (getgc can still hand the guest its unreachable objects).
// The marks are a bit of their own in each object's header, so the guest's
// collection cycle -- its colours, its gray lists, where its sweep is -- is as
// it was; a host object the guest's cycle has already reached waits for that
// cycle to end.
struct HostCollectorStats
{
    std::uint64_t collections = 0;
    std::uint64_t freedBytes = 0;
    std::uint64_t freedObjects = 0;
    double seconds = 0;
};

// Frees the unreachable objects of memory category `category` now; returns
// the bytes freed. Allocates nothing on the Luau heap.
std::size_t collectHostGarbage(lua_State* state, std::uint8_t category);

// At the end of the outermost debugger scope, before the guest is re-entered:
// collects when the host has allocated as much again as the heap held after
// the last collection (at least 8 MB), so the cost stays proportional to what
// it frees.
void hostReentry(lua_State* state, std::uint8_t category);

[[nodiscard]] HostCollectorStats hostCollectorStats() noexcept;

// *** WHAT THE HOST HOLDS OUTSIDE THE HEAP. *** (owner, 2026-10-14) A symbolic
// path's snapshot keeps the state it will put back -- the stack, the tables and
// upvalues the path changed -- in C++ memory a collection cannot see. An object
// only that holds must not be freed while the path runs: the path is put back,
// and the reference with it. A collection calls the provider, which calls
// `mark` on each value (a TValue*) it holds.
using HostValueMark = void (*)(void* collector, const void* tvalue);
using HostRootProvider = void (*)(void* collector, HostValueMark mark);
void setHostRootProvider(HostRootProvider provider) noexcept;
} // namespace roblox
