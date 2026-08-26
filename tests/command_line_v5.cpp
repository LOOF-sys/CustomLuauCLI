#include "CommandLine.hpp"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
CommandLineParseResult parse(std::initializer_list<const char*> items)
{
    std::vector<std::string> storage;
    std::vector<char*> argv;
    for (const char* item : items)
        storage.emplace_back(item);
    for (std::string& item : storage)
        argv.push_back(item.data());
    return parseCommandLine(static_cast<int>(argv.size()), argv.data());
}

bool contains(std::string_view text, std::string_view expected)
{
    return text.find(expected) != std::string_view::npos;
}
}

int main()
{
    {
        const auto result = parse({
            "custom-luau", "--roblox", "game.Workspace.Runtime",
            "--datamodel", "first.rbxm", "game.Workspace",
            "--datamodel", "second.rbxmx", "game.ReplicatedStorage",
            "sample.luau",
        });
        if (!result.ok || !result.options.roblox || result.options.executor ||
            result.options.robloxScriptParent != "game.Workspace.Runtime" ||
            result.options.datamodelMounts.size() != 2 ||
            result.options.datamodelMounts[1].parentPath != "game.ReplicatedStorage")
            return 5;
    }
    {
        const auto result = parse({"custom-luau", "--executor", "sample.luau"});
        if (!result.ok || !result.options.roblox || !result.options.executor ||
            !result.options.robloxScriptParent.empty())
            return 6;
    }
    {
        const auto result = parse({"custom-luau", "--executor=game.Players.LocalPlayer.PlayerGui", "sample.luau"});
        if (result.ok || !contains(result.error, "Parent is always nil"))
            return 17;
    }
    {
        const auto result = parse({"custom-luau", "--datamodel", "model.rbxm", "game.Workspace", "sample.lua"});
        if (result.ok || !contains(result.error, "requires --roblox"))
            return 7;
    }

    static constexpr const char* removedOptions[] = {
        // The symbolizer, devirtualizer, disassembler and live decompiler were
        // removed wholesale. They are listed here for the same reason as the
        // older entries: a removed option must stay removed, and re-adding one
        // by accident is otherwise silent.
        "--symbolize",
        "--symbolize-pure",
        "--devirtualize",
        "--disassemble",
        "--reassemble-pure",
        "--disassemble-with-source",
        "--symbolize-instrument",
        "--reassemble",
        "--symbolize-all",
        "--symbolize-ignore-common",
        "--symbolize-output",
        "--symbolize-max-events",
        "--no-pure",
        "--transfer-limit",
        "--invalidate-locals",
        "--pair-symbolize",
        "--vreg-time",
        "--timeout",
        "--symbolize-ignore-global",
        "--max-interrupts",
        "--deobfuscate",
    };
    for (std::size_t index = 0; index < std::size(removedOptions); ++index)
    {
        const auto result = parse({"custom-luau", removedOptions[index], "sample.lua"});
        if (result.ok || !contains(result.error, "unknown option"))
            return static_cast<int>(20 + index);
    }

    // ---- compiler settings -------------------------------------------------
    // Every Luau::CompileOptions field is reachable from argv, in both the
    // "--name value" and "--name=value" spellings.
    {
        const auto result = parse({"custom-luau", "sample.lua"});
        const CompileSettings& compile = result.options.compile;
        // -O2 by default: Roblox compiles scripts at -O2.
        if (!result.ok || compile.optimizationLevel != 2 || compile.debugLevel != 1 ||
            compile.typeInfoLevel != 1 || compile.coverageLevel != 0 ||
            compile.vectorPrecision != 0 || !compile.vectorLib.empty() ||
            !compile.vectorCtor.empty() || !compile.vectorType.empty() ||
            !compile.mutableGlobals.empty() || !compile.userdataTypes.empty() ||
            !compile.disabledBuiltins.empty() ||
            compile.optimizationLevelExplicit || compile.debugLevelExplicit)
            return 60;
    }
    {
        const auto result = parse({
            "custom-luau", "--coverage", "2", "--type-info", "0",
            "--vector-precision", "1", "sample.lua",
        });
        const CompileSettings& compile = result.options.compile;
        if (!result.ok || compile.coverageLevel != 2 || compile.typeInfoLevel != 0 ||
            compile.vectorPrecision != 1)
            return 61;
    }
    {
        const auto result = parse({
            "custom-luau", "--coverage=1", "--type-info=0",
            "--vector-precision=1", "sample.lua",
        });
        const CompileSettings& compile = result.options.compile;
        if (!result.ok || compile.coverageLevel != 1 || compile.typeInfoLevel != 0 ||
            compile.vectorPrecision != 1)
            return 62;
    }
    {
        const auto result = parse({"custom-luau", "--coverage", "3", "sample.lua"});
        if (result.ok || !contains(result.error, "coverage level must be"))
            return 63;
    }
    {
        const auto result = parse({"custom-luau", "--type-info", "2", "sample.lua"});
        if (result.ok || !contains(result.error, "type info level must be"))
            return 64;
    }
    {
        const auto result = parse({"custom-luau", "--vector-precision", "2", "sample.lua"});
        if (result.ok || !contains(result.error, "vector precision must be"))
            return 65;
    }
    {
        // A trailing option with nothing after it must be rejected, not read
        // past the end of argv.
        const auto result = parse({"custom-luau", "sample.lua", "--coverage"});
        if (result.ok || !contains(result.error, "missing value after --coverage"))
            return 66;
    }
    {
        const auto result = parse({
            "custom-luau", "--vector-lib", "Vector3", "--vector-ctor=new",
            "--vector-type", "Vector3", "sample.lua",
        });
        const CompileSettings& compile = result.options.compile;
        if (!result.ok || compile.vectorLib != "Vector3" || compile.vectorCtor != "new" ||
            compile.vectorType != "Vector3")
            return 67;
    }
    {
        // The list options are comma separated and accumulate across repeats,
        // so a long list can be split over several arguments.
        const auto result = parse({
            "custom-luau", "--mutable-globals", "game,workspace",
            "--mutable-globals=script", "--userdata-types", "Foo,Bar",
            "--disable-builtins", "math.floor", "sample.lua",
        });
        const CompileSettings& compile = result.options.compile;
        const std::vector<std::string> expectedGlobals{"game", "workspace", "script"};
        const std::vector<std::string> expectedTypes{"Foo", "Bar"};
        const std::vector<std::string> expectedBuiltins{"math.floor"};
        if (!result.ok || compile.mutableGlobals != expectedGlobals ||
            compile.userdataTypes != expectedTypes ||
            compile.disabledBuiltins != expectedBuiltins)
            return 68;
    }
    {
        // Empty segments are dropped rather than becoming empty names the
        // compiler would try to match.
        const auto result = parse({"custom-luau", "--mutable-globals", ",game,,script,", "sample.lua"});
        const std::vector<std::string> expected{"game", "script"};
        if (!result.ok || result.options.compile.mutableGlobals != expected)
            return 69;
    }
    {
        // --executor raises the DEBUG level to -g2 for local names, and
        // leaves optimisation at the -O2 default: Roblox compiles at -O2, and
        // matching it takes priority over the introspection fidelity -O0 gave.
        const auto result = parse({"custom-luau", "--executor", "sample.luau"});
        const CompileSettings& compile = result.options.compile;
        if (!result.ok || compile.optimizationLevel != 2 || compile.debugLevel != 2)
            return 70;
    }
    {
        // ... but never over a level that was asked for, so two runs can be
        // pinned to the same bytecode for comparison.
        const auto result = parse({"custom-luau", "--executor", "-O1", "-g1", "sample.luau"});
        const CompileSettings& compile = result.options.compile;
        if (!result.ok || compile.optimizationLevel != 1 || compile.debugLevel != 1 ||
            !compile.optimizationLevelExplicit || !compile.debugLevelExplicit)
            return 71;
    }

    std::cout << "consolidated command-line regressions passed\n";
    return 0;
}
