#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

struct lua_State;
typedef int (*lua_Continuation)(lua_State* L, int status);

namespace roblox
{
// Luau resumes a C function that yielded through a continuation rather than by
// re-entering the function, so every task.* closure that can yield has to be
// built with lua_pushcclosurek and this continuation. It returns whatever the
// scheduler pushed before lua_resume.
lua_Continuation schedulerResumeContinuation();

// Cooperative task scheduler modelled on Roblox's.
//
// Every scheduled unit of work is a Luau coroutine, not an OS thread. That is
// both a necessity and a fidelity requirement: a lua_State cannot be entered
// from two OS threads at once, and Roblox scripts are themselves cooperative --
// `task.wait` suspends the running thread and the scheduler resumes it on a
// later frame, so only one thread is ever executing Luau. Parallel Luau
// (Actors) is the only true-parallel path in Roblox and is deliberately not
// emulated here; `task.synchronize`/`desynchronize` stay no-ops because this
// host has a single execution domain, which is exactly what those calls
// guarantee on arrival.
//
// The scheduler owns a real wall clock. `task.wait(1)` really takes a second,
// because scripts written against Roblox measure elapsed time and would
// otherwise observe a delta that never advances.
class Scheduler
{
public:
    // `globalState` anchors suspended threads so the collector cannot free a
    // coroutine that is only referenced by a queue entry.
    explicit Scheduler(lua_State* globalState);
    ~Scheduler();

    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    // Seconds since construction. This is what `time()` and `elapsedTime()`
    // report, and the domain every deadline below is expressed in.
    [[nodiscard]] double clock() const;

    // The script's own thread. An error on any other thread is reported and the
    // session continues, exactly as a Roblox script error does; an error on
    // this one is the run's failure and has to reach the host's exit status.
    void setPrimaryThread(lua_State* thread);
    [[nodiscard]] bool primaryFailed() const;
    [[nodiscard]] const std::string& primaryError() const;

    // Suspend `thread` for at least `seconds`, then resume it with the elapsed
    // time. `extraResults` additionally pushes the scheduler clock, which is
    // what the legacy `wait()` global returns as its second value.
    // Returns the value a yielding C function must hand back to Luau.
    int yieldForSeconds(lua_State* thread, double seconds, bool alsoReturnClock = false);

    // Suspend `thread` until `fire(key, ...)` names `key`.
    int yieldForSignal(lua_State* thread, std::string key);

    // For each of these, the function and its arguments sit on `from`'s stack
    // from `functionIndex` to the top. Each returns the created thread.
    //
    // `spawn` resumes immediately and returns once the new thread yields or
    // finishes; `defer` runs it at the end of the current resumption cycle;
    // `delay` runs it after at least `seconds`.
    lua_State* spawn(lua_State* from, int functionIndex);
    lua_State* defer(lua_State* from, int functionIndex);
    lua_State* delay(lua_State* from, int functionIndex, double seconds);

    // Drop a scheduled or suspended thread. False when it was not queued.
    bool cancel(lua_State* thread);

    // Run `callback` -- host work, no Luau thread of its own -- once the
    // scheduler clock reaches `at`. Until it has run it is pending work and a
    // timer, so the session stays up for it (game.Loaded fires this way).
    void scheduleHostCallback(double at, std::function<void()> callback);

    // Resume every thread blocked on `key`. `pushArguments` is called with the
    // thread being resumed and returns how many values it pushed.
    void fire(const std::string& key, const std::function<int(lua_State*)>& pushArguments = {});

    // True while any thread is queued -- deferred, sleeping, or signal-blocked.
    [[nodiscard]] bool hasPendingWork() const;
    // True while a thread is sleeping on a deadline, i.e. work that time alone
    // will make runnable. Signal waiters do not count.
    [[nodiscard]] bool hasPendingTimers() const;
    // Deadline of the earliest sleeper on the scheduler clock; negative if none.
    [[nodiscard]] double nextDeadline() const;

    // Run every thread queued by `defer`, including ones deferred while
    // draining, and resume any sleeper whose deadline has passed.
    void step();

    // Drive frames until no work remains or `cancelled` returns true. `onFrame`
    // receives the real delta for each frame and is where per-frame RunService
    // signals are raised.
    void drain(const std::function<void(double)>& onFrame,
        const std::function<bool()>& cancelled = {});

    // Report threads still suspended when the host is shutting down, so a
    // script blocked on an event that can never arrive offline says so instead
    // of vanishing.
    [[nodiscard]] std::size_t suspendedCount() const;

    // Why a still-queued thread has not run, for the capture's frame dump. When
    // a run ends on a deadline the interesting state is here rather than on the
    // main thread: the script itself has usually returned, and what keeps the
    // process alive is a coroutine parked in task.wait, a delayed callback, or a
    // signal:Wait() for an event that cannot arrive offline. Reporting the count
    // alone -- which is all suspendedCount() does -- cannot tell those apart.
    struct PendingThread
    {
        lua_State* thread = nullptr;
        // "timer", "signal", or "deferred".
        const char* reason = "";
        // Timer only: scheduler-clock deadline, and when the wait began. Both
        // are 0 for the other kinds.
        double resumeAt = 0.0;
        double waitStarted = 0.0;
        // Signal only: the key it is blocked on.
        std::string signalKey;
    };
    [[nodiscard]] std::vector<PendingThread> pendingThreads() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace roblox
