#pragma once

#include "LuaVmDevirtualizer.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct SymbolizeTupleOptions
{
    bool enabled = false;

    // Positional values accepted by --symbolize [..].
    bool disassemble = false;
    bool finalFullAssemblyDecompile = false;
    bool llvmEndOptimization = false;
    int autonomousReconstructionDepth = 0;
};

struct DevirtualizationOptions
{
    bool enabled = false;
    LuaVmProfile profile = LuaVmProfile::Auto;
};

struct DatamodelMount
{
    std::string filePath;
    std::string parentPath;
};

struct CommandLineOptions
{
    bool showHelp = false;
    bool showVersion = false;
    bool interactive = false;
    bool disassemble = false;
    bool reassemblePure = false;
    bool symbolizeBacktrace = false;
    bool sandbox = CUSTOM_LUAU_DEFAULT_SANDBOX != 0;

    bool roblox = false;
    bool executor = false;
    std::string robloxScriptParent;
    std::vector<DatamodelMount> datamodelMounts;

    int optimizationLevel = 1;
    int debugLevel = 1;
    bool optimizationLevelExplicit = false;
    bool debugLevelExplicit = false;

    SymbolizeTupleOptions symbolization;
    DevirtualizationOptions devirtualization;
    std::optional<std::string> executeCode;
    std::optional<std::string> scriptPath;
    std::vector<std::string> scriptArguments;
};

struct CommandLineParseResult
{
    bool ok = false;
    CommandLineOptions options;
    std::string error;
};

CommandLineParseResult parseCommandLine(int argc, char** argv);
void printUsage(const char* executableName);
void printVersion();
