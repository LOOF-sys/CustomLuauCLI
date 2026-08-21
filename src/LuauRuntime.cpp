#include "LuauRuntime.hpp"

namespace roblox
{
void debuggerForwardDebugStep(lua_State* state, lua_Debug* ar);
}

#include "CompileOptionsView.hpp"

#include "HostLibrary.hpp"
#include "LlvmLuauBytecodeOptimizer.hpp"
#include "ReassemblyDecompiler.hpp"

#include "Luau/Compiler.h"
#include "lua.h"
#include "lualib.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>

#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#endif

namespace
{
constexpr auto kLiveDecompileInterval = std::chrono::seconds(15);

std::filesystem::path segmentedOutputPath(const std::filesystem::path& basePath, std::uint64_t index)
{
    const std::filesystem::path directory = basePath.parent_path();
    return directory / ("decompiled-seg-" + std::to_string(index) + ".lua");
}

void removeOldSegmentedOutputs(const std::filesystem::path& basePath)
{
    const std::filesystem::path directory = basePath.parent_path().empty()
        ? std::filesystem::current_path()
        : basePath.parent_path();
    std::error_code iteratorError;
    for (std::filesystem::directory_iterator iterator(directory, iteratorError), end;
         !iteratorError && iterator != end; iterator.increment(iteratorError))
    {
        if (!iterator->is_regular_file())
            continue;
        const std::string name = iterator->path().filename().string();
        if (name.starts_with("decompiled-seg-") && name.ends_with(".lua"))
        {
            std::error_code removeError;
            std::filesystem::remove(iterator->path(), removeError);
        }
    }
}

bool consumeConsoleEscape() noexcept
{
#ifdef _WIN32
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (input == nullptr || input == INVALID_HANDLE_VALUE)
        return false;

    DWORD mode = 0;
    DWORD available = 0;
    if (!GetConsoleMode(input, &mode) ||
        !GetNumberOfConsoleInputEvents(input, &available) || available == 0)
    {
        return false;
    }

    std::array<INPUT_RECORD, 32> records{};
    DWORD peeked = 0;
    if (!PeekConsoleInputW(
            input,
            records.data(),
            static_cast<DWORD>(records.size()),
            &peeked))
    {
        return false;
    }

    DWORD consumeCount = 0;
    for (DWORD index = 0; index < peeked; ++index)
    {
        const INPUT_RECORD& record = records[index];
        if (record.EventType == KEY_EVENT && record.Event.KeyEvent.bKeyDown &&
            record.Event.KeyEvent.wVirtualKeyCode == VK_ESCAPE)
        {
            consumeCount = index + 1;
            break;
        }
    }
    if (consumeCount == 0)
        return false;

    DWORD consumed = 0;
    return ReadConsoleInputW(input, records.data(), consumeCount, &consumed) != 0 &&
        consumed == consumeCount;
#else
    return false;
#endif
}
}

// Roblox answers getmetatable() on a script's environment with a string, so a
// script can neither read the real metatable nor swap it for one of its own.
// luaL_sandboxthread leaves that metatable read-only, so it is reopened just
// long enough to add the field. The C API ignores __metatable, so the host's
// own walks of the __index chain are unaffected.
void lockEnvironmentMetatable(lua_State* thread)
{
    if (!lua_getmetatable(thread, LUA_GLOBALSINDEX))
        return;
    lua_setreadonly(thread, -1, false);
    lua_pushliteral(thread, "The metatable is locked");
    lua_setfield(thread, -2, "__metatable");
    lua_setreadonly(thread, -1, true);
    lua_pop(thread, 1);
}

void LuauRuntime::StateCloser::operator()(lua_State* state) const noexcept
{
    if (state)
        lua_close(state);
}

LuauRuntime::LuauRuntime(RuntimeConfig config)
    : config_(std::move(config))
    , globalState_(luaL_newstate())
{
    if (!globalState_)
        throw std::runtime_error("unable to create the Luau VM");

    lua_State* state = globalState_.get();
    lua_callbacks(state)->userdata = this;
    lua_callbacks(state)->interrupt = config_.maxInterrupts > 0 || config_.cancelOnEscape
        ? &LuauRuntime::interruptCallback
        : nullptr;

    luaL_openlibs(state);
    HostLibrary::registerLibrary(state);

    // Roblox globals and userdata metatables have to be registered before the
    // global environment is frozen by luaL_sandbox.
    if (config_.roblox.enabled)
    {
        robloxEnvironment_ = std::make_unique<roblox::Environment>(
            state,
            config_.roblox,
            [this](std::string_view source) { return compile(source); }
        );

        std::string environmentError;
        if (!robloxEnvironment_->initialize(robloxWarnings_, environmentError))
            throw std::runtime_error(environmentError);
    }

    if (config_.suppressProgramOutput)
    {
        lua_pushcfunction(state, &LuauRuntime::quietOutput, "print");
        lua_setglobal(state, "print");
        lua_pushcfunction(state, &LuauRuntime::quietOutput, "warn");
        lua_setglobal(state, "warn");
    }

    // The debugger can turn environment logging on at runtime with
    // xdebug.envlog, so the capture object has to exist even when no capture
    // flag was passed. Everything in it stays off until something asks.
    if (config_.capture.enabled() || config_.roblox.debugger)
    {
        capture_ = std::make_unique<VmCapture>(config_.capture);
        // install() writes globals, so it has to run while the global
        // table is still writable.
        capture_->install(state);
        lua_callbacks(state)->interrupt = &LuauRuntime::interruptCallback;
        if (config_.capture.errors || config_.capture.envLog || config_.roblox.debugger)
            lua_callbacks(state)->debugprotectederror = &LuauRuntime::protectedErrorCallback;
        // Stepping is what decodes calls. It is enabled up front for
        // --env-log, and lazily by xdebug.envlog otherwise, so a debugger run
        // pays nothing for a channel it never switches on.
        if (config_.capture.envLog || config_.roblox.debugger)
        {
            // Calls are decoded from the instruction stream, so the tracer needs
            // the stepping dispatch. Enabling it on the global state means every
            // thread created from it inherits stepping, which is what covers the
            // script's own coroutines.
            lua_callbacks(state)->debugstep = &LuauRuntime::debugStepCallback;
            lua_singlestep(state, 1);
        }
    }

    if (config_.sandbox)
        luaL_sandbox(state);

    if (config_.symbolize && config_.symbolizePure)
        throw std::runtime_error("full and pure symbolization cannot be enabled together");
    if (config_.secondarySymbolicAnalysis && config_.autonomousBranchDepth <= 0)
        throw std::runtime_error("secondary symbolic analysis requires a positive branch depth");
    if (config_.secondarySymbolicAnalysis && (config_.symbolize || config_.symbolizePure))
        throw std::runtime_error("secondary symbolic analysis must run in isolation");

    if (config_.symbolize)
    {
        if (robloxEnvironment_)
            config_.symbolizer.robloxInstanceMetatable = robloxEnvironment_->instanceMetatableIdentity();

        symbolizer_ = std::make_unique<LuauSymbolizer>(config_.symbolizer);
        symbolizer_->captureNativeEnvironment(state);
        lua_callbacks(state)->debugstep = &LuauRuntime::debugStepCallback;
        lua_callbacks(state)->userthread = &LuauRuntime::userThreadCallback;
    }
    else if (config_.symbolizePure)
    {
        pureSymbolizer_ = std::make_unique<LuauPureSymbolizer>(config_.pureSymbolizer);
        pureSymbolizer_->captureNativeEnvironment(state);
        lua_callbacks(state)->debugstep = &LuauRuntime::debugStepCallback;
        lua_callbacks(state)->userthread = &LuauRuntime::userThreadCallback;
    }

    if (config_.secondarySymbolicAnalysis)
    {
        if (robloxEnvironment_)
            config_.symbolizer.robloxInstanceMetatable = robloxEnvironment_->instanceMetatableIdentity();
        config_.symbolizer.autonomousBranchDepth = config_.autonomousBranchDepth;
        config_.symbolizer.trackRegisterHistory = true;
        config_.symbolizer.autonomousAnalysisOnly = true;
        config_.symbolizer.writeTextTrace = false;
        config_.symbolizer.writeBacktrace = false;
        config_.symbolizer.writeReassembly = false;
        config_.symbolizer.captureReassembly = false;
        config_.symbolizer.captureFullDecompilation = false;
        config_.symbolizer.captureFullDecompileValues = false;
        config_.symbolizer.captureSegmentedDecompilation = false;
        config_.symbolizer.writePureReassembly = false;
        autonomousSymbolizer_ = std::make_unique<LuauSymbolizer>(config_.symbolizer);
        autonomousSymbolizer_->captureNativeEnvironment(state);
        lua_callbacks(state)->debugstep = &LuauRuntime::debugStepCallback;
        lua_callbacks(state)->userthread = &LuauRuntime::userThreadCallback;
    }
}

int LuauRuntime::quietOutput(lua_State*)
{
    return 0;
}

LuauRuntime::~LuauRuntime()
{
    stopLiveDecompiler();

    // lua_close can run GC/finalization paths that consult the callback table.
    // Member destruction would otherwise delete symbolizer_ first and only
    // close globalState_ afterward, leaving userdata/debugstep/userthread
    // pointing at a partially destroyed LuauRuntime.
    if (lua_State* state = globalState_.get())
    {
        lua_Callbacks* callbacks = lua_callbacks(state);
        callbacks->interrupt = nullptr;
        callbacks->debugstep = nullptr;
        callbacks->userthread = nullptr;
        callbacks->debugprotectederror = nullptr;
        callbacks->userdata = nullptr;
    }

    symbolizer_.reset();
    autonomousSymbolizer_.reset();
    pureSymbolizer_.reset();
    robloxEnvironment_.reset();
    globalState_.reset();
}

std::string LuauRuntime::compile(std::string_view source) const
{
    CompileOptionsView compileOptions(config_.compile);
    Luau::CompileOptions& options = compileOptions.options();
    // The live decompiler can only recover source-level local/upvalue names
    // when the compiled chunk carries full debug metadata.  Promote -g0/-g1
    // to level 2 for this private execution chunk; debug data does not alter
    // bytecode semantics, and --reassemble-pure remains annotation-free.
    if (config_.decompileAsScriptRuns)
        options.debugLevel = std::max(config_.compile.debugLevel, 2);

    if (capture_)
        return Luau::compile(std::string(capture_->onCompile(source)), options);

    return Luau::compile(std::string(source), options);
}

void LuauRuntime::runCaptureEpilogue(lua_State*)
{
    if (!capture_ || capture_->config().epiloguePath.empty() || captureEnvRef_ < 0)
        return;

    lua_State* global = globalState_.get();
    lua_State* epilogue = lua_newthread(global);
    lua_getref(global, captureEnvRef_);
    lua_setfenv(global, -2);

    // The run guards are what stopped the script; leaving them armed
    // would stop the epilogue on its first interrupt too.
    std::unique_ptr<VmCapture> parked;
    parked.swap(capture_);
    std::string error;
    const bool ok = runCaptureChunk(epilogue, parked->config().epiloguePath,
                                    "@capture-epilogue", error);
    parked.swap(capture_);
    lua_pop(global, 1);
    if (!ok)
        std::cerr << "warning: " << error << '\n';
}

bool LuauRuntime::runCaptureChunk(
    lua_State* thread,
    const std::filesystem::path& path,
    const char* chunkName,
    std::string& error)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        error = std::string("cannot read ") + chunkName + ": " + path.string();
        return false;
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    const std::string source = buffer.str();

    // The prelude is host scaffolding, not part of the sample; routing it
    // through the capture would file it as one of the chunks the sample
    // compiled and could match it against a substitution.
    std::unique_ptr<VmCapture> parked;
    parked.swap(capture_);
    const std::string bytecode = compile(source);
    parked.swap(capture_);

    if (luau_load(thread, chunkName, bytecode.data(), bytecode.size(), 0) != LUA_OK)
    {
        error = std::string(chunkName) + " failed to compile: ";
        error += lua_tostring(thread, -1) ? lua_tostring(thread, -1) : "unknown error";
        lua_pop(thread, 1);
        return false;
    }
    if (lua_pcall(thread, 0, 0, 0) != LUA_OK)
    {
        error = std::string(chunkName) + " failed: ";
        error += lua_tostring(thread, -1) ? lua_tostring(thread, -1) : "unknown error";
        lua_pop(thread, 1);
        return false;
    }
    return true;
}

void LuauRuntime::resetExecutionGuards()
{
    remainingInterrupts_ = config_.maxInterrupts;
    escapePollCounter_ = 0;
    escapeCancelled_ = false;
    secondaryLimitReached_ = false;
    nextSymbolicProgress_ = config_.symbolicProgressInterval;
}

void LuauRuntime::interruptCallback(lua_State* state, int gc)
{
    // Luau uses non-negative values for GC-related interrupt callbacks.
    if (gc >= 0)
        return;

    auto* runtime = static_cast<LuauRuntime*>(lua_callbacks(state)->userdata);
    if (!runtime)
        return;

    if (runtime->config_.cancelOnEscape && consumeConsoleEscape())
    {
        runtime->escapeCancelled_ = true;
        luaL_error(state, "execution cancelled by Escape");
    }

    if (runtime->capture_)
    {
        if (const char* reason = runtime->capture_->poll(state))
        {
            runtime->captureStopReason_ = reason;
            luaL_error(state, "%s", reason);
        }
    }

    if (runtime->config_.maxInterrupts == 0)
        return;

    if (runtime->remainingInterrupts_ > 0)
        --runtime->remainingInterrupts_;

    if (runtime->remainingInterrupts_ == 0)
        luaL_error(state, "execution limit exceeded (--symbolize field 12: max interrupts)");
}

void LuauRuntime::protectedErrorCallback(lua_State* state)
{
    auto* runtime = static_cast<LuauRuntime*>(lua_callbacks(state)->userdata);
    if (runtime && runtime->capture_)
        runtime->capture_->onProtectedError(state);
}

void LuauRuntime::debugStepCallback(lua_State* state, lua_Debug* debug)
{
    auto* runtime = static_cast<LuauRuntime*>(lua_callbacks(state)->userdata);
    if (!runtime)
        return;

    if (runtime->config_.cancelOnEscape &&
        ++runtime->escapePollCounter_ >= 64)
    {
        runtime->escapePollCounter_ = 0;
        if (consumeConsoleEscape())
        {
            runtime->escapeCancelled_ = true;
            luaL_error(state, "execution cancelled by Escape");
        }
    }

    if (runtime->capture_ && runtime->capture_->wantsEnvLog())
        runtime->capture_->onEnvStep(state);

    // The debugger needs every step too, but only one of the two may drive it.
    // When the debugger owns the hook it chains here itself, and forwarding
    // again would deliver every step twice.
    if (runtime->robloxEnvironment_ &&
        lua_callbacks(state)->debugstep == &LuauRuntime::debugStepCallback)
        roblox::debuggerForwardDebugStep(state, debug);

    if (runtime->symbolizer_)
        runtime->symbolizer_->onStep(state, debug);
    if (runtime->pureSymbolizer_)
        runtime->pureSymbolizer_->onStep(state, debug);
    if (runtime->autonomousSymbolizer_)
        runtime->autonomousSymbolizer_->onStep(state, debug);
    if (runtime->config_.secondarySymbolicAnalysis &&
        runtime->config_.symbolicProgressCallback &&
        runtime->config_.symbolicProgressInterval != 0 &&
        runtime->autonomousSymbolizer_)
    {
        const std::uint64_t count = runtime->autonomousSymbolizer_->instructionCount();
        if (count >= runtime->nextSymbolicProgress_)
        {
            const std::uint64_t interval = runtime->config_.symbolicProgressInterval;
            runtime->nextSymbolicProgress_ = count >
                    std::numeric_limits<std::uint64_t>::max() - interval
                ? std::numeric_limits<std::uint64_t>::max()
                : count + interval;
            try
            {
                runtime->config_.symbolicProgressCallback(
                    count,
                    runtime->config_.symbolicInstructionLimit
                );
            }
            catch (...)
            {
                // Diagnostics must never affect bytecode execution.
            }
        }
    }
    if (runtime->config_.secondarySymbolicAnalysis &&
        runtime->config_.symbolicInstructionLimit != 0 &&
        runtime->autonomousSymbolizer_ &&
        runtime->autonomousSymbolizer_->instructionCount() >=
            runtime->config_.symbolicInstructionLimit)
    {
        runtime->secondaryLimitReached_ = true;
        luaL_error(state, "secondary symbolic replay reached the primary trace boundary");
    }
}

void LuauRuntime::userThreadCallback(lua_State* parent, lua_State* thread)
{
    lua_State* callbackState = thread ? thread : parent;
    if (!callbackState)
        return;

    auto* runtime = static_cast<LuauRuntime*>(lua_callbacks(callbackState)->userdata);
    if (runtime && runtime->symbolizer_)
        runtime->symbolizer_->onThread(parent, thread);
    if (runtime && runtime->pureSymbolizer_)
        runtime->pureSymbolizer_->onThread(parent, thread);
    if (runtime && runtime->autonomousSymbolizer_)
        runtime->autonomousSymbolizer_->onThread(parent, thread);
}

void LuauRuntime::printResults(lua_State* thread)
{
    const int resultCount = lua_gettop(thread);
    if (resultCount == 0)
        return;

    luaL_checkstack(thread, resultCount + 1, "too many returned values");
    lua_getglobal(thread, "print");
    lua_insert(thread, 1);

    if (lua_pcall(thread, resultCount, 0, 0) != LUA_OK)
        lua_pop(thread, 1);
}

ExecutionResult LuauRuntime::makeError(lua_State* thread, int status, bool includeTrace) const
{
    ExecutionResult result;
    result.ok = false;
    result.status = status;

    if (status == LUA_YIELD)
    {
        result.error = "thread yielded unexpectedly";
    }
    else if (const char* message = lua_tostring(thread, -1))
    {
        result.error = message;
    }
    else
    {
        result.error = "Luau execution failed with status " + std::to_string(status);
    }

    if (includeTrace)
    {
        result.error += "\nstack backtrace:\n";
        result.error += lua_debugtrace(thread);
    }

    return result;
}

void LuauRuntime::startLiveDecompiler()
{
    if (!config_.decompileAsScriptRuns || (!symbolizer_ && !pureSymbolizer_))
        return;

    stopLiveDecompiler();

    {
        std::lock_guard stateLock(decompilerStateMutex_);
        decompiledArtifactAvailable_ = false;
        decompileError_.clear();
        decompilerDiagnostics_.clear();
        decompileSegmentInstructionCursor_ = 0;
        decompileSegmentCallCursor_ = 0;
        decompileSegmentIndex_ = 0;
    }

    // Do not leave a completed artifact from a previous run looking current.
    // Remove it outright: creating a zero-byte placeholder here makes the
    // final output appear to have been published before the LLVM/decompiler
    // pipeline has actually completed.
    if (!config_.decompileOutputPath.parent_path().empty())
    {
        std::error_code directoryError;
        std::filesystem::create_directories(config_.decompileOutputPath.parent_path(), directoryError);
    }
    if (config_.segmentedDecompilation)
    {
        removeOldSegmentedOutputs(config_.decompileOutputPath);
        std::error_code removeError;
        std::filesystem::remove(config_.decompileOutputPath, removeError);
    }
    else
    {
        std::error_code removeError;
        std::filesystem::remove(config_.decompileOutputPath, removeError);
    }
    if (config_.autonomousBranchDepth > 0)
    {
        std::error_code removeError;
        std::filesystem::remove(config_.autonomousAssemblyOutputPath, removeError);
        for (const char* extension : {
                 ".luauc",
                 ".optimized.luauc",
                 ".structured.lua",
                 ".structured.luauc",
             })
        {
            std::filesystem::path obsolete = config_.autonomousAssemblyOutputPath;
            obsolete.replace_extension(extension);
            removeError.clear();
            std::filesystem::remove(obsolete, removeError);
        }
    }

    const std::uint64_t generation = decompileGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (!config_.segmentedDecompilation)
    {
        // Full-file decompilation always rebuilds the complete execution stream.
        // It runs exactly once after execution so an interval cannot publish a
        // misleading partial file or repeatedly redo an increasingly large trace.
        return;
    }

    liveDecompilerThread_ = std::jthread([this, generation](std::stop_token stopToken) {
        std::unique_lock waitLock(liveDecompilerWaitMutex_);
        while (!stopToken.stop_requested() &&
               decompileGeneration_.load(std::memory_order_acquire) == generation)
        {
            const bool stopped = liveDecompilerWaitCondition_.wait_for(
                waitLock,
                kLiveDecompileInterval,
                [this, generation, &stopToken] {
                    return stopToken.stop_requested() ||
                        decompileGeneration_.load(std::memory_order_acquire) != generation;
                }
            );
            if (stopped)
                break;

            waitLock.unlock();
            runDecompilerPass(generation, stopToken, false);
            waitLock.lock();
        }
    });
}

void LuauRuntime::stopLiveDecompiler() noexcept
{
    decompileGeneration_.fetch_add(1, std::memory_order_acq_rel);
    if (liveDecompilerThread_.joinable())
    {
        liveDecompilerThread_.request_stop();
        liveDecompilerWaitCondition_.notify_all();
        liveDecompilerThread_.join();
    }
    liveDecompilerThread_ = std::jthread{};
}

void LuauRuntime::finishLiveDecompiler() noexcept
{
    if (!config_.decompileAsScriptRuns || (!symbolizer_ && !pureSymbolizer_))
    {
        stopLiveDecompiler();
        return;
    }

    // Advancing the generation invalidates an in-flight segmented result before
    // the final worker starts. Medal observes the same generation through its
    // cooperative cancellation callback and abandons stale work. Full-file mode
    // has no periodic worker and reaches this path for its only decompiler pass.
    const std::uint64_t finalGeneration =
        decompileGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1;

    if (liveDecompilerThread_.joinable())
    {
        liveDecompilerThread_.request_stop();
        liveDecompilerWaitCondition_.notify_all();
    }

    // Start the mandatory final pass immediately, without first waiting for a
    // stale segmented pass to unwind.
    std::jthread finalThread([this, finalGeneration](std::stop_token stopToken) {
        runDecompilerPass(finalGeneration, stopToken, true);
    });

    if (liveDecompilerThread_.joinable())
        liveDecompilerThread_.join();
    liveDecompilerThread_ = std::jthread{};

    finalThread.join();
}

void LuauRuntime::finishDevirtualization() noexcept
{
    devirtualizationArtifactAvailable_ = false;
    devirtualizationError_.clear();
    devirtualizationDiagnostics_.clear();
    if (!config_.devirtualize || !symbolizer_)
        return;

    try
    {
        LuaVmDevirtualizationResult result = symbolizer_->devirtualize(
            config_.devirtualizationProfile);
        if (!result.ok)
        {
            if (!result.source.empty())
            {
                LuaVmDevirtualizationResult draft;
                draft.ok = true;
                draft.source = std::move(result.source);
                draft.semanticIr = std::move(result.semanticIr);
                draft.report = std::move(result.report);
                if (!draft.report.empty() && draft.report.back() != '\n')
                    draft.report.push_back('\n');
                draft.report += "status: rejected draft\nerror: " + result.error + "\n";

                LuaVmArtifactPaths draftPaths = config_.devirtualizationArtifacts;
                const std::filesystem::path requested = draftPaths.source;
                draftPaths.source = requested.parent_path() /
                    (requested.stem().string() + ".draft" + requested.extension().string());
                draftPaths.bytecode.clear();
                std::string ignoredWriteError;
                if (writeLuaVmDevirtualizationArtifacts(
                        draft, draftPaths, ignoredWriteError))
                {
                    devirtualizationDiagnostics_.push_back(
                        "published rejected VM draft to " + draftPaths.source.string());
                }
            }
            devirtualizationError_ = result.error.empty()
                ? "VM devirtualization did not produce an artifact"
                : std::move(result.error);
            return;
        }
        std::string writeError;
        if (!writeLuaVmDevirtualizationArtifacts(
                result, config_.devirtualizationArtifacts, writeError))
        {
            devirtualizationError_ = std::move(writeError);
            return;
        }
        std::ostringstream summary;
        summary << "detected " << luaVmProfileName(result.detectedProfile)
                << "; recovered " << result.virtualInstructions
                << " virtual instruction(s) across " << result.virtualFunctions
                << " virtual function(s), with " << result.virtualRegisterReads
                << " vreg read(s), " << result.virtualRegisterWrites
                << " vreg write(s), " << result.retainedCalls
                << " retained call(s), and " << result.retainedBranches
                << " retained branch(es)";
        devirtualizationDiagnostics_.push_back(summary.str());
        if (result.usedFileSpill)
        {
            devirtualizationDiagnostics_.push_back(
                "VM trace provenance used bounded mapped-file spill storage"
            );
        }
        devirtualizationArtifactAvailable_ = true;
    }
    catch (const std::exception& exception)
    {
        devirtualizationError_ = exception.what();
    }
    catch (...)
    {
        devirtualizationError_ = "unknown VM devirtualization failure";
    }
}

void LuauRuntime::runDecompilerPass(
    std::uint64_t generation,
    const std::stop_token& stopToken,
    bool finalPass
) noexcept
{
    const auto cancelled = [this, generation, &stopToken] {
        return stopToken.stop_requested() ||
            decompileGeneration_.load(std::memory_order_acquire) != generation;
    };

    try
    {
        if (cancelled())
            return;

        std::string error;
        std::vector<std::string> diagnostics;
        bool wasCancelled = false;
        bool written = false;
        std::size_t nextInstructionCursor = 0;
        std::size_t nextCallCursor = 0;
        std::uint64_t completedSegmentIndex = 0;

        if (config_.segmentedDecompilation)
        {
            std::size_t instructionCursor = 0;
            std::size_t callCursor = 0;
            std::uint64_t nextSegmentIndex = 0;
            {
                std::lock_guard stateLock(decompilerStateMutex_);
                // Interval segments are deltas.  The mandatory completion pass
                // deliberately starts at zero so the last numbered artifact is
                // a self-contained snapshot rather than only the small tail
                // left after the preceding interval.
                instructionCursor = finalPass ? 0 : decompileSegmentInstructionCursor_;
                callCursor = finalPass ? 0 : decompileSegmentCallCursor_;
                nextSegmentIndex = decompileSegmentIndex_ + 1;
            }

            SegmentedDecompileSnapshot snapshot =
                symbolizer_->segmentedDecompileSnapshot(instructionCursor, callCursor);
            snapshot.cumulative = finalPass;
            snapshot.finalSnapshot = finalPass;

            const std::filesystem::path outputPath =
                segmentedOutputPath(config_.decompileOutputPath, nextSegmentIndex);
            written = writeSegmentedDecompiledArtifact(
                snapshot,
                nextSegmentIndex,
                outputPath,
                error,
                &diagnostics,
                cancelled,
                &wasCancelled,
                config_.autoOptimize
            );
            nextInstructionCursor = snapshot.nextInstructionCursor;
            nextCallCursor = snapshot.nextCallCursor;
            completedSegmentIndex = nextSegmentIndex;
        }
        else
        {
            if (config_.autonomousBranchDepth > 0)
            {
                const RuntimeDecompileSnapshot snapshot = pureSymbolizer_
                    ? pureSymbolizer_->takeInstrumentedBytecodeSnapshot()
                    : symbolizer_->takeDecompileSnapshot();
                if (snapshot.compiledBytecode.empty())
                {
                    error = pureSymbolizer_ && !pureSymbolizer_->artifactError().empty()
                        ? pureSymbolizer_->artifactError()
                        : "the instruction tracer did not expose the first-pass snapshot";
                    written = false;
                }
                else
                {
                    // The secondary VM must receive complete control flow for
                    // every prototype it can execute. Drop wholly unobserved
                    // prototypes, but keep each observed prototype intact;
                    // instruction-level NOP slicing before replay can expose a
                    // different branch with missing register setup.
                    std::vector<std::uint8_t> secondaryBytecode = snapshot.compiledBytecode;
                    bool bytecodeReady = true;
                    LuauBytecodeSliceResult instrumentedFunctions;
                    if (!snapshot.executedBytecodeLocations.empty())
                    {
                        instrumentedFunctions = sliceLuauBytecodeByFunctions(
                            secondaryBytecode,
                            snapshot.executedBytecodeLocations
                        );
                        if (!instrumentedFunctions.ok)
                        {
                            error = instrumentedFunctions.error.empty()
                                ? "unable to lower the instrumented prototype set before autonomous replay"
                                : std::move(instrumentedFunctions.error);
                            bytecodeReady = false;
                        }
                        else
                            secondaryBytecode = std::move(instrumentedFunctions.bytecode);
                    }
                    std::ostringstream instrumentationSummary;
                    instrumentationSummary << "primary instrumentation observed "
                        << snapshot.executedBytecodeLocations.size()
                        << " unique executed bytecode location(s); "
                        << instrumentedFunctions.retainedInstructions
                        << " instruction(s) in observed prototypes entered the first function-scoped IR/LLVM pass and unobserved prototypes were reduced to terminal returns";
                    diagnostics.push_back(instrumentationSummary.str());
                    if (bytecodeReady && config_.autoOptimize)
                    {
                        LlvmLuauBytecodeOptimizationResult optimized =
                            optimizeLuauBytecodeWithLlvm(
                                secondaryBytecode,
                                cancelled,
                                [](std::string_view stage, std::uint64_t current, std::uint64_t total) {
                                    std::cerr << "autonomous first LLVM: " << stage;
                                    if (total != 0)
                                        std::cerr << ' ' << current << '/' << total;
                                    else if (current != 0)
                                        std::cerr << ' ' << current;
                                    std::cerr << '\n' << std::flush;
                                }
                            );
                        if (!optimized.ok)
                        {
                            wasCancelled = optimized.cancelled;
                            error = optimized.error.empty()
                                ? "LLVM could not round-trip the first-pass Luau bytecode"
                                : std::move(optimized.error);
                            bytecodeReady = false;
                        }
                        else
                        {
                            secondaryBytecode = std::move(optimized.bytecode);
                            std::ostringstream summary;
                            summary << "first bytecode/LLVM round trip (O2): "
                                    << optimized.bytecodeStats.functionCount << " function(s), "
                                    << optimized.bytecodeStats.graphInstructionCount
                                    << " graph instruction(s), "
                                    << optimized.bytecodeStats.rewrittenInstructions
                                    << " instruction(s) rewritten, "
                                    << optimized.bytecodeStats.fallbackFunctions
                                    << " function(s) retained without local graph rewrites; "
                                    << optimized.bytecodeStats.inputBytes << " -> "
                                    << optimized.bytecodeStats.outputBytes << " byte(s); library "
                                    << optimized.llvmLibrary;
                            diagnostics.push_back(summary.str());
                        }
                    }
                    else if (bytecodeReady)
                    {
                        diagnostics.emplace_back(
                            "first Luau bytecode round trip retained the unoptimized bytecode because LLVM end optimization is disabled"
                        );
                    }

                    if (bytecodeReady && !wasCancelled && !cancelled())
                    {
                        auto makeSecondary = [&] {
                            RuntimeConfig secondaryConfig = config_;
                            secondaryConfig.symbolize = false;
                            secondaryConfig.symbolizePure = false;
                            secondaryConfig.secondarySymbolicAnalysis = true;
                            secondaryConfig.bytecodeOnly = true;
                            secondaryConfig.suppressProgramOutput = true;
                            secondaryConfig.decompileAsScriptRuns = false;
                            secondaryConfig.segmentedDecompilation = false;
                            secondaryConfig.autoOptimize = false;
                            if (!snapshot.executionError.empty())
                            {
                                secondaryConfig.symbolicInstructionLimit =
                                    snapshot.totalExecutedInstructions;
                            }
                            else if (snapshot.totalExecutedInstructions >
                                (std::numeric_limits<std::uint64_t>::max() - 1024) / 2)
                            {
                                secondaryConfig.symbolicInstructionLimit =
                                    std::numeric_limits<std::uint64_t>::max();
                            }
                            else
                            {
                                secondaryConfig.symbolicInstructionLimit =
                                    snapshot.totalExecutedInstructions * 2 + 1024;
                            }
                            secondaryConfig.symbolizer.trackRegisterHistory = true;
                            secondaryConfig.symbolizer.autonomousBranchDepth =
                                config_.autonomousBranchDepth;
                            secondaryConfig.symbolicProgressInterval = 1'000'000;
                            secondaryConfig.symbolicProgressCallback =
                                [](std::uint64_t count, std::uint64_t limit) {
                                    std::cerr << "autonomous symbolic replay: " << count
                                              << " instruction(s)";
                                    if (limit != 0)
                                        std::cerr << " / " << limit << " safety limit";
                                    std::cerr << '\n' << std::flush;
                                };
                            return std::make_unique<LuauRuntime>(std::move(secondaryConfig));
                        };

                        std::unique_ptr<LuauRuntime> secondary = makeSecondary();
                        std::cerr << "autonomous symbolic replay: starting optimized Luau bytecode"
                                  << '\n' << std::flush;
                        const std::string_view binary{
                            reinterpret_cast<const char*>(secondaryBytecode.data()),
                            secondaryBytecode.size()
                        };
                        ExecutionResult secondaryResult = secondary->runBytecode(
                            binary,
                            activeScriptSource_,
                            activeChunkName_.empty()
                                ? std::string_view{"=autonomous-secondary-bytecode"}
                                : activeChunkName_,
                            activeScriptArguments_,
                            false
                        );
                        if (secondary->autonomousSymbolizer_)
                        {
                            std::cerr << "autonomous symbolic replay: finished after "
                                      << secondary->autonomousSymbolizer_->instructionCount()
                                      << " instruction(s)" << '\n' << std::flush;
                        }
                        const bool acceptedPartialReplay = !secondaryResult.ok &&
                            !snapshot.executionError.empty() &&
                            secondary->autonomousSymbolizer_;
                        if (acceptedPartialReplay)
                        {
                            diagnostics.emplace_back(
                                secondary->secondaryLimitReached_
                                    ? "secondary symbolic pass stopped at the primary partial-trace boundary"
                                    : "secondary symbolic pass retained provenance up to the primary execution failure"
                            );
                        }
                        if (!secondaryResult.ok && !acceptedPartialReplay)
                        {
                            error = "secondary symbolic bytecode execution failed: " +
                                secondaryResult.error;
                            written = false;
                        }
                        else if (!secondary->autonomousSymbolizer_)
                        {
                            error = "the secondary symbolic register graph is unavailable";
                            written = false;
                        }
                        else
                        {
                            const AutonomousReconstructionResult reconstruction =
                                secondary->autonomousSymbolizer_->autonomousReconstruction();
                            std::vector<std::string> reconstructionDiagnostics;
                            written = writeAutonomousReconstructionArtifact(
                                reconstruction,
                                config_.autonomousAssemblyOutputPath,
                                config_.decompileOutputPath,
                                error,
                                &reconstructionDiagnostics,
                                cancelled,
                                &wasCancelled,
                                config_.autoOptimize
                            );
                            diagnostics.emplace_back(
                                "secondary symbolic pass executed first-pass Luau bytecode directly with register provenance enabled"
                            );
                            diagnostics.insert(
                                diagnostics.end(),
                                std::make_move_iterator(reconstructionDiagnostics.begin()),
                                std::make_move_iterator(reconstructionDiagnostics.end())
                            );
                        }
                    }
                }
            }
            else
            {
                const RuntimeDecompileSnapshot snapshot = pureSymbolizer_
                    ? pureSymbolizer_->takeInstrumentedBytecodeSnapshot()
                    : symbolizer_->takeDecompileSnapshot();
                if (snapshot.compiledBytecode.empty())
                {
                    if (!cancelled())
                    {
                        std::lock_guard stateLock(decompilerStateMutex_);
                        decompileError_ = pureSymbolizer_ && !pureSymbolizer_->artifactError().empty()
                            ? pureSymbolizer_->artifactError()
                            : "the symbolizer did not expose a decompilation snapshot";
                    }
                    return;
                }

                written = writeDecompiledArtifact(
                    snapshot,
                    config_.decompileOutputPath,
                    error,
                    &diagnostics,
                    cancelled,
                    &wasCancelled,
                    config_.autoOptimize
                );
            }
        }

        if (wasCancelled || cancelled())
            return;

        std::lock_guard stateLock(decompilerStateMutex_);
        if (decompileGeneration_.load(std::memory_order_acquire) != generation)
            return;

        decompilerDiagnostics_ = std::move(diagnostics);
        if (written)
        {
            if (config_.segmentedDecompilation)
            {
                decompileSegmentInstructionCursor_ = nextInstructionCursor;
                decompileSegmentCallCursor_ = nextCallCursor;
                decompileSegmentIndex_ = completedSegmentIndex;
            }
            decompiledArtifactAvailable_ = true;
            decompileError_.clear();
        }
        else
        {
            decompileError_ = std::move(error);
            if (finalPass)
                decompiledArtifactAvailable_ = false;
        }
    }
    catch (const std::exception& exception)
    {
        if (!cancelled())
        {
            std::lock_guard stateLock(decompilerStateMutex_);
            decompileError_ = exception.what();
        }
    }
    catch (...)
    {
        if (!cancelled())
        {
            std::lock_guard stateLock(decompilerStateMutex_);
            decompileError_ = "unknown error while refreshing live decompiler output";
        }
    }
}

ExecutionResult LuauRuntime::runScript(
    std::string_view source,
    std::string_view chunkName,
    const std::vector<std::string>& arguments,
    bool printReturnedValues
)
{
    if (config_.bytecodeOnly)
    {
        return {
            false,
            LUA_ERRRUN,
            "this autonomous symbolic runtime accepts precompiled Luau bytecode only"
        };
    }
    const std::string bytecode = compile(source);
    return runBytecode(bytecode, source, chunkName, arguments, printReturnedValues);
}

ExecutionResult LuauRuntime::runBytecode(
    std::string_view bytecode,
    std::string_view sourceContext,
    std::string_view chunkName,
    const std::vector<std::string>& arguments,
    bool printReturnedValues
)
{
    activeScriptSource_ = sourceContext;
    activeChunkName_ = chunkName;
    activeScriptArguments_ = arguments;
    if (config_.devirtualize)
    {
        devirtualizationArtifactAvailable_ = false;
        devirtualizationError_.clear();
        devirtualizationDiagnostics_.clear();
    }
    lua_State* global = globalState_.get();
    lua_State* thread = lua_newthread(global);

    if (config_.sandbox)
        luaL_sandboxthread(thread);
        lockEnvironmentMetatable(thread);

    if (capture_)
    {
        lua_pushthread(thread);
        lua_getfenv(thread, -1);
        lua_xmove(thread, global, 1);
        captureEnvRef_ = lua_ref(global, -1);
        lua_pop(global, 1);
        lua_pop(thread, 1);
    }

    if (capture_ && !capture_->config().preludePath.empty())
    {
        std::string preludeError;
        if (!runCaptureChunk(thread, capture_->config().preludePath,
                             "@capture-prelude", preludeError))
        {
            lua_pop(global, 1);
            return {false, LUA_ERRRUN, std::move(preludeError)};
        }
    }

    const std::string ownedChunkName(chunkName);

    const int loadStatus = luau_load(thread, ownedChunkName.c_str(), bytecode.data(), bytecode.size(), 0);
    if (loadStatus == LUA_OK)
        vmCaptureSpoofLines(thread, -1);
    if (loadStatus != LUA_OK)
    {
        ExecutionResult result = makeError(thread, LUA_ERRSYNTAX, false);
        lua_pop(global, 1);
        return result;
    }

    if (robloxEnvironment_)
    {
        std::string environmentError;
        if (!robloxEnvironment_->prepareScript(
                thread,
                sourceContext,
                chunkName,
                environmentError))
        {
            lua_pop(global, 1);
            return {false, LUA_ERRRUN, std::move(environmentError)};
        }
    }

    lua_checkstack(thread, static_cast<int>(arguments.size()));
    for (const std::string& argument : arguments)
        lua_pushlstring(thread, argument.data(), argument.size());

    if (symbolizer_ || pureSymbolizer_ || autonomousSymbolizer_)
    {
        std::string symbolizerError;
        bool started = true;
        if (symbolizer_)
            started = symbolizer_->start(thread, chunkName, bytecode, symbolizerError);
        if (started && pureSymbolizer_)
            started = pureSymbolizer_->start(thread, chunkName, bytecode, symbolizerError);
        if (started && autonomousSymbolizer_)
            started = autonomousSymbolizer_->start(thread, chunkName, bytecode, symbolizerError);
        if (!started)
        {
            if (symbolizer_)
                symbolizer_->finish(LUA_ERRRUN, symbolizerError, false);
            if (pureSymbolizer_)
                pureSymbolizer_->finish(LUA_ERRRUN, symbolizerError, false);
            if (autonomousSymbolizer_)
                autonomousSymbolizer_->finish(LUA_ERRRUN, symbolizerError, false);
            lua_pop(global, 1);
            return {false, LUA_ERRRUN, std::move(symbolizerError)};
        }
        startLiveDecompiler();
    }

    resetExecutionGuards();
    if (capture_)
    {
        capture_->startRun();
        // After the environment is fully installed, so the snapshot covers
        // everything it exports.
        capture_->snapshotEnvironment(thread);
        // After the snapshot: the wrapper makes the environment's __index a C
        // function, and the collector walks __index only when it is a table,
        // so installing it first hid every environment function from the log.
        // Before the globals wrapper: that wrapper makes the environment's
        // __index a C function, which this walk cannot follow.
        vmCaptureInstallTableLog(thread);
        vmCaptureInstallGlobalLog(thread);
    }
    int status = lua_resume(thread, nullptr, static_cast<int>(arguments.size()));

    // A script that calls task.wait, task.delay, or signal:Wait() suspends its
    // own thread instead of finishing here. That is not an error: the scheduler
    // owns the thread now and will resume it on a later frame, so drive frames
    // until every coroutine -- this one included -- has run itself out.
    if (status == LUA_YIELD && robloxEnvironment_)
    {
        robloxEnvironment_->setPrimaryThread(thread);
        robloxEnvironment_->runScheduledWork([this] {
            return escapeCancelled_ || robloxEnvironment_->debuggerHardExit();
        });

        // fexit() tears the whole run down, so it is the run's outcome even
        // though the thread that asked for it has already unwound.
        if (robloxEnvironment_->debuggerHardExit())
        {
            lua_pop(global, 1);
            return {false, LUA_ERRRUN, robloxEnvironment_->debuggerHardExitReason()};
        }

        if (escapeCancelled_)
        {
            ExecutionResult cancelledResult = makeError(thread, LUA_ERRRUN, false);
            cancelledResult.cancelled = true;
            lua_pop(global, 1);
            return cancelledResult;
        }

        // The script's thread can fail after it was resumed by the scheduler
        // rather than here. That is still the run failing, so it has to reach
        // the exit status instead of being reported and forgotten.
        if (robloxEnvironment_->scriptThreadFailed())
        {
            lua_pop(global, 1);
            return {false, LUA_ERRRUN, robloxEnvironment_->scriptThreadError()};
        }
        status = LUA_OK;
    }

    if (status != LUA_OK)
    {
        ExecutionResult result = makeError(thread, status, !escapeCancelled_);
        result.cancelled = escapeCancelled_;
        if (capture_)
        {
            runCaptureEpilogue(thread);
            capture_->finish(thread, false, result.error);
        }
        if (symbolizer_ || pureSymbolizer_ || autonomousSymbolizer_)
        {
            if (symbolizer_)
                symbolizer_->finish(status, result.error, false);
            if (pureSymbolizer_)
                pureSymbolizer_->finish(status, result.error, false);
            if (autonomousSymbolizer_)
                autonomousSymbolizer_->finish(status, result.error, false);
            finishDevirtualization();
            finishLiveDecompiler();
        }
        lua_pop(global, 1);
        return result;
    }

    // The script returning does not end the session in Roblox: a task.delay
    // scheduled on the last line, or a connection that has not fired yet, still
    // gets its turn. Run that out before the host tears the state down.
    if (robloxEnvironment_ && robloxEnvironment_->hasScheduledWork())
    {
        robloxEnvironment_->runScheduledWork([this] {
            return escapeCancelled_ || robloxEnvironment_->debuggerHardExit();
        });
    }
    if (robloxEnvironment_ && robloxEnvironment_->debuggerHardExit())
    {
        lua_pop(global, 1);
        return {false, LUA_ERRRUN, robloxEnvironment_->debuggerHardExitReason()};
    }

    if (capture_)
    {
        runCaptureEpilogue(thread);
        capture_->finish(thread, true, {});
    }

    if (printReturnedValues)
        printResults(thread);

    if (symbolizer_ || pureSymbolizer_ || autonomousSymbolizer_)
    {
        if (symbolizer_)
            symbolizer_->finish(status, {}, false);
        if (pureSymbolizer_)
            pureSymbolizer_->finish(status, {}, false);
        if (autonomousSymbolizer_)
            autonomousSymbolizer_->finish(status, {}, false);
        finishDevirtualization();
        finishLiveDecompiler();
    }

    lua_pop(global, 1);
    return {true, LUA_OK, {}};
}

void LuauRuntime::prepareRepl()
{
    if (replPrepared_)
        return;

    if (config_.sandbox)
        luaL_sandboxthread(globalState_.get());
        lockEnvironmentMetatable(globalState_.get());

    replPrepared_ = true;
}

ExecutionResult LuauRuntime::runReplChunk(std::string_view source, std::string_view chunkName)
{
    prepareRepl();
    lua_State* global = globalState_.get();

    const std::string bytecode = compile(source);
    const std::string ownedChunkName(chunkName);

    const int loadStatus = luau_load(global, ownedChunkName.c_str(), bytecode.data(), bytecode.size(), 0);
    if (loadStatus != LUA_OK)
    {
        ExecutionResult result = makeError(global, LUA_ERRSYNTAX, false);
        lua_pop(global, 1); // compile error
        return result;
    }

    // Keep the loaded function's REPL environment, but execute it in a temporary coroutine.
    lua_State* thread = lua_newthread(global);
    lua_pushvalue(global, -2);
    lua_remove(global, -3);
    lua_xmove(global, thread, 1);

    if (robloxEnvironment_)
    {
        std::string environmentError;
        if (!robloxEnvironment_->prepareScript(thread, source, chunkName, environmentError))
        {
            lua_pop(global, 1);
            return {false, LUA_ERRRUN, std::move(environmentError)};
        }
    }

    resetExecutionGuards();
    const int status = lua_resume(thread, nullptr, 0);
    if (status != LUA_OK)
    {
        ExecutionResult result = makeError(thread, status, true);
        lua_pop(global, 1);
        return result;
    }

    printResults(thread);
    lua_pop(global, 1);
    return {true, LUA_OK, {}};
}

bool LuauRuntime::hasRobloxEnvironment() const noexcept
{
    return static_cast<bool>(robloxEnvironment_);
}

const std::vector<std::string>& LuauRuntime::robloxWarnings() const noexcept
{
    return robloxWarnings_;
}

bool LuauRuntime::decompiledArtifactAvailable() const noexcept
{
    return decompiledArtifactAvailable_;
}

std::uint64_t LuauRuntime::decompileSegmentCount() const noexcept
{
    return decompileSegmentIndex_;
}

const std::string& LuauRuntime::decompileError() const noexcept
{
    return decompileError_;
}

const std::vector<std::string>& LuauRuntime::decompilerDiagnostics() const noexcept
{
    return decompilerDiagnostics_;
}

bool LuauRuntime::pureTraceArtifactAvailable() const noexcept
{
    return pureSymbolizer_ && pureSymbolizer_->traceArtifactAvailable();
}

bool LuauRuntime::pureDisassemblyArtifactAvailable() const noexcept
{
    return pureSymbolizer_ && pureSymbolizer_->disassemblyArtifactAvailable();
}

std::uint64_t LuauRuntime::pureInstructionCount() const noexcept
{
    return pureSymbolizer_ ? pureSymbolizer_->instructionCount() : 0;
}

const std::string& LuauRuntime::pureArtifactError() const noexcept
{
    static const std::string empty;
    return pureSymbolizer_ ? pureSymbolizer_->artifactError() : empty;
}

bool LuauRuntime::devirtualizationArtifactAvailable() const noexcept
{
    return devirtualizationArtifactAvailable_;
}

const std::string& LuauRuntime::devirtualizationError() const noexcept
{
    return devirtualizationError_;
}

const std::vector<std::string>& LuauRuntime::devirtualizationDiagnostics() const noexcept
{
    return devirtualizationDiagnostics_;
}
