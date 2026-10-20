#include "BufferStore.hpp"
#include "LuauRuntime.hpp"
#include "RobloxDebugger.hpp"
#include "SymbolicEngine.hpp"
#include "CustomLuauHost.h"

namespace roblox
{
void debuggerForwardDebugStep(lua_State* state, lua_Debug* ar);
}

#include "CompileOptionsView.hpp"


#include "Luau/Common.h"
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

LUAU_FASTFLAG(LuauCIProto)

namespace
{
// *** AN ERROR RAISED WHERE THE THREAD COULD NOT YIELD. *** (owner,
// 2026-10-12) Luau hands debugprotectederror only an error raised where the
// thread could yield, so one raised in a metamethod -- an Instance's __index or
// __newindex: the environment's missing members and refused assignments --
// never reached the error monitor, though a pcall swallowed it all the same.
// The patched ldo.cpp hands those here. Only the error monitor takes them; the
// capture's error log keeps recording what it always did.
void unyieldableErrorCallback(lua_State* state)
{
    roblox::DebuggerAllocationScope tooling(state);
    if (roblox::Debugger* debugger = roblox::Debugger::active(); debugger && debugger->catching())
        debugger->onError(state, lua_tostring(state, -1));
}

// *** AN ERROR THAT ENDS A COROUTINE. *** (owner, 2026-10-18) Nothing inside the
// coroutine caught it, so no debugprotectederror ever ran: the coroutine just
// died and its resumer got (false, error). The main thread's equivalent -- the
// error that ends the run -- always reached the error monitor; a coroutine's
// never did. The patched ldo.cpp hands it here with the thread's frames still
// in place. Only a runtime error carries its value on the stack; the two Luau
// raises without one are named the way the resumer will see them.
void threadErrorCallback(lua_State* state, int status)
{
    roblox::DebuggerAllocationScope tooling(state);
    roblox::Debugger* debugger = roblox::Debugger::active();
    if (!debugger || !debugger->catching())
        return;
    const char* message = status == LUA_ERRMEM ? "not enough memory"
        : status == LUA_ERRERR                 ? "error in error handling"
        : lua_isstring(state, -1)              ? lua_tostring(state, -1)
                                               : "";
    const std::string captured = message ? message : "";
    // protected: coroutine.resume runs the coroutine in protected mode, and it
    // is what catches this -- the run goes on. threadended says which kind.
    debugger->onError(state, captured.c_str(), true, true);
}

// Flatten the scheduler's still-queued coroutines into the capture's own struct.
// The capture deliberately knows nothing about the Roblox scheduler, so the
// translation lives here rather than pulling one layer into the other.
std::vector<VmCapture::PendingThreadInfo> pendingThreadsFor(roblox::Environment* environment)
{
    std::vector<VmCapture::PendingThreadInfo> pending;
    if (!environment)
        return pending;
    for (const roblox::Scheduler::PendingThread& parked : environment->pendingThreads())
    {
        VmCapture::PendingThreadInfo info;
        info.thread = parked.thread;
        info.reason = parked.reason;
        info.resumeAt = parked.resumeAt;
        info.waitStarted = parked.waitStarted;
        info.signalKey = parked.signalKey;
        pending.push_back(std::move(info));
    }
    return pending;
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

// *** A CALLINFO CARRIES ITS PROTOTYPE (LuauCIProto). *** A running frame then
// reads its code, constants and child prototypes from its CallInfo rather than
// from its closure. hookfunction swaps a Lua closure's prototype for the
// trampoline's, and a frame of that closure that is running -- suspended in the
// very C call whose hook installed it -- keeps the closure as its cached `cl`:
// without this it went on against the trampoline's constants and children. Set
// before the first state exists, so every CallInfo is made with it. See
// redirectLiveFrames in ExecutorEnvironment.cpp.
static lua_State* newStateWithCallInfoPrototypes()
{
    FFlag::LuauCIProto.value = true;
    // Luau's allocator, with buffers held apart (src/BufferStore.cpp)
    return lua_newstate(custom_luau::luauAllocate, nullptr);
}

void LuauRuntime::StateCloser::operator()(lua_State* state) const noexcept
{
    if (state)
        lua_close(state);
}

LuauRuntime::LuauRuntime(RuntimeConfig config)
    : config_(std::move(config))
    , globalState_(newStateWithCallInfoPrototypes())
{
    if (!globalState_)
        throw std::runtime_error("unable to create the Luau VM");

    lua_State* state = globalState_.get();
    lua_callbacks(state)->userdata = this;
    lua_callbacks(state)->interrupt = config_.maxInterrupts > 0 || config_.cancelOnEscape
        ? &LuauRuntime::interruptCallback
        : nullptr;

    luaL_openlibs(state);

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
    // an --envdump channel, so the capture object has to exist even when no capture
    // flag was passed. Everything in it stays off until something asks.
    if (config_.capture.enabled() || config_.roblox.debugger)
    {
        capture_ = std::make_unique<VmCapture>(config_.capture);
        // install() writes globals, so it has to run while the global
        // table is still writable.
        capture_->install(state);
        lua_callbacks(state)->interrupt = &LuauRuntime::interruptCallback;
        if (config_.capture.errors || config_.capture.envLog
            || config_.capture.envLogGlobals || config_.capture.envLogAllGlobals
            || config_.capture.envLogTables || config_.roblox.debugger)
        {
            lua_callbacks(state)->debugprotectederror = &LuauRuntime::protectedErrorCallback;
            if (config_.roblox.debugger)
            {
                custom_luau_unyieldableerror = &unyieldableErrorCallback;
                custom_luau_threaderror = &threadErrorCallback;
            }
        }
        // Stepping is what decodes calls and global reads alike, so any
        // --envdump channel needs it, not only call tracing.
        if (config_.capture.envLog || config_.capture.envLogGlobals
            || config_.capture.envLogAllGlobals || config_.capture.envLogTables
            || config_.roblox.debugger)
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
}

int LuauRuntime::quietOutput(lua_State*)
{
    return 0;
}

LuauRuntime::~LuauRuntime()
{
    // lua_close can run GC/finalization paths that consult the callback table.
    // Member destruction would otherwise close globalState_ after the
    // environment, leaving userdata/debugstep/userthread pointing at a
    // partially destroyed LuauRuntime.
    if (lua_State* state = globalState_.get())
    {
        lua_Callbacks* callbacks = lua_callbacks(state);
        callbacks->interrupt = nullptr;
        callbacks->debugstep = nullptr;
        callbacks->userthread = nullptr;
        callbacks->debugprotectederror = nullptr;
        callbacks->userdata = nullptr;
        custom_luau_unyieldableerror = nullptr;
        custom_luau_threaderror = nullptr;
    }

    robloxEnvironment_.reset();
    globalState_.reset();
}

std::string LuauRuntime::compile(std::string_view source) const
{
    CompileOptionsView compileOptions(config_.compile);
    Luau::CompileOptions& options = compileOptions.options();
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
    roblox::debuggerGetRef(global, captureEnvRef_);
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
        luaL_error(state, "execution limit exceeded (--run-instructions)");
}

void LuauRuntime::protectedErrorCallback(lua_State* state)
{
    auto* runtime = static_cast<LuauRuntime*>(lua_callbacks(state)->userdata);
    // Tooling, not the program: whatever the capture and the error monitor
    // allocate here must neither show up in the guest's heap nor pace its GC.
    roblox::DebuggerAllocationScope tooling(state);
    if (runtime && runtime->capture_)
        runtime->capture_->onProtectedError(state);

    // connect("monitor", cb, "error"): hand the error to the debugger as a stop, so a
    // callback can inspect what raised it -- including errors a pcall is about
    // to swallow.
    if (roblox::Debugger* debugger = roblox::Debugger::active();
        debugger && debugger->catching())
    {
        const char* message = lua_tostring(state, -1);
        debugger->onError(state, message);
    }
}

void LuauRuntime::debugStepCallback(lua_State* state, lua_Debug* debug)
{
    auto* runtime = static_cast<LuauRuntime*>(lua_callbacks(state)->userdata);
    if (!runtime)
        return;

    // A symbolic.jcc path is not the program: nothing it does is logged, and
    // the debugger (which drives it) gets the step directly.
    if (roblox::symbolic::speculating())
    {
        if (lua_callbacks(state)->debugstep == &LuauRuntime::debugStepCallback)
            roblox::debuggerForwardDebugStep(state, debug);
        return;
    }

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

    // Every channel is decoded from the instruction stream now, so the step
    // hook has to run for all three rather than only for C-call logging.
    if (runtime->capture_ && runtime->capture_->wantsAnyEnvLog())
        runtime->capture_->onEnvStep(state);

    // The debugger needs every step too, but only one of the two may drive it.
    // When the debugger owns the hook it chains here itself, and forwarding
    // again would deliver every step twice.
    if (runtime->robloxEnvironment_ &&
        lua_callbacks(state)->debugstep == &LuauRuntime::debugStepCallback)
        roblox::debuggerForwardDebugStep(state, debug);
}

void LuauRuntime::userThreadCallback(lua_State* parent, lua_State* thread)
{
    lua_State* callbackState = thread ? thread : parent;
    if (!callbackState)
        return;

    // Nothing hooks new threads any more; the callback stays registered so a
    // future consumer has the seam, and so the callback table shape does not
    // change under the debugger.
    (void)lua_callbacks(callbackState)->userdata;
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

ExecutionResult LuauRuntime::runScript(
    std::string_view source,
    std::string_view chunkName,
    const std::vector<std::string>& arguments,
    bool printReturnedValues
)
{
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
        // Tooling, so it stays out of the registry's ref slots: a ref taken here
        // only when capturing (--debugger turns capture on) moved every ref the
        // guest made afterwards to a different registry index.
        captureEnvRef_ = roblox::debuggerRef(global, -1);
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

    // Under --roblox the chunk is named the way Roblox names it, so error
    // text and tracebacks read Workspace.s:3: instead of a host file path.
    // Under --roblox the chunk is named the way Roblox names it, so error text
    // and tracebacks read Workspace.s:3: instead of a host file path. Executor
    // mode returns an empty name and keeps the file path.
    const std::string robloxChunkName =
        robloxEnvironment_ ? robloxEnvironment_->scriptChunkName(chunkName) : std::string();
    const std::string ownedChunkName = robloxChunkName.empty()
        ? std::string(chunkName)
        : "=" + robloxChunkName;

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
    }
    // T0. The environment is fully installed by here -- Roblox services or the
    // executor surface, whichever this run has -- and the program has not run a
    // single instruction, so this is the moment its integrated globals mean
    // what the name says.
    if (roblox::Debugger* activeDebugger = roblox::Debugger::active())
        activeDebugger->captureIntegratedGlobals(thread);
    // Unconditional: --envdump is used without --debugger, and its call log
    // needs the same set to tell the environment's objects from the program's.
    vmCaptureIntegratedTables(thread);

    int status = lua_resume(thread, nullptr, static_cast<int>(arguments.size()));
    // The script's own thread finished without yielding to the scheduler; a
    // thread that yielded is reported by the scheduler when it does finish.
    if (status != LUA_YIELD)
        if (roblox::Debugger* activeDebugger = roblox::Debugger::active())
        {
            const char* message = status == LUA_OK ? nullptr : lua_tostring(thread, -1);
            const std::string error = message ? message : (status == LUA_OK ? "" : "unknown error");
            activeDebugger->onThreadFinished(thread, status == LUA_OK, error.c_str());
        }

    // A script that calls task.wait, task.delay, or signal:Wait() suspends its
    // own thread instead of finishing here. That is not an error: the scheduler
    // owns the thread now and will resume it on a later frame, so drive frames
    // until every coroutine -- this one included -- has run itself out.
    if (status == LUA_YIELD && robloxEnvironment_)
    {
        robloxEnvironment_->setPrimaryThread(thread);
        robloxEnvironment_->runScheduledWork([this] {
            // The deadline is checked HERE as well as in the VM interrupt: once
            // the script has returned, the scheduler can spin on task.wait
            // forever while executing almost no Lua, and the interrupt-side
            // check would never get around to sampling the clock.
            return escapeCancelled_ || robloxEnvironment_->debuggerHardExit()
                || (capture_ && capture_->deadlineExpired());
        });

        // *** --capture-frames has to fire on THIS deadline too. *** When the
        // scheduler is what notices the deadline, VmCapture::stop() never runs --
        // the interrupt hook is the only other place that calls it, and a script
        // parked in task.wait executes almost no Lua, so it is never reached.
        // The frames dump was therefore silently absent for exactly the runs it
        // is most wanted on: a script that stops making progress rather than one
        // that loops hot. Reported from the field as "--capture-frames produced
        // no frames-N.json on a --run-seconds deadline", and reproduced by
        // `print("BEFORE"); task.wait(9999)` -- exits on time, dumps nothing.
        //
        // Safe to walk here: the thread YIELDED, so it is suspended rather than
        // running, and its CallInfo chain is intact. This is the same frame walk
        // the interrupt path does, just reached from the scheduler side.
        if (capture_ && capture_->deadlineExpired())
            capture_->dumpFramesWithPending(thread, "__deadline__",
                                            pendingThreadsFor(robloxEnvironment_.get()));

        // *** EVERY EXIT FROM HERE MUST STILL CLOSE THE CAPTURE. *** The three
        // returns below each end the run on the SCHEDULER side, and each used
        // to pop and return without running the capture epilogue or
        // VmCapture::finish -- so heap.jsonl, the env summary, the final string
        // and buffer sweeps and chunks.json were all silently skipped.
        //
        // --capture-frames appeared to work only because dumpFramesWithPending
        // above was patched for this path specifically; nothing else was. That
        // is why the flags disagreed: reported from the field as "--capture-heap
        // writes nothing on a --run-seconds deadline while --capture-frames
        // writes 28 MB", which reads like a deliberate difference in contract
        // and is not one.
        //
        // It matters because these are the runs worth capturing. A sample that
        // ends cleanly needs no deadline; the ones that need one are exactly
        // the ones whose capture was being dropped.
        const auto closeCapture = [&](bool ok, std::string_view error) {
            if (!capture_)
                return;
            runCaptureEpilogue(thread);
            capture_->finish(thread, ok, error);
        };

        // fexit() tears the whole run down, so it is the run's outcome even
        // though the thread that asked for it has already unwound.
        if (robloxEnvironment_->debuggerHardExit())
        {
            const std::string reason = robloxEnvironment_->debuggerHardExitReason();
            closeCapture(false, reason);
            lua_pop(global, 1);
            return {false, LUA_ERRRUN, reason};
        }

        if (escapeCancelled_)
        {
            ExecutionResult cancelledResult = makeError(thread, LUA_ERRRUN, false);
            cancelledResult.cancelled = true;
            closeCapture(false, cancelledResult.error);
            lua_pop(global, 1);
            return cancelledResult;
        }

        // The script's thread can fail after it was resumed by the scheduler
        // rather than here. That is still the run failing, so it has to reach
        // the exit status instead of being reported and forgotten.
        if (robloxEnvironment_->scriptThreadFailed())
        {
            const std::string failure = robloxEnvironment_->scriptThreadError();
            closeCapture(false, failure);
            lua_pop(global, 1);
            return {false, LUA_ERRRUN, failure};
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
        lua_pop(global, 1);
        return result;
    }

    // The script returning does not end the session in Roblox: a task.delay
    // scheduled on the last line, or a connection that has not fired yet, still
    // gets its turn. Run that out before the host tears the state down.
    if (robloxEnvironment_ && robloxEnvironment_->hasScheduledWork())
    {
        robloxEnvironment_->runScheduledWork([this] {
            // The deadline is checked HERE as well as in the VM interrupt: once
            // the script has returned, the scheduler can spin on task.wait
            // forever while executing almost no Lua, and the interrupt-side
            // check would never get around to sampling the clock.
            return escapeCancelled_ || robloxEnvironment_->debuggerHardExit()
                || (capture_ && capture_->deadlineExpired());
        });

        // Same as the yielded-thread case above: the scheduler, not the interrupt
        // hook, is what noticed the deadline, so VmCapture::stop() never ran and
        // --capture-frames would write nothing. This is the path a script takes
        // when it RETURNS normally and leaves work behind -- a task.delay or an
        // unfired connection -- which is what the Luraph samples do: the chunk
        // completes, prints, and the scheduler then spins on the leftover task
        // forever. Without this, the one run you most want frames from produces
        // none.
        if (capture_ && capture_->deadlineExpired())
            capture_->dumpFramesWithPending(thread, "__deadline__",
                                            pendingThreadsFor(robloxEnvironment_.get()));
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

