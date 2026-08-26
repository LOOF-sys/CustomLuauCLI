"""Generate the CLI's class and service tables from the official Roblox API dump.

`Instance.new` accepted any string and `game:GetService` accepted any name, so
`Instance.new("NoSuchClass")` produced a working Instance and
`game:GetService("NoSuchService")` produced a working service, where Roblox
rejects both. Obfuscators probe exactly that, so the emulator needs the real
lists.

A class is creatable when the dump does not tag it `NotCreatable` -- the same
rule `Instance.new` applies, so `Workspace` and the other services are excluded.
A class is a service when the dump tags it `Service`.

    python tools/gen_class_table.py [--out <path>] [--offline <api-dump.json>]

Writes `src/RobloxClassTable.hpp`.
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
DEFAULT_OUT = os.path.join(REPO, "src", "RobloxClassTable.hpp")


def load(offline=None):
    if offline:
        with io.open(offline, encoding="utf-8") as handle:
            return json.load(handle)
    with urllib.request.urlopen(DUMP_URL, timeout=180) as response:
        return json.loads(response.read().decode("utf-8"))


def creatable(dump):
    names = [k["Name"] for k in dump.get("Classes", [])
             if "NotCreatable" not in (k.get("Tags") or [])]
    return sorted(set(names))


def services(dump):
    names = [k["Name"] for k in dump.get("Classes", [])
             if "Service" in (k.get("Tags") or [])]
    return sorted(set(names))


def write_set(out, fn_name, names):
    out.write("inline const std::unordered_set<std::string_view>& %s()\n{\n" % fn_name)
    out.write("    static const std::unordered_set<std::string_view> names = {\n")
    line = "       "
    for name in names:
        piece = ' "%s",' % name
        if len(line) + len(piece) > 96:
            out.write(line + "\n")
            line = "       "
        line += piece
    if line.strip():
        out.write(line + "\n")
    out.write("    };\n    return names;\n}\n\n")


def render(class_names, service_names):
    out = io.StringIO()
    out.write("// Generated from the Roblox API dump by tools/gen_class_table.py.\n")
    out.write("// Do not edit by hand.\n")
    out.write("//\n")
    out.write("// %d classes Instance.new accepts (everything the dump does not tag\n"
              "// NotCreatable) and %d classes tagged Service, which are the names\n"
              "// game:GetService resolves. Services are absent from the creatable set by\n"
              "// construction, which is what makes Instance.new(\"Workspace\") fail on\n"
              "// Roblox while game:GetService(\"Workspace\") succeeds.\n"
              % (len(class_names), len(service_names)))
    out.write("#pragma once\n\n")
    out.write("#include <string_view>\n")
    out.write("#include <unordered_set>\n\n")
    out.write("namespace customluau::robloxclasses {\n\n")
    write_set(out, "creatable", class_names)
    out.write("// Whether Instance.new(name) succeeds on Roblox.\n")
    out.write("inline bool isCreatable(std::string_view name)\n{\n")
    out.write("    return creatable().count(name) != 0;\n}\n\n")
    write_set(out, "services", service_names)
    out.write("// Whether game:GetService(name) resolves on Roblox.\n")
    out.write("inline bool isService(std::string_view name)\n{\n")
    out.write("    return services().count(name) != 0;\n}\n\n")
    out.write("}  // namespace customluau::robloxclasses\n")
    return out.getvalue()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", default=DEFAULT_OUT)
    parser.add_argument("--offline")
    args = parser.parse_args()

    dump = load(args.offline)
    class_names = creatable(dump)
    service_names = services(dump)
    if len(class_names) < 100:
        sys.exit("refusing to write a table with only %d classes" % len(class_names))
    if len(service_names) < 50:
        sys.exit("refusing to write a table with only %d services" % len(service_names))
    with io.open(args.out, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(render(class_names, service_names))
    print("wrote %s (%d creatable classes, %d services)"
          % (args.out, len(class_names), len(service_names)))


if __name__ == "__main__":
    main()
