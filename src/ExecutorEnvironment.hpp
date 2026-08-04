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

    ExecutorEnvironment(lua_State* globalState, CompileCallback compile);
    ~ExecutorEnvironment();

    ExecutorEnvironment(const ExecutorEnvironment&) = delete;
    ExecutorEnvironment& operator=(const ExecutorEnvironment&) = delete;

    void install();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace roblox
