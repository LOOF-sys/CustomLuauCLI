#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace custom_luau_detail
{
inline std::uint64_t availablePhysicalMemoryBytes() noexcept
{
#ifdef _WIN32
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    return GlobalMemoryStatusEx(&status) ? status.ullAvailPhys : 0;
#else
    const long pages = sysconf(_SC_AVPHYS_PAGES);
    const long pageSize = sysconf(_SC_PAGESIZE);
    if (pages <= 0 || pageSize <= 0)
        return 0;
    return static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(pageSize);
#endif
}

class AutonomousSpillController
{
public:
    explicit AutonomousSpillController(
        std::uint64_t minimumAvailableBytes,
        std::uint64_t mappingWindowBudgetOverrideBytes = 0
    )
        : minimumAvailableBytes_(minimumAvailableBytes)
        , mappingWindowBudgetOverrideBytes_(mappingWindowBudgetOverrideBytes)
    {
    }

    bool shouldSpill(std::uint64_t pendingAllocationBytes = 0) noexcept
    {
        if (spilling_)
            return true;
        if (minimumAvailableBytes_ == 0)
            return false;

        const std::uint64_t available = availablePhysicalMemoryBytes();
        if (available != 0 &&
            (available <= minimumAvailableBytes_ ||
                pendingAllocationBytes >= available - std::min(available, minimumAvailableBytes_)))
        {
            spilling_ = true;
            availableAtSpill_ = available;
        }
        return spilling_;
    }

    bool spilling() const noexcept
    {
        return spilling_;
    }

    void beginSpilling() noexcept
    {
        spilling_ = true;
        if (availableAtSpill_ == 0)
            availableAtSpill_ = availablePhysicalMemoryBytes();
    }

    std::uint64_t availableAtSpill() const noexcept
    {
        return availableAtSpill_;
    }

    std::uint64_t minimumAvailableBytes() const noexcept
    {
        return minimumAvailableBytes_;
    }

    void registerArena() noexcept
    {
        ++arenaCount_;
    }

    void unregisterArena() noexcept
    {
        if (arenaCount_ != 0)
            --arenaCount_;
    }

    // All arenas share at most the physical memory above a 512 MiB system
    // reserve, capped at 256 MiB. At the default 756 MiB spill floor this
    // permits up to 244 MiB of active file-transfer mappings and leaves the
    // requested reserve untouched. Unmapping an LRU view never removes a
    // record; every byte remains in the mapped backing file.
    std::uint64_t mappingWindowBudgetBytes() const noexcept
    {
        constexpr std::uint64_t maximumWindowBytes = 256ull * 1024ull * 1024ull;
        constexpr std::uint64_t systemReserveBytes = 512ull * 1024ull * 1024ull;
        if (mappingWindowBudgetOverrideBytes_ != 0)
            return std::min(maximumWindowBytes, mappingWindowBudgetOverrideBytes_);
        const std::uint64_t arenas = std::max<std::uint64_t>(1, arenaCount_);
        std::uint64_t available = availableAtSpill_;
        if (available == 0)
            available = availablePhysicalMemoryBytes();
        if (available == 0)
            return std::max<std::uint64_t>(1, maximumWindowBytes / arenas);
        const std::uint64_t transferable = available > systemReserveBytes
            ? std::min(maximumWindowBytes, available - systemReserveBytes)
            : 1;
        return std::max<std::uint64_t>(1, transferable / arenas);
    }

    void reset() noexcept
    {
        spilling_ = false;
        availableAtSpill_ = 0;
    }

private:
    std::uint64_t minimumAvailableBytes_ = 0;
    std::uint64_t mappingWindowBudgetOverrideBytes_ = 0;
    std::uint64_t availableAtSpill_ = 0;
    std::uint64_t arenaCount_ = 0;
    bool spilling_ = false;
};

inline std::filesystem::path spillPath(std::string_view label)
{
    static std::atomic<std::uint64_t> counter{0};
#ifdef _WIN32
    const std::uint64_t process = static_cast<std::uint64_t>(GetCurrentProcessId());
#else
    const std::uint64_t process = static_cast<std::uint64_t>(getpid());
#endif
    return std::filesystem::temp_directory_path() /
        ("custom-luau-" + std::string(label) + '-' + std::to_string(process) + '-' +
            std::to_string(counter.fetch_add(1, std::memory_order_relaxed)) + ".spill");
}

template<typename T>
class MappedRecordFile
{
    static_assert(std::is_trivially_copyable_v<T>);

public:
    MappedRecordFile(AutonomousSpillController& controller, std::string label)
        : controller_(controller)
        , label_(std::move(label))
    {
        controller_.registerArena();
    }

    MappedRecordFile(const MappedRecordFile&) = delete;
    MappedRecordFile& operator=(const MappedRecordFile&) = delete;

    ~MappedRecordFile()
    {
        reset();
        controller_.unregisterArena();
    }

    void push_back(const T& value)
    {
        initializeChunkGeometry();
        ensureChunk(size_ / chunkRecords_);
        *pointer(size_) = value;
        ++size_;
    }

    T get(std::uint64_t index) const
    {
        if (index >= size_)
            throw std::out_of_range("spill record index is out of range");
        return *pointer(index);
    }

    void set(std::uint64_t index, const T& value)
    {
        if (index >= size_)
            throw std::out_of_range("spill record index is out of range");
        *pointer(index) = value;
    }

    std::uint64_t size() const noexcept
    {
        return size_;
    }

    std::uint64_t usedBytes() const noexcept
    {
        return size_ * sizeof(T);
    }

    std::uint64_t mappedBytes() const noexcept
    {
        return static_cast<std::uint64_t>(std::count_if(
            mappedViews_.begin(),
            mappedViews_.end(),
            [](const CachedView& view) { return view.address != nullptr; }
        )) * chunkBytes_;
    }

    std::uint64_t windowBytes() const noexcept
    {
        return chunkBytes_;
    }

    const std::filesystem::path& path() const noexcept
    {
        return path_;
    }

    void reset() noexcept
    {
        unmapAllViews();
#ifdef _WIN32
        if (file_ != INVALID_HANDLE_VALUE)
        {
            CloseHandle(file_);
            file_ = INVALID_HANDLE_VALUE;
        }
#else
        if (file_ >= 0)
        {
            close(file_);
            file_ = -1;
        }
#endif
        if (!path_.empty())
        {
            std::error_code ignored;
            std::filesystem::remove(path_, ignored);
        }
        path_.clear();
        size_ = 0;
        allocatedBytes_ = 0;
        chunkRecords_ = 0;
        chunkBytes_ = 0;
        cacheSlotCount_ = 0;
        accessClock_ = 0;
    }

private:
    struct CachedView
    {
        void* address = nullptr;
        std::uint64_t chunk = std::numeric_limits<std::uint64_t>::max();
        std::uint64_t lastAccess = 0;
    };

    void initializeChunkGeometry()
    {
        if (chunkBytes_ != 0)
            return;

#ifdef _WIN32
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        const std::uint64_t pageGranularity =
            std::max<std::uint64_t>(1, info.dwAllocationGranularity);
#else
        const long pageSize = sysconf(_SC_PAGESIZE);
        const std::uint64_t pageGranularity =
            pageSize > 0 ? static_cast<std::uint64_t>(pageSize) : 4096ull;
#endif
        const std::uint64_t unit = std::lcm<std::uint64_t>(pageGranularity, sizeof(T));
        const std::uint64_t budget = controller_.mappingWindowBudgetBytes();
        // Reconstruction follows exact source-version edges, so its reads are
        // locally clustered but not monotonic. Keep several smaller views in
        // an LRU instead of repeatedly unmapping one arena-sized view. The
        // aggregate mapped size remains bounded by the controller's original
        // per-arena share of half the free memory observed at spill time.
        constexpr std::uint64_t targetCacheSlots = 8;
        const std::uint64_t bytesPerSlot = std::max<std::uint64_t>(
            unit,
            budget / targetCacheSlots
        );
        chunkBytes_ = std::max<std::uint64_t>(
            unit,
            (bytesPerSlot / unit) * unit
        );
        chunkRecords_ = std::max<std::uint64_t>(1, chunkBytes_ / sizeof(T));
        chunkBytes_ = chunkRecords_ * sizeof(T);
        cacheSlotCount_ = static_cast<std::size_t>(std::max<std::uint64_t>(
            1,
            std::min<std::uint64_t>(targetCacheSlots, budget / chunkBytes_)
        ));
        mappedViews_.reserve(cacheSlotCount_);
    }

    void openFile()
    {
        if (!path_.empty())
            return;
        initializeChunkGeometry();
        path_ = spillPath(label_);
#ifdef _WIN32
        file_ = CreateFileW(
            path_.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_RANDOM_ACCESS | FILE_FLAG_DELETE_ON_CLOSE,
            nullptr
        );
        if (file_ == INVALID_HANDLE_VALUE)
            throw std::runtime_error("unable to create autonomous spill file: " + path_.string());
#else
        file_ = open(path_.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
        if (file_ < 0)
            throw std::runtime_error("unable to create autonomous spill file: " + path_.string());
        unlink(path_.c_str());
#endif
    }

    void ensureChunk(std::uint64_t chunk)
    {
        initializeChunkGeometry();
        const std::uint64_t allocatedChunks = allocatedBytes_ / chunkBytes_;
        if (chunk < allocatedChunks)
        {
            mapChunk(chunk);
            return;
        }
        if (chunk != allocatedChunks)
            throw std::runtime_error("autonomous spill chunks must be appended in order");
        openFile();

        const std::uint64_t newSize = (chunk + 1) * chunkBytes_;
        const std::uint64_t offset = chunk * chunkBytes_;
#ifdef _WIN32
        LARGE_INTEGER end{};
        end.QuadPart = static_cast<LONGLONG>(newSize);
        if (!SetFilePointerEx(file_, end, nullptr, FILE_BEGIN) || !SetEndOfFile(file_))
            throw std::runtime_error("unable to extend autonomous spill file: " + path_.string());
#else
        if (ftruncate(file_, static_cast<off_t>(newSize)) != 0)
            throw std::runtime_error("unable to extend autonomous spill file: " + path_.string());
#endif
        (void)offset;
        allocatedBytes_ = newSize;
        mapChunk(chunk);
    }

    void unmapView(CachedView& view) const noexcept
    {
        if (!view.address)
            return;
#ifdef _WIN32
        UnmapViewOfFile(view.address);
#else
        munmap(view.address, static_cast<std::size_t>(chunkBytes_));
#endif
        view.address = nullptr;
        view.chunk = std::numeric_limits<std::uint64_t>::max();
        view.lastAccess = 0;
    }

    void unmapAllViews() const noexcept
    {
        for (CachedView& view : mappedViews_)
            unmapView(view);
        mappedViews_.clear();
    }

    void* createView(std::uint64_t chunk) const
    {
        if (chunkBytes_ == 0 || chunk >= allocatedBytes_ / chunkBytes_)
            throw std::out_of_range("autonomous spill mapping is out of range");

        const std::uint64_t offset = chunk * chunkBytes_;
#ifdef _WIN32
        HANDLE mapping = CreateFileMappingW(
            file_,
            nullptr,
            PAGE_READWRITE,
            static_cast<DWORD>(allocatedBytes_ >> 32u),
            static_cast<DWORD>(allocatedBytes_ & 0xffffffffu),
            nullptr
        );
        if (!mapping)
            throw std::runtime_error("unable to map autonomous spill file: " + path_.string());
        void* address = MapViewOfFile(
            mapping,
            FILE_MAP_ALL_ACCESS,
            static_cast<DWORD>(offset >> 32u),
            static_cast<DWORD>(offset & 0xffffffffu),
            static_cast<SIZE_T>(chunkBytes_)
        );
        CloseHandle(mapping);
        if (!address)
            throw std::runtime_error("unable to map autonomous spill view: " + path_.string());
        return address;
#else
        void* address = mmap(
            nullptr,
            static_cast<std::size_t>(chunkBytes_),
            PROT_READ | PROT_WRITE,
            MAP_SHARED,
            file_,
            static_cast<off_t>(offset)
        );
        if (address == MAP_FAILED)
            throw std::runtime_error("unable to map autonomous spill view");
        return address;
#endif
    }

    void* mapChunk(std::uint64_t chunk) const
    {
        for (CachedView& view : mappedViews_)
        {
            if (view.address && view.chunk == chunk)
            {
                view.lastAccess = ++accessClock_;
                return view.address;
            }
        }

        CachedView* destination = nullptr;
        bool appended = false;
        if (mappedViews_.size() < cacheSlotCount_)
        {
            mappedViews_.push_back({});
            destination = &mappedViews_.back();
            appended = true;
        }
        else
        {
            destination = &*std::min_element(
                mappedViews_.begin(),
                mappedViews_.end(),
                [](const CachedView& left, const CachedView& right) {
                    return left.lastAccess < right.lastAccess;
                }
            );
            unmapView(*destination);
        }

        try
        {
            destination->address = createView(chunk);
            destination->chunk = chunk;
            destination->lastAccess = ++accessClock_;
            return destination->address;
        }
        catch (...)
        {
            if (appended)
                mappedViews_.pop_back();
            throw;
        }
    }

    T* pointer(std::uint64_t index) const
    {
        const std::uint64_t chunk = index / chunkRecords_;
        const std::uint64_t within = index % chunkRecords_;
        auto* bytes = static_cast<std::byte*>(mapChunk(chunk));
        return reinterpret_cast<T*>(bytes + within * sizeof(T));
    }

    AutonomousSpillController& controller_;
    std::string label_;
    std::filesystem::path path_;
    mutable std::vector<CachedView> mappedViews_;
    mutable std::uint64_t accessClock_ = 0;
    std::size_t cacheSlotCount_ = 0;
    std::uint64_t chunkRecords_ = 0;
    std::uint64_t chunkBytes_ = 0;
    std::uint64_t size_ = 0;
    std::uint64_t allocatedBytes_ = 0;
#ifdef _WIN32
    HANDLE file_ = INVALID_HANDLE_VALUE;
#else
    int file_ = -1;
#endif
};

template<typename T>
class SpillableRecordList
{
    static_assert(std::is_trivially_copyable_v<T>);

public:
    SpillableRecordList(AutonomousSpillController& controller, std::string label)
        : controller_(controller)
        , file_(controller, std::move(label))
    {
    }

    std::uint32_t push_back(const T& value)
    {
        if (size() >= std::numeric_limits<std::uint32_t>::max())
            throw std::length_error("autonomous spill list exceeded 32-bit record indexes");

        bool useFile = controller_.spilling() || file_.size() != 0;
        if (!useFile)
        {
            // A vector can have gigabytes of already-reserved capacity whose
            // pages are committed gradually. Checking only when capacity grows
            // can therefore miss the free-memory floor for millions of appends.
            // Poll at a bounded cadence even while no allocation is requested.
            constexpr std::uint32_t memoryCheckInterval = 4096;
            const bool capacityGrowth = ram_.size() == ram_.capacity();
            if (capacityGrowth || ++appendsSinceMemoryCheck_ >= memoryCheckInterval)
            {
                std::uint64_t pending = 0;
                if (capacityGrowth)
                {
                    const std::uint64_t oldCapacity = ram_.capacity();
                    const std::uint64_t newCapacity = oldCapacity == 0 ? 1 : oldCapacity * 2;
                    pending = (newCapacity - oldCapacity) * sizeof(T);
                }
                useFile = controller_.shouldSpill(pending);
                appendsSinceMemoryCheck_ = 0;
            }
        }
        if (useFile)
            file_.push_back(value);
        else
            ram_.push_back(value);
        return static_cast<std::uint32_t>(size() - 1);
    }

    T get(std::uint32_t index) const
    {
        if (index < ram_.size())
            return ram_[index];
        return file_.get(static_cast<std::uint64_t>(index) - ram_.size());
    }

    void set(std::uint32_t index, const T& value)
    {
        if (index < ram_.size())
            ram_[index] = value;
        else
            file_.set(static_cast<std::uint64_t>(index) - ram_.size(), value);
    }

    std::uint64_t size() const noexcept
    {
        return static_cast<std::uint64_t>(ram_.size()) + file_.size();
    }

    bool empty() const noexcept
    {
        return size() == 0;
    }

    bool spilled() const noexcept
    {
        return file_.size() != 0;
    }

    std::uint64_t spillUsedBytes() const noexcept
    {
        return file_.usedBytes();
    }

    std::uint64_t spillMappedBytes() const noexcept
    {
        return file_.mappedBytes();
    }

    std::uint64_t spillWindowBytes() const noexcept
    {
        return file_.windowBytes();
    }

    const std::filesystem::path& spillPath() const noexcept
    {
        return file_.path();
    }

    void clear()
    {
        ram_.clear();
        ram_.shrink_to_fit();
        file_.reset();
        appendsSinceMemoryCheck_ = 0;
    }

private:
    AutonomousSpillController& controller_;
    std::vector<T> ram_;
    MappedRecordFile<T> file_;
    std::uint32_t appendsSinceMemoryCheck_ = 0;
};
}
