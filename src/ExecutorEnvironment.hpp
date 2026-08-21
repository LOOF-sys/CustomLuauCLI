#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

struct lua_State;

namespace roblox
{
// Safe, local compatibility surface for scripts that expect the Unified
// Naming Convention executor API. It deliberately provides no host process,
// network, input-injection, clipboard, or unrestricted filesystem access.
class ExecutorEnvironment
{
public:
    using CompileCallback = std::function<std::string(std::string_view)>;

    // `unsafe` enables the debug routines that can leave the VM in an invalid
    // state if misused; see --unsafe.
    ExecutorEnvironment(
        lua_State* globalState,
        CompileCallback compile,
        bool unsafe = false,
        bool stepFromStart = false,
        std::string debuggerScript = {},
        bool sandbox = true,
        // False under --roblox --debugger: the executor surface is built
        // for the debugger's own environment only, and the guest keeps a
        // pure Roblox environment.
        bool exposeToGuest = true);
    ~ExecutorEnvironment();

    ExecutorEnvironment(const ExecutorEnvironment&) = delete;
    ExecutorEnvironment& operator=(const ExecutorEnvironment&) = delete;

    void install();

    // Put a value held by a registry reference into the getrenv() half under
    // `name`. _G and shared are built lazily per thread -- deliberately, so the
    // sandbox cannot freeze them -- so they are not present when the
    // environment is split and have to be published once they exist.
    // Push the executor's own _G, the table a script sees as the global _G.
    // Roblox's stays reachable as getrenv()._G.
    void pushExecutorGlobals(lua_State* state);

    void publishToRenv(const char* name, int reference);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace roblox
