#pragma once

#include "CompileSettings.hpp"

#include <string>
#include <string_view>

struct DisassemblyConfig
{
    CompileSettings compile;
    bool includeSourceAnnotations = false;
};

struct DisassemblyResult
{
    bool ok = false;
    std::string text;
    std::string error;
};

DisassemblyResult disassembleLuau(std::string_view source, const DisassemblyConfig& config);
