#pragma once

#include "RobloxModel.hpp"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct lua_State;

namespace roblox
{
struct EnvironmentMount
{
    std::filesystem::path filePath;
    std::string parentPath;
};

struct EnvironmentConfig
{
    bool enabled = false;
    bool executor = false;
    bool renderer = true;
    std::string scriptParent = "game.Workspace";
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
    [[nodiscard]] bool prepareScript(
        lua_State* thread,
        std::string_view source,
        std::string_view chunkName,
        std::string& error
    );

    [[nodiscard]] bool initializeRenderer(std::string& error);
    void runRenderer();
    void pumpRenderer();
    void requestRendererClose();

    [[nodiscard]] DataModel& dataModel() noexcept;
    [[nodiscard]] const DataModel& dataModel() const noexcept;
    [[nodiscard]] bool executorMode() const noexcept;
    // Identity of the Luau metatable attached to offline Roblox Instance
    // userdata.  The symbolizer compares this with Udata::metatable so it can
    // distinguish Instances from Vector3, signals, connections, and other
    // userdata without calling metamethods from the debug hook.
    [[nodiscard]] const void* instanceMetatableIdentity() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace roblox
