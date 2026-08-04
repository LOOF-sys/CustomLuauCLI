#pragma once

#include "LlvmLuauOptimizer.hpp"

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

struct LlvmLuauBytecodeOptimizationStats
{
    std::uint64_t inputBytes = 0;
    std::uint64_t outputBytes = 0;
    std::uint64_t functionCount = 0;
    std::uint64_t llvmMappedFunctionCount = 0;
    std::uint64_t graphInstructionCount = 0;
    std::uint64_t rewrittenInstructions = 0;
    std::uint64_t fallbackFunctions = 0;
};

struct LlvmLuauBytecodeOptimizationResult
{
    bool ok = false;
    bool cancelled = false;
    std::vector<std::uint8_t> bytecode;
    std::string error;
    std::string llvmLibrary;
    LlvmLuauOptimizationStats llvmStats;
    LlvmLuauBytecodeOptimizationStats bytecodeStats;
};

struct LlvmLuauBytecodeOptimizationOptions
{
    // Autonomous reconstruction has already selected the concrete observable
    // operations and structural control-flow sites that are allowed to reach
    // the final output.  SCCP may still regard part of that reconstructed
    // scaffold as statically dead because its register state is intentionally
    // incomplete.  Preserve those selected instruction sites instead of
    // allowing the graph serializer to discard them.
    bool preserveAutonomousSites = false;
};

struct LuauBytecodeSliceResult
{
    bool ok = false;
    std::vector<std::uint8_t> bytecode;
    std::uint64_t retainedInstructions = 0;
    std::uint64_t removedInstructions = 0;
    std::string error;
};

struct LuauObservedBranch
{
    std::uint64_t encodedLocation = 0;
    bool observedFallthrough = false;
    bool observedTarget = false;
};

// Each encoded location stores function index in the high 32 bits and Luau
// bytecode PC in the low 32 bits. Instructions outside the set are replaced by
// width-preserving NOPs; the terminal RETURN is retained to keep every
// prototype structurally executable. Pure conditionals with a single observed
// successor are concretized so removed paths cannot become reachable.
[[nodiscard]] LuauBytecodeSliceResult sliceLuauBytecodeByLocations(
    std::span<const std::uint8_t> bytecode,
    std::span<const std::uint64_t> encodedLocations,
    std::span<const LuauObservedBranch> observedBranches = {},
    bool preserveObservedConditions = false
);

// Retains complete control flow for every prototype referenced by at least one
// encoded location. Unreferenced prototypes are reduced to a terminal RETURN.
// This is the execution-safe form used before LLVM/decompilation when removing
// individual instructions would invalidate branches or register setup.
[[nodiscard]] LuauBytecodeSliceResult sliceLuauBytecodeByFunctions(
    std::span<const std::uint8_t> bytecode,
    std::span<const std::uint64_t> encodedLocations
);

[[nodiscard]] LlvmLuauBytecodeOptimizationResult optimizeLuauBytecodeWithLlvm(
    std::span<const std::uint8_t> bytecode,
    const std::function<bool()>& cancellationRequested = {},
    const LlvmLuauProgressCallback& progressCallback = {},
    LlvmLuauBytecodeOptimizationOptions options = {}
);
