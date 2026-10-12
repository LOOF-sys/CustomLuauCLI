#pragma once

#include <cstddef>
#include <cstdint>

namespace custom_luau
{
// *** GUEST BUFFERS: 1.5 GB IN MEMORY, THE REST ON DISK. *** (owner,
// 2026-10-12; 1 GB + 50 MB on 2026-10-11, then no limit, then this) A `buffer` (the Roblox buffer library) larger than Luau's small
// objects is allocated here (a patched copy of Luau's lbuffer.cpp marks it):
// in memory while the buffers in memory stay under `memory` (1.5 GB), past it in
// a file -- a view of a temporary file the system pages in and out, which is
// not the process's memory -- whose pages in memory are let go every 100 ms
// once the buffers on disk are more than the read-in region (`readIn`, 100 MB).
// So buffers cannot overload RAM. `--buffer-memory <MB>` and
// `--buffer-readin <MB>` set them.
void setBufferBudget(std::uint64_t memory, std::uint64_t readIn) noexcept;

// The Luau state's allocator: Luau's own (realloc/free), with buffers held
// apart.
void* luauAllocate(void* ud, void* ptr, std::size_t osize, std::size_t nsize);

struct BufferUse
{
    std::uint64_t inMemory = 0; // bytes of buffers in memory
    std::uint64_t onDisk = 0; // bytes of buffers in the file
    std::uint64_t views = 0; // buffers in the file
    std::uint64_t stored = 0; // buffers ever placed in the file
    std::uint64_t trims = 0; // times their pages were let go
    std::uint64_t refused = 0; // buffers the file could not take (kept in memory)
};
BufferUse bufferUse() noexcept;
} // namespace custom_luau
