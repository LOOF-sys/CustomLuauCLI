#include "BufferStore.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <winioctl.h>
#endif

// Set by the patched copy of Luau's lbuffer.cpp while it allocates or frees a
// buffer larger than Luau's small objects (CMakeLists.txt makes the copy).
extern thread_local int custom_luau_buffer_block;

namespace custom_luau
{
namespace
{
#ifdef _WIN32
// A temporary file to place allocations in: sparse, so a range given back
// takes no disk, and deleted when the process ends, however it ends.
class TempFile
{
public:
    explicit TempFile(const wchar_t* stem)
        : stem_(stem)
    {
    }

    bool open()
    {
        if (file_ != INVALID_HANDLE_VALUE)
            return true;
        if (failed_)
            return false;
        wchar_t dir[MAX_PATH + 1] = {};
        if (!GetTempPathW(MAX_PATH, dir))
        {
            failed_ = true;
            return false;
        }
        const std::wstring path = std::wstring(dir) + stem_ + std::to_wstring(GetCurrentProcessId()) + L".bin";
        file_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
            FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (file_ == INVALID_HANDLE_VALUE)
        {
            failed_ = true;
            return false;
        }
        DWORD returned = 0;
        DeviceIoControl(file_, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &returned, nullptr);
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        granularity = info.dwAllocationGranularity ? info.dwAllocationGranularity : 65536;
        return true;
    }

    // A view of `size` bytes of the file, at a range of it aligned to the
    // system's allocation granularity; null if the file cannot take it.
    void* map(std::uint64_t size, std::uint64_t& offset, std::uint64_t& length)
    {
        if (!open())
            return nullptr;
        length = (size + granularity - 1) / granularity * granularity;
        offset = takeRange(length);
        const std::uint64_t end = offset + length;
        HANDLE mapping = CreateFileMappingW(file_, nullptr, PAGE_READWRITE, static_cast<DWORD>(end >> 32), static_cast<DWORD>(end), nullptr);
        void* view = mapping ? MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, static_cast<DWORD>(offset >> 32), static_cast<DWORD>(offset),
                                   static_cast<SIZE_T>(size))
                             : nullptr;
        if (mapping)
            CloseHandle(mapping); // the view keeps the section
        if (!view)
            giveBack(offset, length);
        return view;
    }

    void unmap(void* view, std::uint64_t offset, std::uint64_t length)
    {
        UnmapViewOfFile(view);
        // give the file's space back: a sparse file's range of zeros
        FILE_ZERO_DATA_INFORMATION zero{};
        zero.FileOffset.QuadPart = static_cast<LONGLONG>(offset);
        zero.BeyondFinalZero.QuadPart = static_cast<LONGLONG>(offset + length);
        DWORD returned = 0;
        DeviceIoControl(file_, FSCTL_SET_ZERO_DATA, &zero, sizeof(zero), nullptr, 0, &returned, nullptr);
        giveBack(offset, length);
    }

    std::uint64_t granularity = 65536;

private:
    // the first free range that fits, else the end of the file
    std::uint64_t takeRange(std::uint64_t length)
    {
        for (auto it = free_.begin(); it != free_.end(); ++it)
            if (it->second >= length)
            {
                const std::uint64_t offset = it->first;
                const std::uint64_t left = it->second - length;
                free_.erase(it);
                if (left)
                    free_.emplace(offset + length, left);
                return offset;
            }
        const std::uint64_t offset = fileEnd_;
        fileEnd_ += length;
        return offset;
    }

    void giveBack(std::uint64_t offset, std::uint64_t length)
    {
        auto [it, inserted] = free_.emplace(offset, length);
        (void)inserted;
        // join the ranges either side
        if (const auto next = std::next(it); next != free_.end() && it->first + it->second == next->first)
        {
            it->second += next->second;
            free_.erase(next);
        }
        if (it != free_.begin())
            if (const auto previous = std::prev(it); previous->first + previous->second == it->first)
            {
                previous->second += it->second;
                free_.erase(it);
            }
    }

    const wchar_t* stem_;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    bool failed_ = false;
    std::uint64_t fileEnd_ = 0;
    std::map<std::uint64_t, std::uint64_t> free_; // offset -> length
};

// *** THE WRITE BUFFER AND THE READ-IN REGION. *** Every 100 ms, once what is
// in the file is more than both together, every page of it is let go
// (VirtualUnlock on pages that are not locked takes them out of the working
// set) except the newest views, up to `write` bytes: where the allocations are
// being made. The next access to the rest reads it back.
template<class Store>
void startTrimming(Store* store, bool& started)
{
    if (started)
        return;
    started = true;
    std::thread([store] {
        for (;;)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            store->trim();
        }
    }).detach();
}
#endif

// ----------------------------------------------------------------- buffers

class BufferStore
{
public:
    std::uint64_t memoryBudget = 1400ull << 20;
    std::uint64_t writeBudget = 100ull << 20;
    std::uint64_t readInBudget = 100ull << 20;

    void* allocate(void* ptr, std::size_t osize, std::size_t nsize)
    {
        if (nsize == 0)
        {
            release(ptr, osize);
            return nullptr;
        }
        if (ptr)
        {
            // (Luau never resizes a buffer)
            void* moved = allocate(nullptr, 0, nsize);
            if (moved)
            {
                std::memcpy(moved, ptr, std::min(osize, nsize));
                release(ptr, osize);
            }
            return moved;
        }
        if (inMemory_ + nsize > memoryBudget)
            if (void* stored = store(nsize))
                return stored;
        void* block = std::malloc(nsize);
        if (block)
            inMemory_ += nsize;
        return block;
    }

    BufferUse use()
    {
        std::lock_guard lock(mutex_);
        BufferUse use;
        use.inMemory = inMemory_;
        use.onDisk = onDisk_;
        use.views = views_.size();
        use.stored = stored_;
        use.trims = trims_;
        use.refused = refused_;
        return use;
    }

#ifdef _WIN32
    void trim()
    {
        std::lock_guard lock(mutex_);
        if (onDisk_ <= readInBudget + writeBudget)
            return;
        // the newest views, up to the write buffer, stay
        std::vector<std::pair<std::uint64_t, std::pair<void*, std::uint64_t>>> bySerial;
        bySerial.reserve(views_.size());
        for (const auto& [view, range] : views_)
            bySerial.push_back({range.serial, {view, range.size}});
        std::sort(bySerial.begin(), bySerial.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::uint64_t kept = 0;
        for (const auto& [serial, view] : bySerial)
        {
            (void)serial;
            if (kept + view.second <= writeBudget)
            {
                kept += view.second;
                continue;
            }
            VirtualUnlock(view.first, static_cast<SIZE_T>(view.second));
        }
        ++trims_;
    }
#endif

private:
    void release(void* ptr, std::size_t osize)
    {
        if (!ptr)
            return;
#ifdef _WIN32
        {
            std::lock_guard lock(mutex_);
            const auto view = views_.find(ptr);
            if (view != views_.end())
            {
                file_.unmap(ptr, view->second.offset, view->second.length);
                onDisk_ -= view->second.length;
                views_.erase(view);
                return;
            }
        }
#endif
        std::free(ptr);
        inMemory_ = inMemory_ > osize ? inMemory_ - osize : 0;
    }

#ifdef _WIN32
    struct View
    {
        std::uint64_t offset = 0;
        std::uint64_t length = 0; // of the file's range
        std::uint64_t size = 0; // of the view
        std::uint64_t serial = 0; // newer: higher
    };

    void* store(std::size_t nsize)
    {
        std::lock_guard lock(mutex_);
        View range;
        void* view = file_.map(nsize, range.offset, range.length);
        if (!view)
        {
            ++refused_;
            return nullptr;
        }
        range.size = nsize;
        range.serial = ++serial_;
        views_.emplace(view, range);
        onDisk_ += range.length;
        ++stored_;
        startTrimming(this, trimming_);
        return view;
    }

    TempFile file_{L"custom-luau-buffers-"};
    bool trimming_ = false;
    std::uint64_t serial_ = 0;
    std::unordered_map<void*, View> views_;
#else
    void* store(std::size_t)
    {
        ++refused_;
        return nullptr;
    }
    std::unordered_map<void*, int> views_;
#endif

    std::mutex mutex_;
    std::uint64_t inMemory_ = 0;
    std::uint64_t onDisk_ = 0;
    std::uint64_t stored_ = 0;
    std::uint64_t trims_ = 0;
    std::uint64_t refused_ = 0;
};

// ---------------------------------------------------------- everything else

// *** THE REST OF THE HEAP, PAST ITS BUDGET, IN CHUNKS OF THE FILE. *** Luau
// asks for its pages of small objects (about 16 and 32 KB) and for anything
// larger than 1 KB at its own size, so an allocation placed in the file is
// carved out of a 64 MB view of it, rounded up to a power of two from 1 KB --
// each size its own free list, reused before the chunk grows -- and one
// larger than 32 MB is a view of its own. A block is known by its address
// (the chunk it lies in), and its size by the size Luau frees it with.
class HeapStore
{
public:
    std::uint64_t memoryBudget = 1400ull << 20;
    std::uint64_t writeBudget = 100ull << 20;
    std::uint64_t readInBudget = 100ull << 20;

    void* allocate(void* ptr, std::size_t osize, std::size_t nsize)
    {
        if (nsize == 0)
        {
            release(ptr, osize);
            return nullptr;
        }
        if (!ptr)
            return fresh(nsize);
#ifdef _WIN32
        if (inFile(ptr))
        {
            void* moved = fresh(nsize);
            if (moved)
            {
                std::memcpy(moved, ptr, std::min(osize, nsize));
                releaseInFile(ptr, osize);
            }
            return moved;
        }
        if (inMemory_ - std::min<std::uint64_t>(inMemory_, osize) + nsize > memoryBudget)
            if (void* stored = store(nsize))
            {
                std::memcpy(stored, ptr, std::min(osize, nsize));
                std::free(ptr);
                inMemory_ -= std::min<std::uint64_t>(inMemory_, osize);
                return stored;
            }
#endif
        void* block = std::realloc(ptr, nsize);
        if (block)
            inMemory_ = inMemory_ - std::min<std::uint64_t>(inMemory_, osize) + nsize;
        return block;
    }

    BufferUse use()
    {
        BufferUse use;
        use.inMemory = inMemory_;
#ifdef _WIN32
        std::lock_guard lock(mutex_);
        use.onDisk = onDisk_;
        use.views = chunks_.size();
        use.stored = stored_;
        use.trims = trims_;
        use.refused = refused_;
#endif
        return use;
    }

#ifdef _WIN32
    void trim()
    {
        std::lock_guard lock(mutex_);
        if (mapped_ <= readInBudget + writeBudget)
            return;
        std::vector<const Chunk*> order;
        order.reserve(chunks_.size());
        for (const auto& [base, chunk] : chunks_)
            order.push_back(&chunk);
        std::sort(order.begin(), order.end(), [](const Chunk* a, const Chunk* b) { return a->serial > b->serial; });
        std::uint64_t kept = 0;
        for (const Chunk* chunk : order)
        {
            if (kept + chunk->size <= writeBudget || chunk == current_)
            {
                kept += chunk->size;
                continue;
            }
            VirtualUnlock(chunk->base, static_cast<SIZE_T>(chunk->size));
        }
        ++trims_;
    }
#endif

private:
    void* fresh(std::size_t nsize)
    {
#ifdef _WIN32
        if (inMemory_ + nsize > memoryBudget)
            if (void* stored = store(nsize))
                return stored;
#endif
        void* block = std::malloc(nsize);
        if (block)
            inMemory_ += nsize;
        return block;
    }

    void release(void* ptr, std::size_t osize)
    {
        if (!ptr)
            return;
#ifdef _WIN32
        if (inFile(ptr))
        {
            releaseInFile(ptr, osize);
            return;
        }
#endif
        std::free(ptr);
        inMemory_ -= std::min<std::uint64_t>(inMemory_, osize);
    }

#ifdef _WIN32
    static constexpr std::uint64_t kChunk = 64ull << 20;
    static constexpr int kClasses = 16; // 1 KB << 0 .. 1 KB << 15 (32 MB)

    struct Chunk
    {
        char* base = nullptr;
        std::uint64_t size = 0; // of the view
        std::uint64_t offset = 0; // in the file
        std::uint64_t length = 0; // of the file's range
        std::uint64_t used = 0; // carved so far (a chunk of its own: all of it)
        std::uint64_t serial = 0; // newer: higher
        bool single = false; // one allocation larger than the largest class
    };

    static int classOf(std::size_t n)
    {
        int c = 0;
        while (c < kClasses && (1024ull << c) < n)
            ++c;
        return c; // kClasses: larger than any class
    }

    // Whether `ptr` lies in a view of the file. Only once one exists.
    bool inFile(const void* ptr)
    {
        if (!anyChunk_.load(std::memory_order_relaxed))
            return false;
        std::lock_guard lock(mutex_);
        return chunkOf(ptr) != nullptr;
    }

    Chunk* chunkOf(const void* ptr)
    {
        const auto address = reinterpret_cast<std::uintptr_t>(ptr);
        auto it = chunks_.upper_bound(address);
        if (it == chunks_.begin())
            return nullptr;
        --it;
        Chunk& chunk = it->second;
        return address < it->first + chunk.size ? &chunk : nullptr;
    }

    void* store(std::size_t nsize)
    {
        std::lock_guard lock(mutex_);
        const int c = classOf(nsize);
        void* block = nullptr;
        if (c >= kClasses)
        {
            Chunk* own = mapChunk(nsize, true);
            block = own ? own->base : nullptr;
        }
        else
        {
            const std::uint64_t size = 1024ull << c;
            if (!freeLists_[c].empty())
            {
                block = freeLists_[c].back();
                freeLists_[c].pop_back();
            }
            else
            {
                if (!current_ || current_->used + size > current_->size)
                    current_ = mapChunk(kChunk, false);
                if (current_)
                {
                    block = current_->base + current_->used;
                    current_->used += size;
                }
            }
            if (block)
                onDisk_ += size;
        }
        if (!block)
        {
            ++refused_;
            return nullptr;
        }
        ++stored_;
        return block;
    }

    Chunk* mapChunk(std::uint64_t size, bool single)
    {
        Chunk chunk;
        void* view = file_.map(size, chunk.offset, chunk.length);
        if (!view)
            return nullptr;
        chunk.base = static_cast<char*>(view);
        chunk.size = size;
        chunk.used = single ? size : 0;
        chunk.single = single;
        chunk.serial = ++serial_;
        if (single)
            onDisk_ += size;
        mapped_ += size;
        auto [it, inserted] = chunks_.emplace(reinterpret_cast<std::uintptr_t>(view), chunk);
        (void)inserted;
        anyChunk_.store(true, std::memory_order_relaxed);
        startTrimming(this, trimming_);
        return &it->second;
    }

    void releaseInFile(void* ptr, std::size_t osize)
    {
        std::lock_guard lock(mutex_);
        Chunk* chunk = chunkOf(ptr);
        if (!chunk)
            return;
        if (chunk->single)
        {
            onDisk_ -= std::min(onDisk_, chunk->size);
            mapped_ -= std::min(mapped_, chunk->size);
            file_.unmap(chunk->base, chunk->offset, chunk->length);
            chunks_.erase(reinterpret_cast<std::uintptr_t>(chunk->base));
            return;
        }
        const int c = classOf(osize);
        freeLists_[c].push_back(ptr);
        onDisk_ -= std::min<std::uint64_t>(onDisk_, 1024ull << c);
    }

    TempFile file_{L"custom-luau-heap-"};
    std::mutex mutex_;
    std::map<std::uintptr_t, Chunk> chunks_; // by base address
    std::atomic<bool> anyChunk_{false};
    Chunk* current_ = nullptr; // the chunk blocks are carved from
    std::array<std::vector<void*>, kClasses> freeLists_;
    bool trimming_ = false;
    std::uint64_t serial_ = 0;
    std::uint64_t mapped_ = 0; // bytes of views
    std::uint64_t onDisk_ = 0; // bytes of allocations held in them
    std::uint64_t stored_ = 0;
    std::uint64_t trims_ = 0;
    std::uint64_t refused_ = 0;
#endif

    // only the Luau state's thread allocates; the trimming thread reads the
    // chunks under the mutex
    std::uint64_t inMemory_ = 0;
};

BufferStore& buffers()
{
    // never destroyed: a buffer can be freed while the process exits
    static auto* store = new BufferStore();
    return *store;
}

HeapStore& heap()
{
    static auto* store = new HeapStore();
    return *store;
}
} // namespace

void setBufferBudget(std::uint64_t memory, std::uint64_t write, std::uint64_t readIn) noexcept
{
    buffers().memoryBudget = memory;
    buffers().writeBudget = write;
    buffers().readInBudget = readIn;
}

void setHeapBudget(std::uint64_t memory, std::uint64_t write, std::uint64_t readIn) noexcept
{
    heap().memoryBudget = memory;
    heap().writeBudget = write;
    heap().readInBudget = readIn;
}

void* luauAllocate(void* ud, void* ptr, std::size_t osize, std::size_t nsize)
{
    (void)ud;
    if (custom_luau_buffer_block)
        return buffers().allocate(ptr, osize, nsize);
    return heap().allocate(ptr, osize, nsize);
}

BufferUse bufferUse() noexcept
{
    return buffers().use();
}

BufferUse heapUse() noexcept
{
    return heap().use();
}
} // namespace custom_luau
