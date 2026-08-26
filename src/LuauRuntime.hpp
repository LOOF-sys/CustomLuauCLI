#pragma once

#include "CompileSettings.hpp"
#include "RobloxEnvironment.hpp"
#include "VmCapture.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct lua_Debug;
struct lua_State;

struct RuntimeConfig
{
    bool sandbox = true;
    CompileSettings compile;
    std::int64_t maxInterrupts = 0;
    bool cancelOnEscape = false;
    bool suppressProgramOutput = false;
    bool autoOptimize = false;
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
    RuntimeConfig config_;
    std::unique_ptr<lua_State, StateCloser> globalState_;
    std::unique_ptr<roblox::Environment> robloxEnvironment_;
    std::unique_ptr<VmCapture> capture_;
    // A debugstep hook installed before the capture took the slot; chained
    // from debugStepCallback so --envdump and --debugger coexist.
    void (*chainedDebugStep_)(lua_State*, lua_Debug*) = nullptr;
    std::vector<std::string> robloxWarnings_;
    std::int64_t remainingInterrupts_ = 0;
    std::uint32_t escapePollCounter_ = 0;
    bool escapeCancelled_ = false;
    std::string captureStopReason_;
    // The sample thread's globals table, taken while the thread is
    // still healthy so the epilogue can run against it afterwards.
    int captureEnvRef_ = -1;
    bool replPrepared_ = false;
    std::string_view activeScriptSource_;
    std::string_view activeChunkName_;
    std::vector<std::string> activeScriptArguments_;
};
