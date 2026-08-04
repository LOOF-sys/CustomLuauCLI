#pragma once

#include <string>
#include <string_view>

struct DisassemblyConfig
{
    int optimizationLevel = 1;
    int debugLevel = 1;
    bool includeSourceAnnotations = false;
};

struct DisassemblyResult
{
    bool ok = false;
    std::string text;
    std::string error;
};

DisassemblyResult disassembleLuau(std::string_view source, const DisassemblyConfig& config);
