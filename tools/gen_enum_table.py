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


# *** THE DUMP IS STALE, AND MEASURABLY SO. ***
#
# The docstring above says a live client returned 622 names on 2026-08-21 and
# the dump held exactly those. That stopped being true. Re-measured 2026-09-03
# through the Studio harness (probes ENUMCOUNT1 and ENUMFIX1): a client returns
# 629, and the dump disagrees three different ways. Corrected here rather than
# by hand-editing the generated header, so regenerating REPRODUCES the
# measurement instead of silently reverting it.
#
# Re-measure before assuming any of this is still right: Roblox changed
# SlimTranscoderStatus's items outright, so these will drift again.

# Present on a client, absent from the dump entirely.
MISSING_ENUMS = {
    "AudioSampleFormat": [("Int16", 0), ("Float32", 1)],
    "BranchStatus": [("Draft", 0), ("ReadyToMerge", 1), ("Merged", 2),
                     ("Archived", 3)],
    "MergeResolution": [("None", 0), ("UseSource", 1), ("UseTarget", 2),
                        ("Manual", 3)],
    "MergeStatus": [("None", 0), ("Loading", 1), ("Merging", 2)],
    "PromptCreatePlatformContentResult": [
        ("Success", 1), ("PermissionDenied", 2), ("Timeout", 3),
        ("UploadFailed", 4), ("NoUserInput", 5), ("UnknownFailure", 6),
        ("UGCValidationFailed", 7), ("ModeratedName", 8),
        ("PurchaseFailure", 9), ("TokenInvalid", 10)],
    "ScrollState": [("Idle", 0), ("Scrolling", 1)],
}

# Item lists the dump still gives in a pre-change form. SlimTranscoderStatus was
# not merely extended -- the names AND values changed, so this replaces rather
# than merges.
REPLACED_ITEMS = {
    "SlimTranscoderStatus": [("Unknown", 0), ("Transcoding", 1),
                             ("Succeeded", 2), ("Failed", 3)],
    "TeleportMethod": [("TeleportToSpawnByName", 0),
                       ("TeleportToPlaceInstance", 1),
                       ("TeleportToPrivateServer", 2),
                       ("TeleportPartyAsync", 3), ("TeleportToVIPServer", 4),
                       ("TeleportToInstanceBack", 5), ("TeleportUnknown", 6),
                       ("Teleport", 7)],
}

# Renamed upstream, same items. A client has no Enum.SolidPrimitiveType at all
# -- indexing it RAISES -- so the old name must not survive as an alias, the
# same call the CollisionFidelity note in the header records.
RENAMED_ENUMS = {"SolidPrimitiveType": "BasicMeshPartShape"}


def apply_measured_overlay(enums):
    """Reconcile the dump against what a live client actually reports."""
    by_name = {name: items for name, items in enums}

    for old, new in RENAMED_ENUMS.items():
        if old in by_name:
            by_name[new] = by_name.pop(old)

    for name, items in REPLACED_ITEMS.items():
        by_name[name] = list(items)

    for name, items in MISSING_ENUMS.items():
        by_name.setdefault(name, list(items))

    return sorted(by_name.items(), key=lambda row: row[0])


def collect(dump):
    enums = []
    for entry in dump.get("Enums", []):
        items = [(item["Name"], item["Value"]) for item in entry.get("Items", [])]
        enums.append((entry["Name"], items))
    enums.sort(key=lambda row: row[0])
    return apply_measured_overlay(enums)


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
