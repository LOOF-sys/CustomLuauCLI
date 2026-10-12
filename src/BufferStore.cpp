#include "BufferStore.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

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
class BufferStore
{
public:
    std::uint64_t memoryBudget = 1536ull << 20;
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
                UnmapViewOfFile(ptr);
                // give the file's space back: a sparse file's range of zeros
                FILE_ZERO_DATA_INFORMATION zero{};
                zero.FileOffset.QuadPart = static_cast<LONGLONG>(view->second.offset);
                zero.BeyondFinalZero.QuadPart = static_cast<LONGLONG>(view->second.offset + view->second.length);
                DWORD returned = 0;
                DeviceIoControl(file_, FSCTL_SET_ZERO_DATA, &zero, sizeof(zero), nullptr, 0, &returned, nullptr);
                onDisk_ -= view->second.length;
                giveBack(view->second.offset, view->second.length);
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
    };

    // a view of the file, at a range of it aligned to the system's
    // allocation granularity; null if the file cannot take it
    void* store(std::size_t nsize)
    {
        std::lock_guard lock(mutex_);
        if (!openFile())
        {
            ++refused_;
            return nullptr;
        }
        const std::uint64_t length = (nsize + granularity_ - 1) / granularity_ * granularity_;
        const std::uint64_t offset = takeRange(length);
        const std::uint64_t end = offset + length;
        HANDLE mapping = CreateFileMappingW(file_, nullptr, PAGE_READWRITE, static_cast<DWORD>(end >> 32), static_cast<DWORD>(end), nullptr);
        void* view = mapping ? MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, static_cast<DWORD>(offset >> 32), static_cast<DWORD>(offset), nsize) : nullptr;
        if (mapping)
            CloseHandle(mapping); // the view keeps the section
        if (!view)
        {
            giveBack(offset, length);
            ++refused_;
            return nullptr;
        }
        views_.emplace(view, View{offset, length, nsize});
        onDisk_ += length;
        ++stored_;
        startTrimming();
        return view;
    }

    bool openFile()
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
        const std::wstring path = std::wstring(dir) + L"custom-luau-buffers-" + std::to_wstring(GetCurrentProcessId()) + L".bin";
        // deleted when the process ends, however it ends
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
        granularity_ = info.dwAllocationGranularity ? info.dwAllocationGranularity : 65536;
        return true;
    }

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

    // *** THE READ-IN REGION. *** Every 100 ms, once the buffers in the file are
    // more than it, every page of them in memory is let go (VirtualUnlock on
    // pages that are not locked takes them out of the working set): the next
    // access reads it back in.
    void startTrimming()
    {
        if (trimming_)
            return;
        trimming_ = true;
        std::thread([this] {
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                std::lock_guard lock(mutex_);
                if (onDisk_ <= readInBudget)
                    continue;
                for (const auto& [view, range] : views_)
                    VirtualUnlock(view, static_cast<SIZE_T>(range.size));
                ++trims_;
            }
        }).detach();
    }

    HANDLE file_ = INVALID_HANDLE_VALUE;
    bool failed_ = false;
    bool trimming_ = false;
    std::uint64_t granularity_ = 65536;
    std::uint64_t fileEnd_ = 0;
    std::map<std::uint64_t, std::uint64_t> free_; // offset -> length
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

BufferStore& buffers()
{
    // never destroyed: a buffer can be freed while the process exits
    static auto* store = new BufferStore();
    return *store;
}
} // namespace

void setBufferBudget(std::uint64_t memory, std::uint64_t readIn) noexcept
{
    buffers().memoryBudget = memory;
    buffers().readInBudget = readIn;
}

void* luauAllocate(void* ud, void* ptr, std::size_t osize, std::size_t nsize)
{
    (void)ud;
    if (custom_luau_buffer_block)
        return buffers().allocate(ptr, osize, nsize);
    if (nsize == 0)
    {
        std::free(ptr);
        return nullptr;
    }
    return std::realloc(ptr, nsize);
}

BufferUse bufferUse() noexcept
{
    return buffers().use();
}
} // namespace custom_luau
