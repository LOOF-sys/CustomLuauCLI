#pragma once

#include <cstddef>
#include <cstdint>

namespace custom_luau
{
// *** THE LUAU HEAP: 1.4 GB IN MEMORY, THE REST ON DISK. *** (owner,
// 2026-10-12; 1.5 GB + 100 MB earlier the same day, for buffers alone; 1 GB +
// 50 MB on 2026-10-11, then no limit)
//
// Every allocation the Luau state makes goes through luauAllocate, in two
// stores of the same shape:
//
// - BUFFERS. A `buffer` (the Roblox buffer library) larger than Luau's small
//   objects (a patched copy of Luau's lbuffer.cpp marks it).
// - EVERYTHING ELSE. Tables, strings, closures, prototypes, threads,
//   userdata and Luau's own pages of small objects -- the guest's and the
//   debugger's alike (D8: the pages a debugger callback reads in fend are never
//   collected until the guest runs again, and a large output read there took
//   the process past 8 GB).
//
// Each keeps its allocations in memory while they stay under `memory` (1.4
// GB); past it, an allocation is placed in a temporary file instead -- a view
// of the file the system pages in and out, which is not the process's memory.
// Of what is in the file, the newest `write` bytes (100 MB: the write buffer,
// where the next allocations land) stay in memory, and the rest is let go
// every 100 ms (taken out of the working set) whenever more than `readIn`
// bytes (100 MB: the read-in region) of it may be held: the next access reads
// it back. The file is deleted when the process ends, however it ends.
//
// `--buffer-memory`, `--buffer-write`, `--buffer-readin`, `--heap-memory`,
// `--heap-write` and `--heap-readin` <MB> set them.
void setBufferBudget(std::uint64_t memory, std::uint64_t write, std::uint64_t readIn) noexcept;
void setHeapBudget(std::uint64_t memory, std::uint64_t write, std::uint64_t readIn) noexcept;

// The Luau state's allocator.
void* luauAllocate(void* ud, void* ptr, std::size_t osize, std::size_t nsize);

struct BufferUse
{
    std::uint64_t inMemory = 0; // bytes in memory
    std::uint64_t onDisk = 0; // bytes placed in the file
    std::uint64_t views = 0; // views of the file (buffers: one each; the heap: its chunks)
    std::uint64_t stored = 0; // allocations ever placed in the file
    std::uint64_t trims = 0; // times its pages were let go
    std::uint64_t refused = 0; // allocations the file could not take (kept in memory)
};
BufferUse bufferUse() noexcept;
BufferUse heapUse() noexcept;
} // namespace custom_luau
