#pragma once

#include "RobloxModel.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace roblox
{
struct ModelLoadOptions
{
    std::size_t maxFileBytes = 256u * 1024u * 1024u;
    std::size_t maxChunkBytes = 256u * 1024u * 1024u;
    std::size_t maxInstances = 2'000'000;
    std::size_t maxStringBytes = 64u * 1024u * 1024u;
};

struct ModelLoadResult
{
    bool ok = false;
    std::vector<std::shared_ptr<Instance>> roots;
    std::vector<std::string> warnings;
    std::string error;
    std::size_t instanceCount = 0;
};

[[nodiscard]] ModelLoadResult loadModelFile(
    DataModel& dataModel,
    const std::filesystem::path& path,
    const ModelLoadOptions& options = {}
);
} // namespace roblox
