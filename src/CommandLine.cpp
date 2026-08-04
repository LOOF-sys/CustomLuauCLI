#include "CommandLine.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string_view>

namespace
{
std::string_view trim(std::string_view text)
{
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
        text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
        text.remove_suffix(1);
    return text;
}

bool parseBoolean(std::string_view text, bool& value)
{
    text = trim(text);
    std::string lowered(text);
    std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });

    if (lowered == "true" || lowered == "1" || lowered == "yes" || lowered == "on")
    {
        value = true;
        return true;
    }
    if (lowered == "false" || lowered == "0" || lowered == "no" || lowered == "off")
    {
        value = false;
        return true;
    }
    return false;
}

bool parseLevel(std::string_view argument, char prefix, int& output)
{
    if (argument.size() != 3 || argument[0] != '-' || argument[1] != prefix)
        return false;

    if (argument[2] < '0' || argument[2] > '2')
        return false;

    output = argument[2] - '0';
    return true;
}

bool consumeValue(int argc, char** argv, int& index, std::string_view option, std::string& value, std::string& error)
{
    if (++index >= argc)
    {
        error = "missing value after " + std::string(option);
        return false;
    }

    value = argv[index];
    return true;
}

bool collectBracketList(
    int argc,
    char** argv,
    int& index,
    std::string_view option,
    std::string_view initial,
    std::string& list,
    std::string& error
)
{
    std::string assembled(initial);
    if (assembled.empty())
    {
        if (++index >= argc)
        {
            error = std::string(option) + " requires a bracketed tuple";
            return false;
        }
        assembled = argv[index];
    }

    while (assembled.find(']') == std::string::npos)
    {
        if (++index >= argc)
        {
            error = "unterminated " + std::string(option) + " tuple; expected ']'";
            return false;
        }
        assembled.push_back(' ');
        assembled += argv[index];
    }

    const std::string_view text = trim(assembled);
    if (text.size() < 2 || text.front() != '[' || text.back() != ']')
    {
        error = std::string(option) + " requires [value,value,...]";
        return false;
    }

    const std::size_t firstClose = text.find(']');
    if (firstClose != text.size() - 1)
    {
        error = "unexpected text after the " + std::string(option) + " tuple";
        return false;
    }

    list.assign(text.substr(1, text.size() - 2));
    return true;
}

std::vector<std::string_view> splitTuple(std::string_view text)
{
    std::vector<std::string_view> fields;
    if (trim(text).empty())
        return fields;

    std::size_t start = 0;
    for (std::size_t i = 0; i <= text.size(); ++i)
    {
        if (i == text.size() || text[i] == ',')
        {
            fields.push_back(trim(text.substr(start, i - start)));
            start = i + 1;
        }
    }
    return fields;
}

bool parseSymbolizeTuple(
    std::string_view tuple,
    SymbolizeTupleOptions& options,
    std::string_view option,
    std::string& error
)
{
    const std::vector<std::string_view> fields = splitTuple(tuple);
    if (fields.empty())
    {
        error = std::string(option) + " tuple must contain at least one value";
        return false;
    }
    if (fields.size() > 4)
    {
        error = std::string(option) + " accepts at most 4 positional values";
        return false;
    }

    auto parseBoolAt = [&](std::size_t index, bool& destination, std::string_view name) {
        if (index >= fields.size())
            return true;
        if (fields[index].empty() || !parseBoolean(fields[index], destination))
        {
            error = std::string(option) + " field " + std::to_string(index + 1) + " (" +
                std::string(name) + ") requires true or false";
            return false;
        }
        return true;
    };

    if (!parseBoolAt(0, options.disassemble, "disassemble")) return false;
    if (!parseBoolAt(1, options.finalFullAssemblyDecompile,
            "final full assembly decompile")) return false;
    if (!parseBoolAt(2, options.llvmEndOptimization,
            "LLVM end optimization")) return false;
    if (fields.size() > 3)
    {
        const std::string_view value = fields[3];
        int depth = 0;
        const auto [end, parseError] = std::from_chars(
            value.data(), value.data() + value.size(), depth);
        if (value.empty() || parseError != std::errc{} || end != value.data() + value.size() || depth < 0)
        {
            error = std::string(option) +
                " field 4 (autonomous reconstruction depth) requires a non-negative integer";
            return false;
        }
        options.autonomousReconstructionDepth = depth;
    }

    if (options.llvmEndOptimization && !options.finalFullAssemblyDecompile)
    {
        error = std::string(option) + " field 3 (LLVM end optimization) requires field 2 "
            "(final full assembly decompile) to be true";
        return false;
    }
    if (options.autonomousReconstructionDepth > 0 && !options.finalFullAssemblyDecompile)
    {
        error = std::string(option) + " field 4 (autonomous reconstruction depth) requires field 2 "
            "(final full assembly decompile) to be true";
        return false;
    }

    options.enabled = true;
    return true;
}

bool parseDevirtualizationTuple(
    std::string_view tuple,
    DevirtualizationOptions& options,
    std::string_view option,
    std::string& error
)
{
    const std::vector<std::string_view> fields = splitTuple(tuple);
    if (fields.size() > 1)
    {
        error = std::string(option) + " accepts at most one profile value";
        return false;
    }

    std::string profile = fields.empty() ? "auto" : std::string(trim(fields.front()));
    std::transform(profile.begin(), profile.end(), profile.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    if (profile == "auto")
        options.profile = LuaVmProfile::Auto;
    else if (profile == "ironbrew" || profile == "ironbrew2" || profile == "ib2")
        options.profile = LuaVmProfile::IronBrew2;
    else if (profile == "luraph" || profile == "lph")
        options.profile = LuaVmProfile::Luraph;
    else if (profile == "prometheus")
        options.profile = LuaVmProfile::Prometheus;
    else
    {
        error = std::string(option) +
            " profile must be auto, ironbrew2, luraph, or prometheus";
        return false;
    }
    options.enabled = true;
    return true;
}

bool hasScriptExtension(const std::string& path)
{
    std::string extension = std::filesystem::path(path).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return extension == ".lua" || extension == ".luau";
}
} // namespace

CommandLineParseResult parseCommandLine(int argc, char** argv)
{
    CommandLineParseResult result;
    result.ok = true;

    bool parsingScriptArguments = false;

    for (int i = 1; i < argc; ++i)
    {
        const std::string_view argument = argv[i];

        if (parsingScriptArguments)
        {
            result.options.scriptArguments.emplace_back(argument);
            continue;
        }

        if (argument == "--")
        {
            parsingScriptArguments = true;
        }
        else if (argument == "-h" || argument == "--help")
        {
            result.options.showHelp = true;
        }
        else if (argument == "--version")
        {
            result.options.showVersion = true;
        }
        else if (argument == "-i" || argument == "--interactive")
        {
            result.options.interactive = true;
        }
        else if (argument == "--disassemble")
        {
            result.options.disassemble = true;
        }
        else if (argument == "--symbolize" || argument.starts_with("--symbolize=") ||
                 argument == "--symbolize-pure" || argument.starts_with("--symbolize-pure="))
        {
            if (result.options.symbolization.enabled)
            {
                result.ok = false;
                result.error = "--symbolize may only be supplied once";
                return result;
            }

            const bool pureAlias = argument == "--symbolize-pure" ||
                argument.starts_with("--symbolize-pure=");
            const std::string_view option = pureAlias ? "--symbolize-pure" : "--symbolize";
            const std::string_view initial = argument == option
                ? std::string_view{}
                : argument.substr(option.size() + 1);
            std::string tuple;
            if (!collectBracketList(argc, argv, i, option, initial, tuple, result.error) ||
                !parseSymbolizeTuple(tuple, result.options.symbolization, option, result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--devirtualize" || argument.starts_with("--devirtualize="))
        {
            if (result.options.devirtualization.enabled)
            {
                result.ok = false;
                result.error = "--devirtualize may only be supplied once";
                return result;
            }

            constexpr std::string_view option = "--devirtualize";
            const std::string_view initial = argument == option
                ? std::string_view{}
                : argument.substr(option.size() + 1);
            std::string tuple;
            bool hasTuple = !initial.empty();
            if (!hasTuple && i + 1 < argc)
                hasTuple = std::string_view(argv[i + 1]).starts_with('[');
            if (hasTuple && !collectBracketList(
                    argc, argv, i, option, initial, tuple, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseDevirtualizationTuple(
                    hasTuple ? std::string_view(tuple) : std::string_view{},
                    result.options.devirtualization,
                    option,
                    result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--reassemble-pure")
        {
            result.options.reassemblePure = true;
        }
        else if (argument == "--backtrace")
        {
            result.options.symbolizeBacktrace = true;
        }
        else if (argument == "--roblox")
        {
            std::string path;
            if (!consumeValue(argc, argv, i, argument, path, result.error))
            {
                result.ok = false;
                return result;
            }
            if (path.empty())
            {
                result.ok = false;
                result.error = "--roblox requires the parent instance path for the emulated script";
                return result;
            }
            result.options.roblox = true;
            result.options.robloxScriptParent = std::move(path);
        }
        else if (argument.starts_with("--roblox="))
        {
            const std::string path(argument.substr(9));
            if (path.empty())
            {
                result.ok = false;
                result.error = "--roblox requires the parent instance path for the emulated script";
                return result;
            }
            result.options.roblox = true;
            result.options.robloxScriptParent = path;
        }
        else if (argument == "--executor")
        {
            result.options.executor = true;
            result.options.roblox = true;
        }
        else if (argument.starts_with("--executor="))
        {
            result.ok = false;
            result.error = "--executor does not take a script parent; executor script.Parent is always nil";
            return result;
        }
        else if (argument == "--datamodel")
        {
            DatamodelMount mount;
            if (!consumeValue(argc, argv, i, argument, mount.filePath, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!consumeValue(argc, argv, i, argument, mount.parentPath, result.error))
            {
                result.ok = false;
                return result;
            }
            if (mount.filePath.empty() || mount.parentPath.empty())
            {
                result.ok = false;
                result.error = "--datamodel requires both a file path and a parent instance path";
                return result;
            }
            result.options.datamodelMounts.push_back(std::move(mount));
        }
        else if (argument == "--sandbox")
        {
            result.options.sandbox = true;
        }
        else if (argument == "--no-sandbox")
        {
            result.options.sandbox = false;
        }
        else if (argument == "-e" || argument == "--execute")
        {
            if (++i >= argc)
            {
                result.ok = false;
                result.error = "missing Luau source after " + std::string(argument);
                return result;
            }

            if (result.options.executeCode || result.options.scriptPath)
            {
                result.ok = false;
                result.error = "only one script file or -e expression may be supplied";
                return result;
            }

            result.options.executeCode = argv[i];
        }
        else if (argument.starts_with("-O"))
        {
            if (!parseLevel(argument, 'O', result.options.optimizationLevel))
            {
                result.ok = false;
                result.error = "optimization level must be -O0, -O1, or -O2";
                return result;
            }
            result.options.optimizationLevelExplicit = true;
        }
        else if (argument.starts_with("-g"))
        {
            if (!parseLevel(argument, 'g', result.options.debugLevel))
            {
                result.ok = false;
                result.error = "debug level must be -g0, -g1, or -g2";
                return result;
            }
            result.options.debugLevelExplicit = true;
        }
        else if (!argument.empty() && argument.front() == '-')
        {
            result.ok = false;
            result.error = "unknown option: " + std::string(argument);
            return result;
        }
        else
        {
            if (result.options.executeCode || result.options.scriptPath)
            {
                result.ok = false;
                result.error = "only one script file or -e expression may be supplied; use -- before script arguments";
                return result;
            }

            result.options.scriptPath = std::string(argument);
        }
    }

    if (result.options.showHelp || result.options.showVersion)
        return result;

    const int symbolizerModeCount =
        (result.options.symbolization.enabled ? 1 : 0) +
        (result.options.devirtualization.enabled ? 1 : 0) +
        (result.options.reassemblePure ? 1 : 0);
    const bool symbolizerMode = symbolizerModeCount != 0;
    if (symbolizerModeCount > 1)
    {
        result.ok = false;
        result.error = "--symbolize, --devirtualize, and --reassemble-pure are alternate modes and cannot be combined";
        return result;
    }

    if (result.options.disassemble && symbolizerMode)
    {
        result.ok = false;
        result.error = "disassembly and symbolization modes cannot be combined";
        return result;
    }

    if (result.options.symbolizeBacktrace &&
        !result.options.reassemblePure)
    {
        result.ok = false;
        result.error = "--backtrace requires --reassemble-pure";
        return result;
    }

    if (!result.options.roblox && !result.options.datamodelMounts.empty())
    {
        result.ok = false;
        result.error = "--datamodel requires --roblox <script-parent> or --executor";
        return result;
    }

    if (result.options.roblox && !result.options.executor && result.options.robloxScriptParent.empty())
    {
        result.ok = false;
        result.error = "the Roblox environment requires a script parent path";
        return result;
    }

    if (result.options.disassemble || symbolizerMode)
    {
        const char* mode = result.options.disassemble
            ? "--disassemble"
            : (result.options.reassemblePure
                ? "--reassemble-pure"
                : (result.options.devirtualization.enabled ? "--devirtualize" : "--symbolize"));

        if (result.options.executeCode)
        {
            result.ok = false;
            result.error = std::string(mode) + " requires a script file and cannot be used with -e";
            return result;
        }

        if (!result.options.scriptPath)
        {
            result.ok = false;
            result.error = std::string(mode) + " requires a .lua or .luau script file";
            return result;
        }

        if (!hasScriptExtension(*result.options.scriptPath))
        {
            result.ok = false;
            result.error = std::string(mode) + " requires a .lua or .luau script file";
            return result;
        }

        if (result.options.interactive)
        {
            result.ok = false;
            result.error = std::string(mode) + " cannot be combined with --interactive";
            return result;
        }
    }

    if (result.options.disassemble && !result.options.scriptArguments.empty())
    {
        result.ok = false;
        result.error = "--disassemble does not execute the script and does not accept script arguments";
        return result;
    }

    if (result.options.symbolization.enabled || result.options.devirtualization.enabled)
    {
        if (!result.options.optimizationLevelExplicit)
            result.options.optimizationLevel = 0;
        if (!result.options.debugLevelExplicit)
            result.options.debugLevel = 2;
    }

    return result;
}

void printUsage(const char* executableName)
{
    std::cout
        << "Usage:\n"
        << "  " << executableName << " [options] [script.lua|script.luau] [-- args...]\n"
        << "  " << executableName << " --disassemble <script.lua|script.luau>\n"
        << "  " << executableName << " --symbolize [d,f,o,depth] <script.lua|script.luau> [-- args...]\n"
        << "  " << executableName << " --devirtualize [auto|ironbrew2|luraph|prometheus] <script.lua|script.luau> [-- args...]\n"
        << "  " << executableName << " --reassemble-pure [--backtrace] <script.lua|script.luau> [-- args...]\n"
        << "  " << executableName << " --roblox <script-parent> [--datamodel file.rbxm parent]... <script.luau>\n"
        << "  " << executableName << " --executor [--datamodel file.rbxm parent]... <script.luau>\n"
        << "  " << executableName << " [options] -e \"source\"\n\n"
        << "Options:\n"
        << "  -e, --execute <source>       Execute Luau source text.\n"
        << "  -i, --interactive            Enter the REPL after executing source.\n"
        << "  --disassemble                Write bytecode-only Luau disassembly to disassembly.txt.\n"
        << "  --symbolize [..]             Stream every instruction and reconstruct structured output at the end.\n"
        << "  --devirtualize [profile]     Recover virtual instructions and vregs from a VM execution trace.\n"
        << "  --reassemble-pure            Write annotation-free dynamic Luau assembly to reassembly.luauasm.\n"
        << "  --backtrace                  Also export instruction snapshots to control-flow.txt.\n"
        << "  --roblox <parent-path>       Enable the offline Roblox-style DataModel and create script under parent.\n"
        << "  --datamodel <file> <parent>  Mount an .rbxm/.rbxmx model under parent; repeatable.\n"
        << "  --executor                   Enable the offline executor sandbox; script is named 'script' with Parent=nil.\n"
        << "  -O0, -O1, -O2               Compiler optimization level (default: 1; symbolize: 0).\n"
        << "  -g0, -g1, -g2               Compiler debug-info level (default: 1; symbolize: 2).\n"
        << "  --sandbox                    Enable the Luau sandbox.\n"
        << "  --no-sandbox                 Disable sandbox setup for trusted scripts only.\n"
        << "  --version                    Print application and Luau source versions.\n"
        << "  -h, --help                   Show this help.\n\n"
        << "--symbolize positional tuple (trailing values may be omitted; defaults are false,false,false,0):\n"
        << "  1 d  disassemble the final execution stream             true|false\n"
        << "  2 f  decompile the final structured program             true|false\n"
        << "  3 o  run LLVM O2 at the end before publication          true|false (requires field 2)\n"
        << "  4 depth  autonomous reconstruction branching depth      0|positive integer (requires field 2)\n\n"
        << "--devirtualize profile (optional; default auto):\n"
        << "  auto        detect a supported interpreter from runtime table/register behavior\n"
        << "  ironbrew2   require an IronBrew-style instruction stream and table-backed vregs\n"
        << "  luraph      recover cross-frame table-vreg effects from call-threaded handlers\n"
        << "  prometheus  recover a scalar-register flattened dispatcher\n\n"
        << "Example:\n"
        << "  " << executableName
        << " --symbolize [true,true,true,1] sample.luau\n"
        << "  " << executableName
        << " --devirtualize [auto] obfuscated.luau\n\n"
        << "The Roblox and executor modes are local emulations. They do not attach to or modify a Roblox client.\n"
        << "In --symbolize and --devirtualize modes, Escape cancels execution and immediately finalizes requested artifacts.\n";
}

void printVersion()
{
    std::cout << "Custom Luau CLI " << CUSTOM_LUAU_APP_VERSION
              << " (Luau source " << CUSTOM_LUAU_SOURCE_VERSION << ")\n";
}
