#pragma once

#include "LuauSymbolizer.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct ReassemblyDecompileResult
{
    bool ok = false;
    bool cancelled = false;
    std::string source;
    std::string error;
    std::vector<std::string> diagnostics;
};

[[nodiscard]] bool decompiledSourceUsesDispatcherScaffolding(std::string_view source);

[[nodiscard]] ReassemblyDecompileResult decompileReassemblyContainer(
    std::span<const std::uint8_t> container,
    const std::function<bool()>& cancellationRequested = {}
);

[[nodiscard]] ReassemblyDecompileResult decompileRuntimeSnapshot(
    const RuntimeDecompileSnapshot& snapshot,
    const std::function<bool()>& cancellationRequested = {}
);

[[nodiscard]] bool writeDecompiledArtifact(
    std::span<const std::uint8_t> container,
    const std::filesystem::path& outputPath,
    std::string& error,
    std::vector<std::string>* diagnostics = nullptr,
    const std::function<bool()>& cancellationRequested = {},
    bool* cancelled = nullptr
);

[[nodiscard]] bool writeDecompiledArtifact(
    const RuntimeDecompileSnapshot& snapshot,
    const std::filesystem::path& outputPath,
    std::string& error,
    std::vector<std::string>* diagnostics = nullptr,
    const std::function<bool()>& cancellationRequested = {},
    bool* cancelled = nullptr,
    bool autoOptimize = false
);

[[nodiscard]] ReassemblyDecompileResult decompileSegmentedSnapshot(
    const SegmentedDecompileSnapshot& snapshot,
    std::uint64_t segmentIndex,
    const std::function<bool()>& cancellationRequested = {}
);

[[nodiscard]] bool writeSegmentedDecompiledArtifact(
    const SegmentedDecompileSnapshot& snapshot,
    std::uint64_t segmentIndex,
    const std::filesystem::path& outputPath,
    std::string& error,
    std::vector<std::string>* diagnostics = nullptr,
    const std::function<bool()>& cancellationRequested = {},
    bool* cancelled = nullptr,
    bool autoOptimize = false
);

[[nodiscard]] bool writeAutonomousReconstructionArtifact(
    const AutonomousReconstructionResult& reconstruction,
    const std::filesystem::path& assemblyOutputPath,
    const std::filesystem::path& decompileOutputPath,
    std::string& error,
    std::vector<std::string>* diagnostics = nullptr,
    const std::function<bool()>& cancellationRequested = {},
    bool* cancelled = nullptr,
    bool autoOptimize = false
);
