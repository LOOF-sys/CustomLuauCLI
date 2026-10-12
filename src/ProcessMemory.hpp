#pragma once

#include <cstdint>
#include <string>

namespace custom_luau
{
// The bytes this process has committed (private, not shared): what Task
// Manager's "Commit size" shows, and what the memory limit is measured on.
std::uint64_t processPrivateBytes() noexcept;

// *** THE PROCESS HAS A MEMORY LIMIT. *** (owner, 2026-10-11: 4 GB.) What can
// go to disk goes there past it: the symbolic engine's history and its
// C-symbolic output. `--memory-limit <MB>` sets it; 0 is no limit.
constexpr std::uint64_t kDefaultMemoryLimit = 4ull << 30;
void setProcessMemoryLimit(std::uint64_t bytes) noexcept;
std::uint64_t processMemoryLimit() noexcept;
// Whether the process is within 128 MB of its limit (or past it); counted in
// processMemoryLimitHits().
bool processOverMemoryLimit() noexcept;
std::uint64_t processMemoryLimitHits() noexcept;

// A walk of the process's heaps (slow: every block): bytes in blocks in use,
// bytes free inside them, how many blocks in use, and the heaps' committed
// bytes. Tells live data from memory a heap keeps after it was freed.
struct HeapUse
{
    std::uint64_t busy = 0;
    std::uint64_t free = 0;
    std::uint64_t blocks = 0;
    std::uint64_t committed = 0;
    // the block sizes holding the most bytes: size, bytes, blocks
    std::string sizes;
};
HeapUse processHeapUse() noexcept;
} // namespace custom_luau
