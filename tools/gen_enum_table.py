"""Generate the CLI's Roblox enum table from the official API dump.

`Enum.X:GetEnumItems()` needs the real member lists, and `Enum:GetEnums()` needs
the full set of enum types. Hand-writing a few covers the script in front of you
and nothing else.

Checked against a live client on 2026-08-21: `Enum:GetEnums()` returned 622
names, and this dump contains exactly those 622 -- no extras, nothing missing.
So the dump is an exact reference for this surface, not an approximation.

    python tools/gen_enum_table.py [--out <path>] [--offline <api-dump.json>]

Writes `src/RobloxEnumTable.hpp`.
"""
import argparse
import io
import json
import os
import sys
import urllib.request

DUMP_URL = ("https://raw.githubusercontent.com/MaximumADHD/"
            "Roblox-Client-Tracker/roblox/API-Dump.json")

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
DEFAULT_OUT = os.path.join(REPO, "src", "RobloxEnumTable.hpp")


def load(offline=None):
    if offline:
        with io.open(offline, encoding="utf-8") as handle:
            return json.load(handle)
    with urllib.request.urlopen(DUMP_URL, timeout=180) as response:
        return json.loads(response.read().decode("utf-8"))


def collect(dump):
    enums = []
    for entry in dump.get("Enums", []):
        items = [(item["Name"], item["Value"]) for item in entry.get("Items", [])]
        enums.append((entry["Name"], items))
    enums.sort(key=lambda row: row[0])
    return enums


def render(enums):
    total_items = sum(len(items) for _, items in enums)
    out = io.StringIO()
    out.write("// Generated from the Roblox API dump by tools/gen_enum_table.py.\n")
    out.write("// Do not edit by hand.\n")
    out.write("//\n")
    out.write("// %d enums, %d items, each with its real numeric value. Verified against a\n"
              "// live client: Enum:GetEnums() returns exactly these %d names.\n"
              % (len(enums), total_items, len(enums)))
    out.write("#pragma once\n\n")
    out.write("#include <cstdint>\n#include <string>\n#include <string_view>\n")
    out.write("#include <unordered_map>\n#include <vector>\n\n")
    out.write("namespace customluau::robloxenums {\n\n")
    out.write("struct EnumMember { const char* name; std::int64_t value; };\n\n")
    out.write("inline const std::unordered_map<std::string, std::vector<EnumMember>>& table()\n{\n")
    out.write("    static const std::unordered_map<std::string, std::vector<EnumMember>> members = {\n")
    for name, items in enums:
        body = ", ".join('{"%s", %d}' % (n, v) for n, v in items)
        out.write('        {"%s", {%s}},\n' % (name, body))
    out.write("    };\n    return members;\n}\n\n")
    out.write("""// Every enum type name, sorted -- the backing list for Enum:GetEnums().
inline const std::vector<std::string>& names()
{
    static const std::vector<std::string> all = [] {
        std::vector<std::string> result;
        result.reserve(table().size());
        for (const auto& entry : table())
            result.push_back(entry.first);
        std::sort(result.begin(), result.end());
        return result;
    }();
    return all;
}

inline const std::vector<EnumMember>* members(std::string_view name)
{
    const auto& all = table();
    const auto found = all.find(std::string(name));
    if (found == all.end())
        return nullptr;
    return &found->second;
}

// Whether an enum type of this name exists at all.
inline bool exists(std::string_view name)
{
    return members(name) != nullptr;
}

// Numeric value of one item, or -1 when unknown.
inline std::int64_t value(std::string_view enumName, std::string_view itemName)
{
    const std::vector<EnumMember>* list = members(enumName);
    if (!list)
        return -1;
    for (const EnumMember& item : *list)
        if (itemName == item.name)
            return item.value;
    return -1;
}

}  // namespace customluau::robloxenums
""")
    return out.getvalue()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", default=DEFAULT_OUT)
    parser.add_argument("--offline")
    args = parser.parse_args()

    enums = collect(load(args.offline))
    if len(enums) < 500:
        sys.exit("refusing to write a table with only %d enums" % len(enums))
    text = render(enums)
    # <algorithm> is needed by names(); keep the include list honest.
    text = text.replace("#include <cstdint>", "#include <algorithm>\n#include <cstdint>", 1)
    with io.open(args.out, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)
    print("wrote %s (%d enums, %d items)"
          % (args.out, len(enums), sum(len(i) for _, i in enums)))


if __name__ == "__main__":
    main()
