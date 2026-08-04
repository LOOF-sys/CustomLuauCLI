#include "LuauDisassembler.hpp"

#include "Luau/BytecodeBuilder.h"
#include "Luau/Compiler.h"
#include "Luau/ParseResult.h"

#include <cstdint>
#include <sstream>
#include <string>

namespace
{
std::string formatLocation(const Luau::Location& location)
{
    std::ostringstream output;
    output << "line " << (location.begin.line + 1)
           << ", column " << (location.begin.column + 1);
    return output.str();
}
} // namespace

DisassemblyResult disassembleLuau(std::string_view source, const DisassemblyConfig& config)
{
    try
    {
        const std::string ownedSource(source);

        Luau::BytecodeBuilder builder;
        std::uint32_t dumpFlags =
            Luau::BytecodeBuilder::Dump_Code |
            Luau::BytecodeBuilder::Dump_Locals |
            Luau::BytecodeBuilder::Dump_Remarks |
            Luau::BytecodeBuilder::Dump_Types |
            Luau::BytecodeBuilder::Dump_Constants;

        if (config.includeSourceAnnotations)
            dumpFlags |= Luau::BytecodeBuilder::Dump_Source;

        builder.setDumpFlags(dumpFlags);
        if (config.includeSourceAnnotations)
            builder.setDumpSource(ownedSource);

        Luau::CompileOptions options{};
        options.optimizationLevel = config.optimizationLevel;
        options.debugLevel = config.debugLevel;
        options.typeInfoLevel = 1;
        options.coverageLevel = 0;

        Luau::compileOrThrow(builder, ownedSource, options);
        return {true, builder.dumpEverything(), {}};
    }
    catch (const Luau::ParseErrors& errors)
    {
        std::ostringstream message;
        message << "Luau parse failed";

        for (const Luau::ParseError& error : errors.getErrors())
        {
            message << "\n  " << formatLocation(error.getLocation())
                    << ": " << error.what();
        }

        return {false, {}, message.str()};
    }
    catch (const Luau::CompileError& error)
    {
        return {
            false,
            {},
            "Luau compilation failed at " + formatLocation(error.getLocation()) + ": " + error.what()
        };
    }
    catch (const std::exception& error)
    {
        return {false, {}, std::string("Luau disassembly failed: ") + error.what()};
    }
}
