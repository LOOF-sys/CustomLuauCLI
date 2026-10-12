#pragma once

#include <cstdint>
#include <string>

namespace custom_luau
{
// The bytes this process has committed (private, not shared): what Task
// Manager's "Commit size" shows. A reading for symbolic.stats; nothing is
// limited by it.
std::uint64_t processPrivateBytes() noexcept;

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
