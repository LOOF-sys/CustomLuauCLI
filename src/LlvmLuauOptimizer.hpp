#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

struct LlvmLuauOptimizationStats
{
    std::uint64_t inputLines = 0;
    std::uint64_t liftedAssignments = 0;
    std::uint64_t liftedTableStores = 0;
    std::uint64_t opaqueInstructions = 0;
    std::uint64_t optimizedBlocks = 0;
    std::uint64_t emittedAssignments = 0;
};

struct LlvmLuauOptimizationResult
{
    bool ok = false;
    bool cancelled = false;
    std::string source;
    std::string error;
    std::string llvmLibrary;
    LlvmLuauOptimizationStats stats;
};

using LlvmLuauProgressCallback =
    std::function<void(std::string_view stage, std::uint64_t current, std::uint64_t total)>;

struct LlvmLuauOptimizationOptions
{
    bool optimizeTableMemory = true;
    LlvmLuauProgressCallback progressCallback;
};

// Lift Medal's execution-order Luau assembly into a typed LLVM trace IR, run
// LLVM's standard O2 pipeline, and lower the optimized values plus preserved
// opaque instructions back into valid Luau source.
[[nodiscard]] LlvmLuauOptimizationResult optimizeLuauAssemblyWithLlvm(
    std::string_view source,
    const std::function<bool()>& cancellationRequested = {},
    LlvmLuauOptimizationOptions options = {}
);

// Streaming equivalent used by full traces. Input and output must be distinct;
// output is created/truncated only after LLVM has been loaded successfully.
[[nodiscard]] LlvmLuauOptimizationResult optimizeLuauAssemblyFileWithLlvm(
    const std::filesystem::path& inputPath,
    const std::filesystem::path& outputPath,
    const std::function<bool()>& cancellationRequested = {},
    LlvmLuauOptimizationOptions options = {}
);
