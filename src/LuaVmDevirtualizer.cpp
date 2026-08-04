#include "LuaVmDevirtualizer.hpp"

#include <fstream>
#include <span>

namespace
{
bool writeBytes(const std::filesystem::path& path, std::span<const std::uint8_t> bytes,
    std::string& error)
{
    std::error_code directoryError;
    if (!path.parent_path().empty())
        std::filesystem::create_directories(path.parent_path(), directoryError);
    if (directoryError)
    {
        error = "unable to create " + path.parent_path().string() + ": " +
            directoryError.message();
        return false;
    }

    std::filesystem::path temporary = path;
    temporary += ".tmp";
    std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
    if (!stream)
    {
        error = "unable to create " + temporary.string();
        return false;
    }
    stream.write(reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    stream.close();
    if (!stream)
    {
        error = "unable to write " + temporary.string();
        return false;
    }

    std::error_code renameError;
    std::filesystem::rename(temporary, path, renameError);
    if (renameError)
    {
        std::error_code removeError;
        std::filesystem::remove(path, removeError);
        renameError.clear();
        std::filesystem::rename(temporary, path, renameError);
    }
    if (renameError)
    {
        error = "unable to publish " + path.string() + ": " + renameError.message();
        return false;
    }
    return true;
}

bool writeText(const std::filesystem::path& path, std::string_view text,
    std::string& error)
{
    return writeBytes(path, std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(text.data()), text.size()), error);
}
} // namespace

std::string_view luaVmProfileName(LuaVmProfile profile) noexcept
{
    switch (profile)
    {
    case LuaVmProfile::Auto: return "auto";
    case LuaVmProfile::IronBrew2: return "ironbrew2";
    case LuaVmProfile::Luraph: return "luraph";
    case LuaVmProfile::Prometheus: return "prometheus";
    }
    return "auto";
}

bool writeLuaVmDevirtualizationArtifacts(
    const LuaVmDevirtualizationResult& result,
    const LuaVmArtifactPaths& paths,
    std::string& error
)
{
    if (!result.ok)
    {
        error = result.error.empty() ? "VM devirtualization did not produce a result" : result.error;
        return false;
    }
    if (!writeText(paths.source, result.source, error) ||
        !writeText(paths.semanticIr, result.semanticIr, error) ||
        !writeText(paths.report, result.report, error))
    {
        return false;
    }
    if (!result.bytecode.empty() && !writeBytes(paths.bytecode, result.bytecode, error))
        return false;
    return true;
}
