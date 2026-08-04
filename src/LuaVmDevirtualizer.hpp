#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

enum class LuaVmProfile : std::uint8_t
{
    Auto,
    IronBrew2,
    Luraph,
    Prometheus,
};

[[nodiscard]] std::string_view luaVmProfileName(LuaVmProfile profile) noexcept;

struct LuaVmDevirtualizationResult
{
    bool ok = false;
    LuaVmProfile requestedProfile = LuaVmProfile::Auto;
    LuaVmProfile detectedProfile = LuaVmProfile::Auto;
    std::string source;
    std::string semanticIr;
    std::string report;
    std::string error;
    std::vector<std::uint8_t> bytecode;
    std::uint64_t tracedInstructions = 0;
    std::uint64_t tableAccesses = 0;
    std::uint64_t virtualFunctions = 0;
    std::uint64_t virtualInstructions = 0;
    std::uint64_t virtualRegisterReads = 0;
    std::uint64_t virtualRegisterWrites = 0;
    std::uint64_t retainedCalls = 0;
    std::uint64_t retainedBranches = 0;
    std::uint64_t spillUsedBytes = 0;
    std::uint64_t spillMappedBytes = 0;
    bool usedFileSpill = false;
};

struct LuaVmArtifactPaths
{
    std::filesystem::path source = "devirtualized.lua";
    std::filesystem::path semanticIr = "devirtualization.ir";
    std::filesystem::path report = "devirtualization-report.txt";
    std::filesystem::path bytecode = "devirtualized.luauc";
};

[[nodiscard]] bool writeLuaVmDevirtualizationArtifacts(
    const LuaVmDevirtualizationResult& result,
    const LuaVmArtifactPaths& paths,
    std::string& error
);
