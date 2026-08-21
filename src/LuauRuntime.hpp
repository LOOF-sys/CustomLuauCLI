#pragma once

#include "CompileSettings.hpp"
#include "LuauPureSymbolizer.hpp"
#include "LuauSymbolizer.hpp"
#include "RobloxEnvironment.hpp"
#include "VmCapture.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

struct lua_Debug;
struct lua_State;

struct RuntimeConfig
{
    bool sandbox = true;
    CompileSettings compile;
    std::int64_t maxInterrupts = 0;
    bool cancelOnEscape = false;
    bool symbolize = false;
    bool symbolizePure = false;
    int autonomousBranchDepth = 0;
    bool secondarySymbolicAnalysis = false;
    // Autonomous secondary runtimes accept only a precompiled binary chunk.
    // This prevents generated text from accidentally becoming an execution
    // input if the reconstruction pipeline is changed later.
    bool bytecodeOnly = false;
    bool suppressProgramOutput = false;
    std::uint64_t symbolicInstructionLimit = 0;
    std::uint64_t symbolicProgressInterval = 1'000'000;
    std::function<void(std::uint64_t, std::uint64_t)> symbolicProgressCallback;
    bool decompileAsScriptRuns = false;
    bool segmentedDecompilation = false;
    bool autoOptimize = false;
    bool devirtualize = false;
    LuaVmProfile devirtualizationProfile = LuaVmProfile::Auto;
    LuaVmArtifactPaths devirtualizationArtifacts;
    std::filesystem::path decompileOutputPath = "decompiled.lua";
    std::filesystem::path autonomousAssemblyOutputPath = "autonomous-reconstruction.luauasm";
    SymbolizerConfig symbolizer;
    PureSymbolizerConfig pureSymbolizer;
    roblox::EnvironmentConfig roblox;
    CaptureConfig capture;
};

struct ExecutionResult
{
    bool ok = false;
    int status = 0;
    std::string error;
    bool cancelled = false;
};

class LuauRuntime
{
public:
    explicit LuauRuntime(RuntimeConfig config);
    ~LuauRuntime();

    LuauRuntime(const LuauRuntime&) = delete;
    LuauRuntime& operator=(const LuauRuntime&) = delete;

    ExecutionResult runScript(
        std::string_view source,
        std::string_view chunkName,
        const std::vector<std::string>& arguments,
        bool printReturnedValues = false
    );

    ExecutionResult runReplChunk(std::string_view source, std::string_view chunkName = "=stdin");
    void prepareRepl();

    [[nodiscard]] bool hasRobloxEnvironment() const noexcept;
    [[nodiscard]] const std::vector<std::string>& robloxWarnings() const noexcept;

    [[nodiscard]] bool decompiledArtifactAvailable() const noexcept;
    [[nodiscard]] std::uint64_t decompileSegmentCount() const noexcept;
    [[nodiscard]] const std::string& decompileError() const noexcept;
    [[nodiscard]] const std::vector<std::string>& decompilerDiagnostics() const noexcept;
    [[nodiscard]] bool pureTraceArtifactAvailable() const noexcept;
    [[nodiscard]] bool pureDisassemblyArtifactAvailable() const noexcept;
    [[nodiscard]] std::uint64_t pureInstructionCount() const noexcept;
    [[nodiscard]] const std::string& pureArtifactError() const noexcept;
    [[nodiscard]] bool devirtualizationArtifactAvailable() const noexcept;
    [[nodiscard]] const std::string& devirtualizationError() const noexcept;
    [[nodiscard]] const std::vector<std::string>& devirtualizationDiagnostics() const noexcept;

private:
    struct StateCloser
    {
        void operator()(lua_State* state) const noexcept;
    };

    static void interruptCallback(lua_State* state, int gc);
    static void debugStepCallback(lua_State* state, lua_Debug* debug);
    static void protectedErrorCallback(lua_State* state);
    static void userThreadCallback(lua_State* parent, lua_State* thread);
    static int quietOutput(lua_State* state);

    [[nodiscard]] std::string compile(std::string_view source) const;
    [[nodiscard]] ExecutionResult runBytecode(
        std::string_view bytecode,
        std::string_view sourceContext,
        std::string_view chunkName,
        const std::vector<std::string>& arguments,
        bool printReturnedValues
    );
    void resetExecutionGuards();
    void runCaptureEpilogue(lua_State* thread);
    [[nodiscard]] bool runCaptureChunk(
        lua_State* thread,
        const std::filesystem::path& path,
        const char* chunkName,
        std::string& error);
    void printResults(lua_State* thread);
    [[nodiscard]] ExecutionResult makeError(lua_State* thread, int status, bool includeTrace) const;
    void startLiveDecompiler();
    void stopLiveDecompiler() noexcept;
    void finishLiveDecompiler() noexcept;
    void runDecompilerPass(
        std::uint64_t generation,
        const std::stop_token& stopToken,
        bool finalPass
    ) noexcept;
    void finishDevirtualization() noexcept;

    RuntimeConfig config_;
    std::unique_ptr<lua_State, StateCloser> globalState_;
    std::unique_ptr<LuauSymbolizer> symbolizer_;
    std::unique_ptr<LuauSymbolizer> autonomousSymbolizer_;
    std::unique_ptr<LuauPureSymbolizer> pureSymbolizer_;
    std::unique_ptr<roblox::Environment> robloxEnvironment_;
    std::unique_ptr<VmCapture> capture_;
    // A debugstep hook installed before the capture took the slot; chained
    // from debugStepCallback so --env-log and --debugger coexist.
    void (*chainedDebugStep_)(lua_State*, lua_Debug*) = nullptr;
    std::vector<std::string> robloxWarnings_;
    std::vector<std::string> decompilerDiagnostics_;
    std::string decompileError_;
    std::string devirtualizationError_;
    std::vector<std::string> devirtualizationDiagnostics_;
    bool devirtualizationArtifactAvailable_ = false;
    std::int64_t remainingInterrupts_ = 0;
    std::uint32_t escapePollCounter_ = 0;
    bool escapeCancelled_ = false;
    std::string captureStopReason_;
    // The sample thread's globals table, taken while the thread is
    // still healthy so the epilogue can run against it afterwards.
    int captureEnvRef_ = -1;
    bool secondaryLimitReached_ = false;
    std::uint64_t nextSymbolicProgress_ = 0;
    std::jthread liveDecompilerThread_;
    std::mutex liveDecompilerWaitMutex_;
    std::condition_variable liveDecompilerWaitCondition_;
    std::mutex decompilerStateMutex_;
    std::atomic<std::uint64_t> decompileGeneration_{0};
    std::size_t decompileSegmentInstructionCursor_ = 0;
    std::size_t decompileSegmentCallCursor_ = 0;
    std::uint64_t decompileSegmentIndex_ = 0;
    bool decompiledArtifactAvailable_ = false;
    bool replPrepared_ = false;
    std::string_view activeScriptSource_;
    std::string_view activeChunkName_;
    std::vector<std::string> activeScriptArguments_;
};
