#include "CommandLine.hpp"

#include <algorithm>
#include <fstream>
#include <charconv>
#include <cstdint>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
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

// The compiler knobs accept both "--name value" and "--name=value", matching
// how the neighbouring -O/-g levels are spelled.
bool compilerOptionValue(int argc, char** argv, int& index, std::string_view argument,
                         std::string_view name, std::string& value, std::string& error)
{
    if (argument == name)
        return consumeValue(argc, argv, index, name, value, error);

    value = std::string(argument.substr(name.size() + 1));
    return true;
}

bool parseBoundedLevel(const std::string& value, int low, int high, int& output)
{
    if (value.size() != 1 || value[0] < '0' + low || value[0] > '0' + high)
        return false;

    output = value[0] - '0';
    return true;
}

// Names arrive comma separated so a list fits in one argument, and the flag
// repeats so a long list can be split across several.
void appendNames(std::string_view value, std::vector<std::string>& output)
{
    std::size_t start = 0;
    while (start <= value.size())
    {
        const std::size_t end = value.find(',', start);
        const std::string_view name = value.substr(start, end == std::string_view::npos ? end : end - start);
        if (!name.empty())
            output.emplace_back(name);
        if (end == std::string_view::npos)
            break;
        start = end + 1;
    }
}

bool parseUnsigned(std::string_view option, const std::string& value,
                   std::uint64_t& out, std::string& error)
{
    if (value.empty() ||
        value.find_first_not_of("0123456789") != std::string::npos)
    {
        error = std::string(option) + " expects a non-negative integer";
        return false;
    }
    try
    {
        out = std::stoull(value);
    }
    catch (const std::exception&)
    {
        error = std::string(option) + " value is out of range";
        return false;
    }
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
                                                else if (argument == "--roblox")
        {
            // Optional context selector before the parent path:
            //   --roblox <parent>            server Script (unchanged)
            //   --roblox server <parent>     same, stated explicitly
            //   --roblox local <parent>      LocalScript
            if (i + 1 < argc)
            {
                const std::string_view next = argv[i + 1];
                if (next == "local" || next == "server")
                {
                    result.options.robloxClientContext = next == "local";
                    ++i;
                }
            }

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
        else if (argument == "--online")
        {
            result.options.online = true;
        }
        else if (argument == "--slow-wait")
        {
            result.options.slowWait = true;
        }
        else if (argument == "--placeid")
        {
            if (i + 1 >= argc)
            {
                result.ok = false;
                result.error = "--placeid expects a place id";
                return result;
            }
            std::uint64_t placeId = 0;
            if (!parseUnsigned(argument, std::string(argv[++i]), placeId, result.error))
            {
                result.ok = false;
                return result;
            }
            // Refused rather than quietly falling back to the default: a script
            // that reads PlaceId treats zero as "not a real place" and dies with
            // an empty message, so `--placeid 0` almost certainly means the
            // caller's own id variable was empty. Saying so beats emulating a
            // place that cannot exist.
            if (placeId == 0)
            {
                result.ok = false;
                result.error = "--placeid expects a non-zero place id";
                return result;
            }
            result.options.placeId = static_cast<std::int64_t>(placeId);
        }
        else if (argument == "--placename")
        {
            if (i + 1 >= argc)
            {
                result.ok = false;
                result.error = "--placename expects a place name";
                return result;
            }
            std::string placeName(argv[++i]);
            // Refused rather than accepted, for the same reason `--placeid 0`
            // is: no real place is nameless, so an empty string here is far
            // more likely to be an unset variable in the caller's script than
            // a deliberate choice, and it would surface as `DataModel ""`.
            if (placeName.empty())
            {
                result.ok = false;
                result.error = "--placename expects a non-empty place name";
                return result;
            }
            result.options.placeName = std::move(placeName);
        }
        else if (argument == "--unsafe")
        {
            result.options.unsafe = true;
        }
        else if (argument == "--debugger")
        {
            result.options.debugger = true;
            // The setup script is required: it is the whole of the debugger's
            // configuration -- it runs once and registers handlers with
            // xdebug.connect. Without it there is nothing to register and
            // nothing to stop in.
            if (i + 1 < argc)
            {
                const std::string_view next = argv[i + 1];
                if (!next.empty() && next.front() != '-')
                    result.options.debuggerScript = std::string(argv[++i]);
            }
            if (result.options.debuggerScript.empty())
            {
                result.ok = false;
                result.error = "--debugger requires a setup script: "
                               "--debugger <script.luau>";
                return result;
            }
        }
        else if (argument.starts_with("--debugger="))
        {
            result.options.debugger = true;
            result.options.debuggerScript = std::string(argument.substr(std::strlen("--debugger=")));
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
        else if (argument == "--capture-dir")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.directory = value;
        }
        else if (argument == "--capture-chunks")
        {
            result.options.capture.chunks = true;
        }
        else if (argument == "--capture-strings")
        {
            result.options.capture.strings = true;
        }
        else if (argument == "--capture-heap")
        {
            result.options.capture.heap = true;
        }
        else if (argument == "--envdump-guest")
        {
            result.options.capture.envLog = true;
            result.options.capture.envLogGuestCalls = true;
        }
        else if (argument == "--envdump-canonical")
        {
            // Implies --envdump for the same reason --envdump-guest does: asking
            // for a diffable log with no log turned on is never what was meant.
            result.options.capture.envLog = true;
            result.options.capture.envLogErrors = true;
            result.options.capture.envLogCanonical = true;
        }
        else if (argument == "--envdump-members")
        {
            // Implies --envdump: the member lines interleave with the calls.
            result.options.capture.envLog = true;
            result.options.capture.envLogErrors = true;
            result.options.capture.envLogMembers = true;
        }
        else if (argument == "--envdump-exact")
        {
            result.options.capture.envLog = true;
            result.options.capture.envLogErrors = true;
            result.options.capture.envLogExact = true;
        }
        else if (argument == "--capture-values")
        {
            result.options.capture.dumpValues = true;
        }
        else if (argument == "--envdump")
        {
            // --envdump [max] [all-C true|false] [index|global|nested] [errors true|false]
            //
            // Every argument is optional and positional, in that order. Each is
            // recognised by its own shape -- a number, a boolean, a mode word --
            // so a later one can be given without the ones before it, and the
            // two booleans are told apart by which side of the mode word they
            // fall on.
            result.options.capture.envLog = true;
            result.options.capture.envLogErrors = true;
            int slot = 1;
            while (i + 1 < argc)
            {
                const std::string_view next = argv[i + 1];
                const bool number =
                    !next.empty() && next.find_first_not_of("0123456789") == std::string_view::npos;
                const bool boolean = next == "true" || next == "false";
                const bool mode = next == "index" || next == "global" || next == "nested";

                if (number && slot <= 1)
                {
                    std::uint64_t limit = 0;
                    if (!parseUnsigned(argument, std::string(argv[++i]), limit, result.error))
                    {
                        result.ok = false;
                        return result;
                    }
                    result.options.capture.envLogMax = limit;
                    slot = 2;
                }
                else if (boolean && slot <= 2)
                {
                    result.options.capture.envLog = next == "true";
                    ++i;
                    slot = 3;
                }
                else if (mode && slot <= 3)
                {
                    if (next == "index")
                        result.options.capture.envLogGlobals = true;
                    else if (next == "global")
                        result.options.capture.envLogAllGlobals = true;
                    else
                    {
                        result.options.capture.envLogAllGlobals = true;
                        result.options.capture.envLogTables = true;
                    }
                    ++i;
                    slot = 4;
                }
                else if (boolean && slot <= 4)
                {
                    result.options.capture.envLogErrors = next == "true";
                    ++i;
                    slot = 5;
                }
                else
                {
                    break;
                }
            }
            // Turning call logging off while asking for nothing else would open
            // a log and write only a summary; that is a mistake worth naming.
            if (!result.options.capture.envLog && !result.options.capture.envLogGlobals
                && !result.options.capture.envLogAllGlobals
                && !result.options.capture.envLogTables)
            {
                result.ok = false;
                result.error = "--envdump false with no global mode logs nothing: "
                               "give a mode (index, global or nested) or leave call "
                               "logging on";
                return result;
            }
        }
        else if (argument == "--capture-sample")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            std::uint64_t interval = 0;
            if (!parseUnsigned(argument, value, interval, result.error) || interval == 0)
            {
                result.ok = false;
                if (result.error.empty())
                    result.error = "--capture-sample requires a positive interrupt count";
                return result;
            }
            result.options.capture.sampleInterval = interval;
        }
        else if (argument == "--capture-sample-frames")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            std::uint64_t frames = 0;
            if (!parseUnsigned(argument, value, frames, result.error) || frames == 0)
            {
                result.ok = false;
                if (result.error.empty())
                    result.error = "--capture-sample-frames requires a positive frame count";
                return result;
            }
            result.options.capture.sampleFrames = static_cast<int>(frames);
        }
        else if (argument == "--capture-trace")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            std::uint64_t index = 0;
            if (!parseUnsigned(argument, value, index, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.traceUpvalue = static_cast<int>(index);
        }
        else if (argument == "--spoof-lines" || argument.starts_with("--spoof-lines="))
        {
            std::string value;
            if (argument.starts_with("--spoof-lines="))
            {
                value = std::string(argument.substr(14));
            }
            else
            {
                value = "1";
            }
            std::uint64_t line = 1;
            if (!parseUnsigned(argument, value, line, result.error) || line == 0)
            {
                result.ok = false;
                if (result.error.empty())
                    result.error = "--spoof-lines expects a positive line number";
                return result;
            }
            result.options.capture.spoofLine = static_cast<int>(line);
            // Spoofing lines while leaving newlines in the source is itself a
            // tell, so line spoofing implies source flattening.
            result.options.capture.spoofSource = true;
        }
        else if (argument == "--spoof-source")
        {
            result.options.capture.spoofSource = true;
        }
        else if (argument == "--capture-watch")
        {
            result.options.capture.watch = true;
        }
        else if (argument == "--capture-errors")
        {
            result.options.capture.errors = true;
        }
        else if (argument == "--capture-frames")
        {
            result.options.capture.frames = true;
        }
        else if (argument == "--decompile")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.decompilePath = value;
        }
        else if (argument == "--decompile-key")
        {
            std::string value;
            std::uint64_t key = 0;
            if (!consumeValue(argc, argv, i, argument, value, result.error) || !parseUnsigned(argument, value, key, result.error))
            {
                result.ok = false;
                return result;
            }
            if (key > 255)
            {
                result.ok = false;
                result.error = "--decompile-key must be 0..255";
                return result;
            }
            result.options.decompileKey = static_cast<std::uint8_t>(key);
        }
        else if (argument == "--buffer-memory" || argument == "--buffer-write" || argument == "--buffer-readin"
                 || argument == "--heap-memory" || argument == "--heap-write" || argument == "--heap-readin")
        {
            std::string value;
            std::uint64_t megabytes = 0;
            if (!consumeValue(argc, argv, i, argument, value, result.error) || !parseUnsigned(argument, value, megabytes, result.error))
            {
                result.ok = false;
                return result;
            }
            std::uint64_t& target = argument == "--buffer-memory" ? result.options.bufferMemoryMb
                : argument == "--buffer-write"                    ? result.options.bufferWriteMb
                : argument == "--buffer-readin"                   ? result.options.bufferReadInMb
                : argument == "--heap-memory"                     ? result.options.heapMemoryMb
                : argument == "--heap-write"                      ? result.options.heapWriteMb
                                                                  : result.options.heapReadInMb;
            target = megabytes;
        }
        else if (argument == "--decompile-bytecode-out")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.decompileBytecodeOut = value;
        }
        else if (argument == "--path2d-substitute")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.path2dSubstitute = value;
        }
        else if (argument == "--capture-substitute")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.substitutionMap = value;
        }
        else if (argument == "--capture-prelude")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.preludePath = value;
        }
        else if (argument == "--capture-input")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.inputs.emplace_back(value);
        }
        else if (argument == "--capture-epilogue")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.epiloguePath = value;
        }
        else if (argument == "--capture-status")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.capture.statusPath = value;
        }
        else if (argument == "--capture-profile")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseUnsigned(argument, value, result.options.capture.stackProfileMs,
                               result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--capture-string-limit")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseUnsigned(argument, value, result.options.capture.stringLimit,
                               result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--capture-buffer-sweep")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseUnsigned(argument, value, result.options.capture.bufferSweepInterrupts,
                               result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--capture-buffer-limit")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseUnsigned(argument, value, result.options.capture.bufferLimit,
                               result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--run-seconds")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            try
            {
                result.options.capture.runSeconds = std::stod(value);
            }
            catch (const std::exception&)
            {
                result.ok = false;
                result.error = "--run-seconds expects a number";
                return result;
            }
        }
        else if (argument == "--run-instructions")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseUnsigned(argument, value, result.options.capture.runInstructions,
                               result.error))
            {
                result.ok = false;
                return result;
            }
        }
        else if (argument == "--stop-on-chunk")
        {
            std::string value;
            if (!consumeValue(argc, argv, i, argument, value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseUnsigned(argument, value, result.options.capture.stopOnChunk,
                               result.error))
            {
                result.ok = false;
                return result;
            }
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
        else if (argument == "--coverage" || argument.starts_with("--coverage="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--coverage", value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseBoundedLevel(value, 0, 2, result.options.compile.coverageLevel))
            {
                result.ok = false;
                result.error = "coverage level must be 0, 1, or 2";
                return result;
            }
        }
        else if (argument == "--type-info" || argument.starts_with("--type-info="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--type-info", value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseBoundedLevel(value, 0, 1, result.options.compile.typeInfoLevel))
            {
                result.ok = false;
                result.error = "type info level must be 0 or 1";
                return result;
            }
        }
        else if (argument == "--vector-precision" || argument.starts_with("--vector-precision="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--vector-precision", value, result.error))
            {
                result.ok = false;
                return result;
            }
            if (!parseBoundedLevel(value, 0, 1, result.options.compile.vectorPrecision))
            {
                result.ok = false;
                result.error = "vector precision must be 0 (float) or 1 (double)";
                return result;
            }
        }
        else if (argument == "--vector-lib" || argument.starts_with("--vector-lib="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--vector-lib", value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.compile.vectorLib = value;
        }
        else if (argument == "--vector-ctor" || argument.starts_with("--vector-ctor="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--vector-ctor", value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.compile.vectorCtor = value;
        }
        else if (argument == "--vector-type" || argument.starts_with("--vector-type="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--vector-type", value, result.error))
            {
                result.ok = false;
                return result;
            }
            result.options.compile.vectorType = value;
        }
        else if (argument == "--mutable-globals" || argument.starts_with("--mutable-globals="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--mutable-globals", value, result.error))
            {
                result.ok = false;
                return result;
            }
            appendNames(value, result.options.compile.mutableGlobals);
        }
        else if (argument == "--userdata-types" || argument.starts_with("--userdata-types="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--userdata-types", value, result.error))
            {
                result.ok = false;
                return result;
            }
            appendNames(value, result.options.compile.userdataTypes);
        }
        else if (argument == "--disable-builtins" || argument.starts_with("--disable-builtins="))
        {
            std::string value;
            if (!compilerOptionValue(argc, argv, i, argument, "--disable-builtins", value, result.error))
            {
                result.ok = false;
                return result;
            }
            appendNames(value, result.options.compile.disabledBuiltins);
        }
        else if (argument.starts_with("-O"))
        {
            if (!parseLevel(argument, 'O', result.options.compile.optimizationLevel))
            {
                result.ok = false;
                result.error = "optimization level must be -O0, -O1, or -O2";
                return result;
            }
            result.options.compile.optimizationLevelExplicit = true;
        }
        else if (argument.starts_with("-g"))
        {
            if (!parseLevel(argument, 'g', result.options.compile.debugLevel))
            {
                result.ok = false;
                result.error = "debug level must be -g0, -g1, or -g2";
                return result;
            }
            result.options.compile.debugLevelExplicit = true;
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

    // The debugger lives inside the Roblox/executor environment, so --debugger
    // on its own used to be accepted and then silently do nothing: the setup
    // script never ran, nothing said why, and the run exited 0. A hook that
    // "does not fire" and a debugger that was never loaded look identical from
    // outside, which is expensive to diagnose. Say so instead.
    if (result.options.debugger && !result.options.roblox && !result.options.executor)
    {
        result.ok = false;
        result.error = "--debugger requires --roblox <script-parent> or --executor: "
                       "the debugger runs inside that environment";
        return result;
    }

    // An unreadable setup script was reported and then ignored, so the run
    // continued undebugged and still exited 0. The user asked for a debugger;
    // not getting one is a failure, not a warning.
    if (result.options.debugger && !result.options.debuggerScript.empty())
    {
        std::ifstream probe(result.options.debuggerScript, std::ios::binary);
        if (!probe)
        {
            result.ok = false;
            result.error = "--debugger cannot open setup script '"
                         + result.options.debuggerScript + "'";
            return result;
        }
    }

    // -g2 keeps the names needed to recover locals, so these modes still raise
    // the DEBUG level.
    //
    // *** THEY NO LONGER DROP TO -O0. *** They used to, and the reason was
    // sound on its own terms: O0 keeps branches, constants and local lifetimes
    // that O1 and O2 may legally erase, and the executor environment was joined
    // to the list because `debug.getstack(1, 1)` could not see a local the
    // compiler had folded away -- a script asking what is on its own stack got
    // the wrong answer.
    //
    // The trade was made the other way deliberately: Roblox compiles at -O2, so
    // matching it EVERYWHERE now takes priority over introspection fidelity.
    // The cost is real and worth knowing: under --executor a local the
    // optimiser folded away is no longer visible to debug.getstack, and a
    // trivially-inlinable frame no longer appears on the stack. Pass -O0
    // explicitly to get the old behaviour back for a run that needs it --
    // optimizationLevelExplicit still wins over everything here.
    if (result.options.executor)
    {
        if (!result.options.compile.debugLevelExplicit)
            result.options.compile.debugLevel = 2;
    }

    // --debugger advertises `context.locals`, `context.getlocals`/`setlocal`
    // and `debug.getlocals`, and every one of them needs the local-name
    // metadata that only -g2 emits. At the default level the registers are
    // there in `context.registers` and correct, but every name is gone, so
    // `locals` comes back empty on a frame that plainly has locals and the
    // documented name-based examples cannot work. Debug data does not alter
    // bytecode semantics.
    //
    // Optimisation is deliberately NOT lowered here. The debugger documents
    // constant folding as a stop it cannot offer, so folding stays; quietly
    // switching the guest to O0 would move a debugged run further from the
    // real one than attaching the debugger already does.
    if (result.options.debugger && !result.options.compile.debugLevelExplicit)
        result.options.compile.debugLevel = 2;

    return result;
}

void printUsage(const char* executableName)
{
    std::cout
        << "Usage:\n"
        << "  " << executableName << " [options] [script.lua|script.luau] [-- args...]\n"
        << "  " << executableName << " --roblox [local|server] <script-parent> [--datamodel file.rbxm parent]... <script.luau>\n"
        << "  " << executableName << " --executor [--datamodel file.rbxm parent]... <script.luau>\n"
        << "  " << executableName << " [options] -e \"source\"\n\n"
        << "Options:\n"
        << "  -e, --execute <source>       Execute Luau source text.\n"
        << "  -i, --interactive            Enter the REPL after executing source.\n"
        << "  --roblox [local|server] <parent>  Enable the offline Roblox-style DataModel and create script under parent.\n"
        << "                               local makes it a LocalScript (loadstring refuses, as on a client);\n"
        << "                               server (default) makes it a Script.\n"
        << "  --datamodel <file> <parent>  Mount an .rbxm/.rbxmx model under parent; repeatable.\n"
        << "  --capture-dir <dir>          Directory for capture artefacts (default: the working directory).\n"
        << "  --capture-chunks             Write every compiled chunk to chunk-NNN.lua and index them in chunks.json.\n"
        << "  --capture-strings            Write every string the interpreter interns to strings.txt.\n"
        << "  --capture-heap               Write every live table and buffer to heap.jsonl when the run ends.\n"
        << "  --envdump-guest              Also log the guest calling its own Lua closures (implies --envdump).\n"
        << "  --envdump-members            Also log every member read/write on a host object (userdata or\n"
        << "                               vector): property reads the call log never sees (implies --envdump).\n"
        << "  --envdump-exact              Log numbers in %.17g so a logged call replays bit-exactly (implies --envdump).\n"
        << "  --envdump-canonical          Write the env log so two RUNS OF DIFFERENT BUILDS can be diffed\n"
        << "                               directly (implies --envdump). Drops script:line pc=N, replaces every\n"
        << "                               pointer with a first-seen ordinal (table#1, function#2, ...) so identity\n"
        << "                               relationships still compare, and blanks line numbers inside error text.\n"
        << "                               For proving a rewrite did not change behaviour: diff the two logs.\n"
        << "  --capture-frames             On a stop, serialise every live frame (registers, upvalues) to frames-N.json.\n"
        << "                               A \"stop\" is the capture halting a RUNNING script: --run-seconds deadline,\n"
        << "                               --run-instructions budget, a watch, or a debugger stop. A script that simply\n"
        << "                               RUNS TO COMPLETION is not a stop -- there are no live frames left to dump --\n"
        << "                               so no frames-N.json is written, which is not a failure.\n"
        << "  --capture-errors             Record errors raised inside protected calls to errors.txt, before they are swallowed.\n"
        << "  --decompile <file>           Print the file decompiled to Luau and exit. Source is compiled first with\n"
        << "                               the -O/-g flags given; a file starting with a bytecode version byte is read\n"
        << "                               as bytecode. The decompiler is an embedded C++ port of Medal.\n"
        << "  --decompile-key <n>          Opcode encoding key for --decompile bytecode (Roblox client bytecode: 203).\n"
        << "  --decompile-bytecode-out <f> Also write the bytecode --decompile read or compiled.\n"
        << "  --capture-watch              With --capture-profile, histogram the numeric upvalues and registers of the innermost frame.\n"
        << "  --spoof-lines[=N]            Report line N (default 1) for every instruction: debug.info, linedefined, traceback and error prefixes.\n"
        << "  --spoof-source               Flatten newlines/tabs in each chunk's source so short_src and getinfo.source hide formatting (implied by --spoof-lines).\n"
        << "  --envdump [max] [c] [m] [e]  Trace the environment to log.txt. max 0/omitted = unlimited; c=all C-closure\n"
        << "                               calls true|false; m=globals index|global|nested; e=errors true|false.\n"
        << "                               Every argument is optional and recognised by its own shape, so a later one\n"
        << "                               can be given without the ones before it: --envdump nested is valid.\n"
        << "                               WITHOUT a mode word NO globals are logged, only calls; --envdump 0 true nested true\n"
        << "                               logs everything. index = reads that resolved to nil, global = every global read,\n"
        << "                               nested = those plus reads of environment table members.\n"
        << "                               The debugger environment is excluded from all env logging.\n"
        << "  --capture-sample <n>         Every n interrupts, append pc/depth/registers/upvalues/locals to samples.jsonl.\n"
        << "  --capture-sample-frames <n>  Frames recorded per sample, innermost first (default 1).\n"
        << "  --capture-trace <n>          Ring-buffer the innermost Lua closure's nth upvalue at every interrupt, to trace.txt.\n"
        << "  --capture-values             Expose __cap_dump/__cap_note/__cap_strings/__cap_gc/__cap_mem\n"
        << "                               to the script; records go to dump.jsonl. These are GLOBALS a\n"
        << "                               guest can see -- no real client has them, so a sample can branch\n"
        << "                               on them. __cap_strings also needs --capture-strings.\n"
        << "  --capture-substitute <map>   JSON of sha256 -> replacement file; a matching chunk compiles from the replacement.\n"
        << "  --path2d-substitute <map>    Text map of Path2D query -> captured return value; a matching query answers it verbatim.\n"
        << "  --capture-prelude <file>     Run this Luau file in the script environment before the script.\n"
        << "  --capture-epilogue <file>    Run this Luau file on the same thread after the script stops, however it stopped.\n"
        << "  --capture-input <file>       Read a file from disk into the global __cap_input list; repeatable.\n"
        << "  --capture-status <file>      Write a machine-readable outcome (ran_ok, error, counts) as JSON.\n"
        << "  --capture-profile <ms>       Sample the Lua call stack this often and write profile.txt.\n"
        << "  --capture-string-limit <n>   Stop the string sweep after n distinct strings (default 4000000).\n"
        << "  --capture-buffer-limit <n>   Write at most n bytes of each buffer to heap.jsonl (default unlimited).\n"
        // *** ACCEPTED BY THE PARSER, MISSING FROM --help. *** It works, and
        // ENV_LOG.md gives it a section with tuning guidance, so the one place
        // it was invisible is the first place a user looks. Found by diffing
        // the parser's flag list against this text: the only one of 53 adrift.
        << "  --capture-buffer-sweep <n>   Sweep live buffers every n interrupts, catching ones freed before the end.\n"
        << "  --run-seconds <n>            Stop the run after n seconds with __deadline__.\n"
        << "  --run-instructions <n>       Stop the run after n interrupts with __budget__.\n"
        << "  --stop-on-chunk <bytes>      Stop as soon as a chunk this large is compiled, with __chunk_captured__.\n"
        << "  --executor                   Enable the offline executor sandbox; script is named 'script' with Parent=nil.\n"
        << "  -O0, -O1, -O2               Compiler optimization level (default: 2 everywhere, as Roblox).\n"
        << "  -g0, -g1, -g2               Compiler debug-info level (default: 1; executor: 2).\n"
        << "  --coverage <0|1|2>          Code coverage instrumentation (default: 0; 1 statement, 2 statement+expression).\n"
        << "  --type-info <0|1>           Emit bytecode type information (default: 1).\n"
        << "  --vector-lib <name>         Extra vector library the compiler may constant-fold, e.g. Vector3.\n"
        << "  --vector-ctor <name>        Constructor within --vector-lib, e.g. new. Folds calls into native vectors.\n"
        << "  --vector-type <name>        Type name treated as a vector in type tables, e.g. Vector3.\n"
        << "  --vector-precision <0|1>    Vector component width: 0 float (default), 1 double.\n"
        << "  --mutable-globals <a,b,..>  Globals that may be reassigned; disables the import optimization for them. Repeatable.\n"
        << "  --userdata-types <a,b,..>   Userdata type names recorded in the type information. Repeatable.\n"
        << "  --disable-builtins <a,b,..> Library functions kept as real calls instead of fastcalls (\"name\" or \"lib.name\"). Repeatable.\n"
        << "  --online                     Allow real network requests (HttpService, game:HttpGet, request).\n"
        << "  --unsafe                     Enable executor debug routines that can corrupt the VM (debug.setproto).\n"
        << "  --slow-wait                  Give wait() and task.wait() their measured Roblox durations\n"
           "                               (34.2ms and 17.1ms) instead of resuming as soon as possible.\n"
        << "  --placename <name>           What game.Name, tostring(game) and game:GetFullName() report,\n"
           "                               and the name quoted in a member miss on game. Default Place1.\n"
        << "  --placeid <id>               What game.PlaceId and game.GameId report. Defaults to a real-looking\n"
           "                               place id; must be non-zero, because a script that reads PlaceId\n"
           "                               treats zero as \"not a real place\" and stops with an empty message.\n"

        << "  --debugger [file]            Single-step from the first instruction; [file] is the stop callback script.\n"
        << "  --buffer-memory <MB>         Buffers kept in memory (default 1400); past it they go to a file.\n"
        << "  --buffer-write <MB>          The newest buffers in the file that stay in memory (default 100).\n"
        << "  --buffer-readin <MB>         How much more of the buffers in the file stays read in (default 100).\n"
        << "  --heap-memory <MB>           Every other Luau allocation kept in memory (default 1400); past it, a file.\n"
        << "  --heap-write <MB>            The newest of the heap in the file that stays in memory (default 100).\n"
        << "  --heap-readin <MB>           How much more of the heap in the file stays read in (default 100).\n"
        << "  --sandbox                    Enable the Luau sandbox.\n"
        << "  --no-sandbox                 Disable sandbox setup; also lets debugger file writes leave ./workspace.\n"
        << "  --version                    Print application and Luau source versions.\n"
        << "  -h, --help                   Show this help.\n\n"
        << "The Roblox and executor modes are local emulations. They do not attach to or modify a Roblox client.\n";
}

void printVersion()
{
    std::cout << "Custom Luau CLI " << CUSTOM_LUAU_APP_VERSION
              << " (Luau source " << CUSTOM_LUAU_SOURCE_VERSION << ")\n";
}
