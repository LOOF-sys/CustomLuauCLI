#include "ProcessMemory.hpp"

#include <algorithm>
#include <map>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <psapi.h>
#else
#include <cstdio>
#include <unistd.h>
#endif

namespace custom_luau
{
namespace
{
std::uint64_t gLimit = kDefaultMemoryLimit;
std::uint64_t gHits = 0;
} // namespace

void setProcessMemoryLimit(std::uint64_t bytes) noexcept
{
    gLimit = bytes;
}

std::uint64_t processMemoryLimit() noexcept
{
    return gLimit;
}

bool processOverMemoryLimit() noexcept
{
    constexpr std::uint64_t kMargin = 128ull << 20;
    if (!gLimit)
        return false;
    const std::uint64_t used = processPrivateBytes();
    if (used + kMargin < gLimit)
        return false;
    ++gHits;
    return true;
}

std::uint64_t processMemoryLimitHits() noexcept
{
    return gHits;
}

HeapUse processHeapUse() noexcept
{
    HeapUse use;
    std::map<std::uint64_t, std::pair<std::uint64_t, std::uint64_t>> bySize;
#ifdef _WIN32
    HANDLE heaps[256];
    const DWORD count = GetProcessHeaps(256, heaps);
    for (DWORD h = 0; h < count && h < 256; ++h)
    {
        if (!HeapLock(heaps[h]))
            continue;
        PROCESS_HEAP_ENTRY entry{};
        while (HeapWalk(heaps[h], &entry))
        {
            if (entry.wFlags & PROCESS_HEAP_ENTRY_BUSY)
            {
                use.busy += entry.cbData;
                ++use.blocks;
                auto& [bytes, blocks] = bySize[entry.cbData];
                bytes += entry.cbData;
                ++blocks;
            }
            else if (entry.wFlags & PROCESS_HEAP_REGION)
                use.committed += entry.Region.dwCommittedSize;
            else if (!(entry.wFlags & PROCESS_HEAP_UNCOMMITTED_RANGE))
                use.free += entry.cbData;
        }
        HeapUnlock(heaps[h]);
    }
#endif
    std::vector<std::pair<std::uint64_t, std::pair<std::uint64_t, std::uint64_t>>> order(bySize.begin(), bySize.end());
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second.first > b.second.first; });
    for (std::size_t i = 0; i < order.size() && i < 16; ++i)
        use.sizes += std::to_string(order[i].first) + ":" + std::to_string(order[i].second.first >> 20) + "MB/" + std::to_string(order[i].second.second) + " ";
    return use;
}

std::uint64_t processPrivateBytes() noexcept
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters)))
        return 0;
    return counters.PrivateUsage;
#else
    // resident set: the second field of /proc/self/statm, in pages
    std::FILE* statm = std::fopen("/proc/self/statm", "r");
    if (!statm)
        return 0;
    unsigned long long size = 0, resident = 0;
    const int read = std::fscanf(statm, "%llu %llu", &size, &resident);
    std::fclose(statm);
    if (read != 2)
        return 0;
    return static_cast<std::uint64_t>(resident) * static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
#endif
}
} // namespace custom_luau
