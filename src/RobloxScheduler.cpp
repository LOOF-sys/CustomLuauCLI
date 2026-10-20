#include "RobloxScheduler.hpp"

#include "RobloxDebugger.hpp"
#include "RobloxEnvironment.hpp"

#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
// windows.h defines min/max as macros, which breaks every std::min/std::max
// below.
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>
#endif

namespace roblox
{
namespace
{
// How a queued thread becomes runnable again.
enum class Wake
{
    // Never started: the function and its arguments are already on the
    // thread's own stack and it is resumed with them.
    Start,
    // Suspended inside task.wait/task.delay; resumed once the deadline passes.
    Timer,
    // Suspended inside signal:Wait(); resumed when that signal fires.
    Signal,
};

struct Task
{
    lua_State* thread = nullptr;
    int reference = LUA_NOREF;
    Wake wake = Wake::Start;
    double resumeAt = 0.0;
    double waitStarted = 0.0;
    // Legacy `wait()` returns elapsed time *and* the clock; task.wait returns
    // only elapsed.
    bool alsoReturnClock = false;
    std::string signalKey;
    int startArguments = 0;
    bool dead = false;
};

using TaskPtr = std::shared_ptr<Task>;

// Raises the system timer resolution for as long as a scheduler exists. The
// default Windows quantum is ~15.6 ms, which is coarser than a single frame at
// any cap above 64 fps, so frame deltas would bear no relation to the cap the
// script asked for.
struct TimerResolutionScope
{
#if defined(_WIN32)
    bool raised = false;
    TimerResolutionScope() { raised = timeBeginPeriod(1) == TIMERR_NOERROR; }
    ~TimerResolutionScope() { if (raised) timeEndPeriod(1); }
#endif
};

// Sleep until `target` on the given clock. The last stretch is spun rather than
// slept: even at 1 ms resolution a sleep overshoots, and a frame budget at 240
// fps is only 4 ms.
void sleepUntil(std::chrono::steady_clock::time_point target)
{
    constexpr auto spinThreshold = std::chrono::milliseconds(2);
    for (;;)
    {
        const auto now = std::chrono::steady_clock::now();
        if (now >= target)
            return;
        const auto remaining = target - now;
        if (remaining > spinThreshold)
            std::this_thread::sleep_for(remaining - spinThreshold);
        else
            std::this_thread::yield();
    }
}
} // namespace

struct Scheduler::Impl
{
    lua_State* globalState = nullptr;
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    TimerResolutionScope timerResolution;
    lua_State* primaryThread = nullptr;
    bool primaryFailed = false;
    std::string primaryError;

    // Threads waiting on a deadline or a signal, keyed by thread so a coroutine
    // can only ever occupy one wait state.
    std::unordered_map<lua_State*, TaskPtr> suspended;
    // Threads queued by task.defer, run in submission order at the end of the
    // cycle.
    std::vector<TaskPtr> deferred;
    // scheduleHostCallback: scheduler-clock deadline and what to run.
    std::vector<std::pair<double, std::function<void()>>> hostTimers;

    [[nodiscard]] double clock() const
    {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    }

    // Anchor the thread in the registry. Without this the collector is free to
    // reclaim a coroutine that only a queue entry still refers to.
    void anchor(const TaskPtr& task)
    {
        if (!task || !task->thread || task->reference != LUA_NOREF)
            return;
        lua_pushthread(task->thread);
        lua_xmove(task->thread, globalState, 1);
        task->reference = lua_ref(globalState, -1);
        lua_pop(globalState, 1);
    }

    void release(const TaskPtr& task)
    {
        if (!task || task->reference == LUA_NOREF)
            return;
        lua_unref(globalState, task->reference);
        task->reference = LUA_NOREF;
    }

    // Move `function` plus everything above it from `from` onto a fresh thread
    // that shares `from`'s environment, so a spawned thread sees the same
    // globals -- sandboxed or not -- as the script that spawned it.
    TaskPtr makeStartTask(lua_State* from, int functionIndex)
    {
        const int top = lua_gettop(from);
        if (functionIndex > top)
            return nullptr;

        // task.spawn/defer/delay accept a coroutine as well as a function. A
        // thread is resumed as itself rather than wrapped in a new one, which
        // is what Roblox does -- wrapping made the new thread try to CALL the
        // thread value.
        if (lua_isthread(from, functionIndex))
        {
            lua_State* existing = lua_tothread(from, functionIndex);
            if (!existing)
                return nullptr;
            const int argumentCount = top - functionIndex;
            lua_checkstack(existing, argumentCount + 1);
            for (int index = functionIndex + 1; index <= top; ++index)
                lua_pushvalue(from, index);
            if (argumentCount > 0)
                lua_xmove(from, existing, argumentCount);

            auto threadTask = std::make_shared<Task>();
            threadTask->thread = existing;
            threadTask->wake = Wake::Start;
            threadTask->startArguments = argumentCount;
            anchor(threadTask);
            return threadTask;
        }

        // Created from `from`, not the global state: lua_newthread shares the
        // creating thread's global table.
        lua_State* thread = lua_newthread(from);
        // lua_newthread leaves the thread on `from`'s stack; keep it there
        // until the task is anchored.
        const int argumentCount = top - functionIndex;
        lua_checkstack(thread, argumentCount + 1);
        for (int index = functionIndex; index <= top; ++index)
            lua_pushvalue(from, index);
        lua_xmove(from, thread, argumentCount + 1);

        auto task = std::make_shared<Task>();
        task->thread = thread;
        task->wake = Wake::Start;
        task->startArguments = argumentCount;
        anchor(task);
        lua_pop(from, 1); // the thread pushed by lua_newthread
        return task;
    }

    void reportError(lua_State* thread)
    {
        const char* message = lua_tostring(thread, -1);
        if (thread == primaryThread && !primaryFailed)
        {
            primaryFailed = true;
            primaryError = message ? message : "unknown error";
        }
        std::fprintf(stderr, "Roblox scheduler: %s\n", message ? message : "unknown error");
        // Roblox prints a traceback alongside the message; keep parity so a
        // failure inside a spawned thread is diagnosable.
        const char* trace = lua_debugtrace(thread);
        if (trace && *trace)
            std::fprintf(stderr, "%s\n", trace);
        lua_pop(thread, 1);
    }

    // Resume `task`. Its resume values must already be on the thread's stack.
    void resume(const TaskPtr& task, int argumentCount)
    {
        if (!task || task->dead || !task->thread)
            return;
        lua_State* thread = task->thread;
        // A waiter that finished or died since it queued -- closed with
        // coroutine.close, or resumed by the program itself -- is dropped:
        // resuming it only printed "cannot resume dead coroutine", which a
        // client never does. (game.Loaded firing reached one in Luraph v15.)
        //
        // The resume values are ALREADY on the stack, so a closed thread no
        // longer has top == base and lua_costatus reports it "suspended" (the
        // not-yet-started shape). A thread with no frames and nothing below its
        // resume values has no function left to run: that is the closed one.
        // Measured on Luraph v15.1: coroutine.create(task.wait), resume(co, 0),
        // coroutine.close(co) -- the wake pushed the elapsed time and Luau
        // raised "cannot resume dead coroutine".
        const bool emptied = lua_status(thread) == LUA_OK && lua_gettop(thread) <= argumentCount
            && lua_costatus(globalState, thread) == LUA_COSUS;
        if (const int costatus = lua_costatus(globalState, thread);
            emptied || costatus == LUA_COFIN || costatus == LUA_COERR)
        {
            task->dead = true;
            release(task);
            return;
        }
        const int status = lua_resume(thread, nullptr, argumentCount);
        if (status == LUA_OK || status == LUA_YIELD || status == LUA_BREAK)
        {
            // On LUA_YIELD the thread suspended again. Whatever it yielded into
            // -- task.wait, signal:Wait -- registered a fresh entry, so nothing
            // is re-queued here. A bare coroutine.yield() simply stays parked,
            // which is also what Roblox does.
            if (status == LUA_OK)
            {
                if (roblox::Debugger* debugger = roblox::Debugger::active())
                    debugger->onThreadFinished(thread, true, nullptr);
                task->dead = true;
                release(task);
            }
            return;
        }
        if (roblox::Debugger* debugger = roblox::Debugger::active())
        {
            const char* message = lua_tostring(thread, -1);
            const std::string error = message ? message : "unknown error";
            debugger->onThreadFinished(thread, false, error.c_str());
        }
        reportError(thread);
        task->dead = true;
        release(task);
    }

    // Register the running thread as suspended and yield out of it.
    int suspend(lua_State* thread, Wake wake, double resumeAt, std::string signalKey,
        bool alsoReturnClock)
    {
        auto task = std::make_shared<Task>();
        task->thread = thread;
        task->wake = wake;
        task->resumeAt = resumeAt;
        task->waitStarted = clock();
        task->signalKey = std::move(signalKey);
        task->alsoReturnClock = alsoReturnClock;
        anchor(task);
        // A thread can only be in one wait state; replacing an existing entry
        // would leak its anchor, so release it first.
        if (const auto found = suspended.find(thread); found != suspended.end())
            release(found->second);
        suspended[thread] = std::move(task);

        // Drop the yielding call's own arguments. On resume the continuation
        // reports the whole frame, so anything left here would be returned to
        // the script in front of the scheduler's values -- `signal:Wait()`
        // handed back the signal itself before the fired arguments. Everything
        // needed from those arguments has already been read.
        lua_settop(thread, 0);
        return lua_yield(thread, 0);
    }
};

namespace
{
// Every yielding entry point shares this continuation: the scheduler pushes the
// resume values onto the thread before lua_resume, and Luau hands them to the
// continuation as the whole frame.
int resumeContinuation(lua_State* state, int status)
{
    (void)status;
    return lua_gettop(state);
}
} // namespace

// The continuation has to be reachable from the environment, which builds the
// task.* closures with lua_pushcclosurek.
lua_Continuation schedulerResumeContinuation()
{
    return &resumeContinuation;
}

Scheduler::Scheduler(lua_State* globalState)
    : impl_(std::make_unique<Impl>())
{
    impl_->globalState = globalState;
}

Scheduler::~Scheduler()
{
    for (auto& [thread, task] : impl_->suspended)
    {
        (void)thread;
        impl_->release(task);
    }
    for (const TaskPtr& task : impl_->deferred)
        impl_->release(task);
}

double Scheduler::clock() const
{
    return impl_->clock();
}

void Scheduler::setPrimaryThread(lua_State* thread)
{
    impl_->primaryThread = thread;
}

bool Scheduler::primaryFailed() const
{
    return impl_->primaryFailed;
}

const std::string& Scheduler::primaryError() const
{
    return impl_->primaryError;
}

int Scheduler::yieldForSeconds(lua_State* thread, double seconds, bool alsoReturnClock)
{
    const double delay = std::max(0.0, seconds);
    return impl_->suspend(thread, Wake::Timer, impl_->clock() + delay, {}, alsoReturnClock);
}

int Scheduler::yieldForSignal(lua_State* thread, std::string key)
{
    return impl_->suspend(thread, Wake::Signal, 0.0, std::move(key), false);
}

lua_State* Scheduler::spawn(lua_State* from, int functionIndex)
{
    TaskPtr task = impl_->makeStartTask(from, functionIndex);
    if (!task)
        return nullptr;
    lua_State* thread = task->thread;
    // Roblox resumes a spawned thread immediately and returns to the caller
    // once it yields or completes.
    impl_->resume(task, task->startArguments);
    return thread;
}

lua_State* Scheduler::defer(lua_State* from, int functionIndex)
{
    TaskPtr task = impl_->makeStartTask(from, functionIndex);
    if (!task)
        return nullptr;
    lua_State* thread = task->thread;
    impl_->deferred.push_back(std::move(task));
    return thread;
}

lua_State* Scheduler::delay(lua_State* from, int functionIndex, double seconds)
{
    TaskPtr task = impl_->makeStartTask(from, functionIndex);
    if (!task)
        return nullptr;
    lua_State* thread = task->thread;
    task->wake = Wake::Timer;
    task->resumeAt = impl_->clock() + std::max(0.0, seconds);
    task->waitStarted = impl_->clock();
    impl_->suspended[thread] = std::move(task);
    return thread;
}

bool Scheduler::cancel(lua_State* thread)
{
    bool removed = false;
    if (const auto found = impl_->suspended.find(thread); found != impl_->suspended.end())
    {
        found->second->dead = true;
        impl_->release(found->second);
        impl_->suspended.erase(found);
        removed = true;
    }
    for (auto iterator = impl_->deferred.begin(); iterator != impl_->deferred.end();)
    {
        if ((*iterator)->thread == thread)
        {
            (*iterator)->dead = true;
            impl_->release(*iterator);
            iterator = impl_->deferred.erase(iterator);
            removed = true;
        }
        else
        {
            ++iterator;
        }
    }
    return removed;
}

void Scheduler::fire(const std::string& key, const std::function<int(lua_State*)>& pushArguments)
{
    // Collect first: resuming a waiter can register new ones, and mutating the
    // map underneath the loop would invalidate the iteration.
    std::vector<TaskPtr> ready;
    for (auto iterator = impl_->suspended.begin(); iterator != impl_->suspended.end();)
    {
        const TaskPtr& task = iterator->second;
        if (task->wake == Wake::Signal && task->signalKey == key)
        {
            ready.push_back(task);
            iterator = impl_->suspended.erase(iterator);
        }
        else
        {
            ++iterator;
        }
    }

    for (const TaskPtr& task : ready)
    {
        int argumentCount = 0;
        if (pushArguments)
            argumentCount = pushArguments(task->thread);
        impl_->resume(task, argumentCount);
    }
}

namespace
{
// A queued thread that can never run again: closed with coroutine.close, or
// finished, or dead from an error. Luau reports a NEVER-STARTED thread (what
// task.delay creates) as suspended, so this does not mistake one for dead.
bool threadIsDead(lua_State* globalState, lua_State* thread)
{
    if (!globalState || !thread)
        return true;
    const int status = lua_costatus(globalState, thread);
    return status == LUA_COFIN || status == LUA_COERR;
}
} // namespace

// *** A DEAD THREAD IS NOT PENDING WORK. *** coroutine.close (and task.cancel)
// leave the entry in the queue, so the scheduler used to keep the process alive
// for the whole of a cancelled task.delay and only discover the thread was dead
// when the deadline finally arrived -- printing "cannot resume dead coroutine"
// after the wait rather than skipping it. Measured: a guest that does
//     local t = task.delay(480, f); coroutine.close(t)
// held the run open for 480 s with nothing to run, and a real obfuscated sample
// does exactly that, which is why it looked like an infinite loop.
// Filtering here rather than at the resume site is what makes the run END:
// hasPendingWork() is the predicate the host drains on.
bool Scheduler::hasPendingWork() const
{
    if (!impl_->hostTimers.empty())
        return true;
    for (const auto& [thread, task] : impl_->suspended)
        if (!threadIsDead(impl_->globalState, thread))
            return true;
    for (const TaskPtr& task : impl_->deferred)
        if (task && !threadIsDead(impl_->globalState, task->thread))
            return true;
    return false;
}

bool Scheduler::hasPendingTimers() const
{
    if (!impl_->hostTimers.empty())
        return true;
    for (const TaskPtr& task : impl_->deferred)
        if (task && !threadIsDead(impl_->globalState, task->thread))
            return true;
    for (const auto& [thread, task] : impl_->suspended)
    {
        if (task->wake != Wake::Signal && !threadIsDead(impl_->globalState, thread))
            return true;
    }
    return false;
}

double Scheduler::nextDeadline() const
{
    double earliest = -1.0;
    for (const auto& [at, callback] : impl_->hostTimers)
        if (earliest < 0.0 || at < earliest)
            earliest = at;
    for (const auto& [thread, task] : impl_->suspended)
    {
        if (task->wake == Wake::Signal)
            continue;
        if (threadIsDead(impl_->globalState, thread))
            continue;
        if (earliest < 0.0 || task->resumeAt < earliest)
            earliest = task->resumeAt;
    }
    return earliest;
}

void Scheduler::scheduleHostCallback(double at, std::function<void()> callback)
{
    impl_->hostTimers.emplace_back(at, std::move(callback));
}

std::size_t Scheduler::suspendedCount() const
{
    return impl_->suspended.size() + impl_->deferred.size();
}

std::vector<Scheduler::PendingThread> Scheduler::pendingThreads() const
{
    std::vector<PendingThread> pending;
    pending.reserve(impl_->suspended.size() + impl_->deferred.size());
    for (const auto& [thread, task] : impl_->suspended)
    {
        // Dead threads are not pending work (see hasPendingWork), so they must
        // not appear here either -- reporting a cancelled task.delay as pending
        // would point the reader at work that will never run.
        if (!task || task->dead || threadIsDead(impl_->globalState, thread))
            continue;
        PendingThread entry;
        entry.thread = thread;
        entry.reason = task->wake == Wake::Signal ? "signal" : "timer";
        if (task->wake == Wake::Signal)
            entry.signalKey = task->signalKey;
        else
        {
            entry.resumeAt = task->resumeAt;
            entry.waitStarted = task->waitStarted;
        }
        pending.push_back(std::move(entry));
    }
    for (const TaskPtr& task : impl_->deferred)
    {
        if (!task || task->dead || threadIsDead(impl_->globalState, task->thread))
            continue;
        PendingThread entry;
        entry.thread = task->thread;
        entry.reason = "deferred";
        pending.push_back(std::move(entry));
    }
    return pending;
}

void Scheduler::step()
{
    // Deferred work runs to exhaustion: a deferred thread may defer more, and
    // Roblox drains all of it within the same resumption cycle.
    while (!impl_->deferred.empty())
    {
        std::vector<TaskPtr> batch;
        batch.swap(impl_->deferred);
        for (const TaskPtr& task : batch)
        {
            if (task->dead)
                continue;
            impl_->resume(task, task->startArguments);
        }
    }

    const double now = impl_->clock();
    // Host callbacks due by now, earliest first. Each is taken off the list
    // before it runs, since what it fires may schedule another.
    for (;;)
    {
        auto earliest = impl_->hostTimers.end();
        for (auto it = impl_->hostTimers.begin(); it != impl_->hostTimers.end(); ++it)
            if (it->first <= now && (earliest == impl_->hostTimers.end() || it->first < earliest->first))
                earliest = it;
        if (earliest == impl_->hostTimers.end())
            break;
        std::function<void()> callback = std::move(earliest->second);
        impl_->hostTimers.erase(earliest);
        callback();
    }

    std::vector<TaskPtr> due;
    for (auto iterator = impl_->suspended.begin(); iterator != impl_->suspended.end();)
    {
        const TaskPtr& task = iterator->second;
        if (task->wake != Wake::Signal && task->resumeAt <= now)
        {
            due.push_back(task);
            iterator = impl_->suspended.erase(iterator);
        }
        else
        {
            ++iterator;
        }
    }

    // Earliest deadline first, so two threads waiting different amounts resume
    // in the order Roblox would resume them.
    std::sort(due.begin(), due.end(), [](const TaskPtr& left, const TaskPtr& right) {
        return left->resumeAt < right->resumeAt;
    });

    for (const TaskPtr& task : due)
    {
        if (task->dead)
            continue;
        if (task->wake == Wake::Start)
        {
            // A task.delay thread that has not run yet: resume with the
            // arguments captured at scheduling time.
            impl_->resume(task, task->startArguments);
            continue;
        }
        // A task.wait sleeper: Roblox returns how long the wait actually took.
        const double elapsed = now - task->waitStarted;
        lua_checkstack(task->thread, 2);
        lua_pushnumber(task->thread, elapsed);
        int argumentCount = 1;
        if (task->alsoReturnClock)
        {
            lua_pushnumber(task->thread, now);
            argumentCount = 2;
        }
        impl_->resume(task, argumentCount);
    }
}

void Scheduler::drain(const std::function<void(double)>& onFrame,
    const std::function<bool()>& cancelled)
{
    double lastFrame = impl_->clock();
    while (hasPendingWork())
    {
        if (cancelled && cancelled())
            return;

        // Deferred work is end-of-cycle, not next-frame: drain it before
        // deciding to sleep.
        step();
        if (!hasPendingWork())
            break;

        const double frameInterval = [] {
            const double fps = emulatedFrameRate();
            return fps > 0.0 ? 1.0 / fps : 1.0 / 60.0;
        }();

        double target = lastFrame + frameInterval;
        if (const double deadline = nextDeadline(); deadline >= 0.0)
            target = std::min(target, deadline);
        sleepUntil(impl_->started + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(target)));

        const double frameNow = impl_->clock();
        const double delta = frameNow - lastFrame;
        lastFrame = frameNow;
        if (onFrame)
            onFrame(delta);

        if (cancelled && cancelled())
            return;
        step();
    }
}
} // namespace roblox
