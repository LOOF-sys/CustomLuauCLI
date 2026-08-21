#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

struct lua_State;

namespace roblox
{
// Breakpoint and watchpoint engine for the executor environment.
//
// Every stop runs one callback script. That script is compiled once and
// executed in its own environment, where the global `context` describes the
// stop: what happened, where, and the whole live Lua context around it. See
// docs/DEBUGGER.md.
//
// The callback runs at maximum privilege -- the same surface as
// `--executor --unsafe` -- whether or not --unsafe was passed on the command
// line. A debugger callback exists to inspect and rewrite a running program, so
// gating it against the thing it is for would be pointless.
class Debugger
{
public:
    using CompileCallback = std::function<std::string(std::string_view)>;

    Debugger(lua_State* globalState, CompileCallback compile);
    ~Debugger();

    Debugger(const Debugger&) = delete;
    Debugger& operator=(const Debugger&) = delete;

    // Registers the `debugger` global.
    void install();

    // Turns on the VM's single-step dispatch immediately. The interpreter picks
    // its stepping loop when it is entered, so watches only cover the frame that
    // is already running if this happened first -- which is what --debugger is
    // for. Without it, watches engage at the next interpreter entry.
    void enableSteppingNow();

    // Stop at the next line, the way a callback's own step() does. Used by
    // xdebug.envlog's debug mode.
    void breakAtNextLine(lua_State* state, const char* label = nullptr);

    // The callback script named on the command line. Every debugger session --
    // one per thread -- starts with it.
    void setInitialCallbackPath(std::string path);

    // Instance property access, reported by the Roblox environment because an
    // Instance write never reaches a store instruction this engine can decode.
    void onInstanceAccess(
        lua_State* state,
        const void* instance,
        std::string_view instanceName,
        std::string_view key,
        bool write);
    [[nodiscard]] bool watchingInstances() const;

    // Buffer access, reported by the wrappers installed over the buffer library
    // -- buffers have no metatable, so there is no other interception point.
    void onBufferAccess(
        lua_State* state,
        const void* buffer,
        std::string_view operation,
        bool write);
    [[nodiscard]] bool watchingBuffers() const;

    // While true, executor routines that normally require --unsafe are allowed:
    // the callback is running.
    [[nodiscard]] bool callbackElevated() const;

    // Whether a stop would actually reach a callback. --executor builds a
    // Debugger whether or not --debugger was passed, so the object existing
    // proves nothing about a break being observable.
    [[nodiscard]] bool hasCallback() const;

    // fexit() was called: the whole run is being torn down, not just the thread
    // that asked. Every thread that tries to execute afterwards is unwound, the
    // scheduler stops draining, and the host reports this reason.
    [[nodiscard]] bool hardExitRequested() const;
    [[nodiscard]] const std::string& hardExitReason() const;

    // The debugger the VM callbacks should talk to. One executor environment
    // exists per process.
    [[nodiscard]] static Debugger* active();

    struct Impl;
    // The control-flow globals in the callback environment reach state here.
    [[nodiscard]] Impl* implForCallbacks() const { return impl_.get(); }

private:
    std::unique_ptr<Impl> impl_;
};
} // namespace roblox
