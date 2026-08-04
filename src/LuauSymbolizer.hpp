#pragma once

#include "LuaVmDevirtualizer.hpp"

#include <medal/decompiler.hpp>

#include <cstdint>
#include <memory>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

struct lua_Debug;
struct lua_State;

struct SymbolizerConfig
{
    std::string outputPath = "symbolization.txt";
    bool logAllInstructions = false;
    bool requirePureTransfers = true;
    bool writeBacktrace = false;
    bool includeFullContext = false;
    bool trackRegisterHistory = true;
    int autonomousBranchDepth = 0;
    // The autonomous replay consumes only immutable write histories, concrete
    // branch outcomes, and native/Instance observation roots.  It must not pay
    // the formatting and live-artifact costs of the interactive symbolizer.
    bool autonomousAnalysisOnly = false;
    // VM-aware analysis records compact table/register-bank transactions and
    // virtual-dispatch boundaries. It is independent of ordinary --symbolize
    // event selection and never promotes additional symbolization roots.
    bool virtualMachineAnalysisOnly = false;
    // Begin appending new immutable provenance records to mapped files while
    // enough physical memory remains for a 512 MiB system reserve plus a
    // bounded file-transfer window.
    std::uint64_t autonomousSpillFreeMemoryFloor = 756ull * 1024ull * 1024ull;
    bool pairSymbolize = false;
    bool writeTextTrace = true;
    bool writeReassembly = false;
    bool captureReassembly = false;
    bool captureFullDecompilation = false;
    bool captureFullDecompileValues = false;
    bool captureSegmentedDecompilation = false;
    bool includeDecompilerComments = true;
    bool writePureReassembly = false;
    std::uint64_t maxEvents = 0;
    std::uint64_t invalidateLocalsAfter = 0;
    std::uint64_t tableVregTime = 0;
    bool vregLearning = false;
    std::uint64_t vregOutputReinforcement = 0;
    std::uint64_t transferLimit = 0;
    std::uint64_t vregTime = 0;
    std::uint64_t symbolizeVariableCreation = 0;
    bool mathSymbolization = false;
    std::string backtraceOutputPath = "control-flow.txt";
    std::string reassemblyOutputPath = "reassembly.bin";
    std::string pureReassemblyOutputPath = "reassembly.luauasm";
    std::vector<std::string> ignoredGlobals;
    const void* robloxInstanceMetatable = nullptr;
};

struct SegmentedInstructionRecord
{
    std::uint64_t discoverySequence = 0;
    std::uint64_t executionInstruction = 0;
    std::uint32_t threadId = 0;
    std::uint32_t frameSerial = 0;
    std::int32_t functionIndex = -1;
    std::int32_t depth = 0;
    std::int32_t pc = 0;
    std::int32_t line = -1;
    std::uint32_t rawInstruction = 0;
    std::uint32_t auxiliary = 0;
    bool confirmed = false;
};

struct SegmentedCallRecord
{
    std::uint64_t executionInstruction = 0;
    std::uint32_t threadId = 0;
    std::uint32_t frameSerial = 0;
    std::int32_t functionIndex = -1;
    std::int32_t depth = 0;
    std::int32_t pc = 0;
    std::string functionExpression;
    std::vector<std::string> argumentExpressions;
    std::int32_t argumentCount = 0;
    std::int32_t returnCount = 0;
    bool instanceCall = false;
};

struct RuntimeCallHintRecord
{
    std::int32_t functionIndex = -1;
    std::int32_t pc = -1;
    std::int32_t argumentCount = -1;
    std::int32_t returnCount = -1;
    std::uint64_t observations = 0;
    std::string resolvedCallee;
};

struct RuntimeSymbolizationAnnotationRecord
{
    std::uint64_t streamIndex = 0;
    std::string text;
};

// Compact cumulative execution record used only by non-segmented live
// decompilation. Sequence is implicit in vector order, beginning at the first
// logged instruction, so repeated loop/body executions are retained.
using FullDecompileInstructionRecord = medal::ExecutionStreamInstruction;
static_assert(sizeof(FullDecompileInstructionRecord) == 12);

struct RuntimeDecompileSnapshot
{
    std::vector<std::uint8_t> compiledBytecode;
    std::string luauVersion;
    std::string chunkName;
    std::string executionError;
    std::uint32_t flags = 0;
    std::int32_t status = 0;
    std::uint64_t totalExecutedInstructions = 0;
    std::uint64_t runtimeValueObservationsDeduplicated = 0;
    std::uint64_t runtimeValueObservationsCapped = 0;
    bool includeComments = true;
    bool reconstructPrototypeScopes = false;
    // Unique executed (function, PC) locations encoded as function<<32 | PC.
    // This is bounded by static bytecode size even when a loop executes billions
    // of instructions.
    std::vector<std::uint64_t> executedBytecodeLocations;
    std::vector<RuntimeCallHintRecord> callHints;
    std::vector<RuntimeSymbolizationAnnotationRecord> symbolizationAnnotations;
    std::vector<FullDecompileInstructionRecord> instructions;
    std::vector<medal::RuntimeRegisterValue> registerValues;
    std::vector<std::string> runtimeValueStrings;
};

struct SegmentedDecompileSnapshot
{
    std::vector<std::uint8_t> compiledBytecode;
    std::string luauVersion;
    std::string chunkName;
    std::string executionError;
    std::uint32_t flags = 0;
    std::int32_t status = 0;
    std::uint64_t totalExecutedInstructions = 0;
    bool includeComments = true;
    std::vector<SegmentedInstructionRecord> instructions;
    std::vector<SegmentedCallRecord> calls;
    std::size_t nextInstructionCursor = 0;
    std::size_t nextCallCursor = 0;
    bool cumulative = false;
    bool finalSnapshot = false;
};

struct AutonomousReconstructionResult
{
    bool ok = false;
    // Function-scoped concrete-event program reconstructed from the immutable
    // versioned write graph. This preserves observations that cannot be
    // represented by one sparse static dispatcher PC.
    std::string source;
    // Canonical reconstructed autonomous survivor consumed by the final
    // LLVM/decompiler path.
    std::vector<std::uint8_t> survivingBytecode;
    // Selected original-prototype audit carrier. It preserves the exact static
    // control markers, but is not allowed to replace the concrete survivor.
    std::vector<std::uint8_t> structuredBytecode;
    std::string error;
    std::vector<std::uint64_t> allowedInstructions;
    std::vector<std::uint64_t> allowedBytecodeLocations;
    std::uint64_t totalWriteNodes = 0;
    std::uint64_t allowedWriteNodes = 0;
    std::uint64_t triggerCount = 0;
    std::uint64_t retainedTriggerCount = 0;
    std::uint64_t survivingFunctionCount = 0;
    int branchDepth = 0;
    std::uint64_t spillUsedBytes = 0;
    std::uint64_t spillMappedBytes = 0;
    std::uint64_t availableMemoryAtSpill = 0;
    bool usedFileSpill = false;
};

class LuauSymbolizer
{
public:
    explicit LuauSymbolizer(SymbolizerConfig config);
    ~LuauSymbolizer();

    LuauSymbolizer(const LuauSymbolizer&) = delete;
    LuauSymbolizer& operator=(const LuauSymbolizer&) = delete;

    void captureNativeEnvironment(lua_State* state);
    bool start(lua_State* thread, std::string_view chunkName, std::string_view compiledBytecode, std::string& error);
    void onStep(lua_State* thread, lua_Debug* debug) noexcept;
    void onThread(lua_State* parent, lua_State* thread) noexcept;
    void finish(int status, std::string_view errorMessage, bool timedOut = false) noexcept;

    [[nodiscard]] bool truncated() const noexcept;
    [[nodiscard]] std::uint64_t instructionCount() const noexcept;
    [[nodiscard]] std::uint64_t eventCount() const noexcept;
    [[nodiscard]] const std::string& outputPath() const noexcept;
    [[nodiscard]] std::vector<std::uint8_t> reassemblyContainer() const;
    // Legacy compact CLRBIN snapshot retained for container compatibility.
    // It contains the immutable compiled chunk plus status/count metadata but
    // does not carry sparse runtime call-width refinements.
    [[nodiscard]] std::vector<std::uint8_t> decompileSnapshotContainer() const;
    // Cumulative non-segmented live snapshot. Every logged execution record is
    // retained in original order; callHints are sparse width refinements.
    [[nodiscard]] RuntimeDecompileSnapshot decompileSnapshot() const;
    // Final-pass variant that transfers the large execution/value vectors out
    // of the symbolizer instead of duplicating them in peak memory.
    [[nodiscard]] RuntimeDecompileSnapshot takeDecompileSnapshot();
    [[nodiscard]] SegmentedDecompileSnapshot segmentedDecompileSnapshot(
        std::size_t instructionCursor,
        std::size_t callCursor
    ) const;
    [[nodiscard]] AutonomousReconstructionResult autonomousReconstruction() const;
    [[nodiscard]] LuaVmDevirtualizationResult devirtualize(LuaVmProfile profile) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
