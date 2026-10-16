#pragma once

#include "RobloxModel.hpp"
#include "RobloxScheduler.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct lua_State;

namespace roblox
{
// One frame rate shared by `setfpscap` and the per-frame signals, so
// `RenderStepped:Wait()` reports a delta consistent with the cap that was set.
void setEmulatedFrameRate(double fps);
double emulatedFrameRate();

// Stable identity of the Instance behind the value at `index`, or nullptr when
// it is not an Instance. Two userdata can wrap the same Instance -- cloneref
// makes one deliberately, and indexing a child can make a fresh one -- so
// debugger watches key on this rather than on the userdata.
[[nodiscard]] const void* instanceIdentity(lua_State* state, int index);

struct EnvironmentMount
{
    std::filesystem::path filePath;
    std::string parentPath;
};

struct EnvironmentConfig
{
    bool enabled = false;
    bool executor = false;
    // Gates the executor debug routines that can leave the VM in an invalid
    // state. See --unsafe.
    bool unsafe = false;
    // Mirrors --sandbox/--no-sandbox. The executor freezes its environment
    // tables only when sandboxing is on, so both modes agree under either
    // setting instead of --no-sandbox telling them apart.
    bool sandbox = true;
    // Start single-stepping before the script runs; see --debugger.
    bool debugger = false;
    // Luau file run at every debugger stop.
    std::string debuggerScript;
    std::string scriptParent = "game.Workspace";
    // --roblox local: the script is a LocalScript, and loadstring refuses to
    // run the way it does on a Roblox client.
    bool clientContext = false;
    // --envdump
    bool catchErrors = false;
    // --slow-wait
    bool slowWait = false;
    // --placeid. The id game.PlaceId and game.GameId report. ZERO means "not
    // given", and the environment substitutes its default -- a real place id
    // rather than a placeholder, because a protector that reads PlaceId is
    // reading it to decide whether it is running somewhere real.
    //
    // It must never actually REACH the DataModel as zero: a sample reads
    //     if not (id <= 0) then return end  error("", 0)
    // so a zero id kills the run with an empty message, which is exactly the
    // failure that is hardest to trace back to its cause.
    std::int64_t placeId = 0;
    // Empty means "keep the DataModel's default name". See --placename.
    std::string placeName;
    std::vector<EnvironmentMount> mounts;
};

class Environment
{
public:
    using CompileCallback = std::function<std::string(std::string_view)>;

    Environment(lua_State* globalState, EnvironmentConfig config, CompileCallback compile);
    ~Environment();

    Environment(const Environment&) = delete;
    Environment& operator=(const Environment&) = delete;

    [[nodiscard]] bool initialize(std::vector<std::string>& warnings, std::string& error);
    // What Roblox would call this script: the parent's full name plus the
    // file's base name, or just "script" for a client context. Used as the
    // chunk name so errors read Workspace.s:3: rather than C:/path/s.lua:3:.
    [[nodiscard]] std::string scriptChunkName(std::string_view fileChunkName) const;

    [[nodiscard]] bool prepareScript(
        lua_State* thread,
        std::string_view source,
        std::string_view chunkName,
        std::string& error
    );


    // True while any coroutine is queued in the task scheduler -- a task.wait
    // sleeper, a task.delay/defer thread, or a script parked in signal:Wait().
    [[nodiscard]] bool hasScheduledWork() const;
    // Run frames until the scheduler is empty or `cancelled` returns true. Each
    // frame raises the per-frame RunService signals with the real delta and
    // raises the per-frame RunService signals.
    void runScheduledWork(const std::function<bool()>& cancelled = {});
    // Threads still parked when the host stops, e.g. a script waiting on an
    // event that cannot arrive offline.
    [[nodiscard]] std::size_t suspendedThreadCount() const;
    // The same threads, with WHY each is still queued -- what keeps a run alive
    // after the script itself has returned. See Scheduler::PendingThread.
    [[nodiscard]] std::vector<Scheduler::PendingThread> pendingThreads() const;

    // The running script's own thread, so an error raised after it resumed
    // inside the scheduler still fails the run.
    void setPrimaryThread(lua_State* thread);

    // The debugger's fexit(): the whole run is being torn down. The scheduler
    // stops draining and the host reports this reason.
    [[nodiscard]] bool debuggerHardExit() const;
    [[nodiscard]] std::string debuggerHardExitReason() const;
    [[nodiscard]] bool scriptThreadFailed() const;
    [[nodiscard]] std::string scriptThreadError() const;

    [[nodiscard]] DataModel& dataModel() noexcept;
    [[nodiscard]] const DataModel& dataModel() const noexcept;
    [[nodiscard]] bool executorMode() const noexcept;
    // Identity of the Luau metatable attached to offline Roblox Instance
    // userdata.  A debug-hook consumer compares this with Udata::metatable so
    // it can distinguish Instances from Vector3, signals, connections, and
    // other userdata without calling metamethods from the hook.
    [[nodiscard]] const void* instanceMetatableIdentity() const noexcept;

    // *** FOR THE DEBUGGER: xdebug.set_readonly_property. ***
    //
    // setReadonlyProperty(instance, member, value): what a script reads from
    // instance[member] is `value` from now on, whatever the member and
    // whatever the value -- read-only, computed or not a member at all -- until
    // the script itself assigns the member. Stored in the model too where the
    // model keeps the member, without firing Changed.
    static int setReadonlyProperty(lua_State* state);
    // xdebug.add_method(method, classname, callback), add_property(classname,
    // index, value, readonly) and add_class(classname, properties, methods):
    // members the host adds to a class (or to every instance, "Instance"), and
    // classes of its own. lua_CFunctions; see RobloxEnvironment.cpp.
    static int addMethod(lua_State* state);
    static int addProperty(lua_State* state);
    static int addClass(lua_State* state);
    // xdebug.fire_signal(signal, ...) (owner, 2026-10-14). signalToFire: ""
    // when the value at `index` is an RBXScriptSignal whose instance is still
    // there, what is wrong with it otherwise. fireSignalNow(signal, ...): fires
    // it as the engine fires one -- every connection on a thread of its own,
    // with the arguments; a lua_CFunction, called on a guest thread.
    // fireSignalLater runs `fire` with the environment's state at the
    // scheduler's next step, between thread resumes (a client starts a
    // handler at the program's own Fire or at a scheduler step, never between
    // two instructions of another thread); false when there is no scheduler
    // to wait for (fire it now).
    [[nodiscard]] static std::string signalToFire(lua_State* state, int index);
    static int fireSignalNow(lua_State* state);
    [[nodiscard]] static bool fireSignalLater(lua_State* state, int index, std::function<void(lua_State*)> fire);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace roblox
