"""Generate a Luau probe that finds surface this host is MISSING.

Covers three things the dump is authoritative about: class MEMBERS, ENUM items
(name and numeric value), and SERVICE names.

The API dump is authoritative about what exists, so an absent member can be
found without capturing a client at all -- which makes this complementary to the
error-text and value sweeps, not a duplicate of them.

    python tools/gen_surface_probe.py [--offline <api-dump.json>] [--out <path>]
    custom-luau --executor <path>

*** READ THE SECURITY FIELD, NOT JUST THE MEMBER LIST. *** A member tagged with
any security context, or `NotScriptable`, is unreachable from a LocalScript and a
real client RAISES on it. Four Path2D members were nearly "fixed" into existence
on the strength of the member list alone, which would have answered where a
client refuses -- a tamper tell, and the reverse of the defect being chased. This
filter is the whole reason the output is trustworthy.

WHAT IT CANNOT DO: it checks EXISTENCE and shape, never behaviour or values. A
member can be present, the right type, and wrong -- and two were, both caught
only by exercising them rather than typechecking:

  * `childAdded` registered as its own signal EXISTED and never FIRED, because
    the model fires `ChildAdded`. Present-but-dead is worse than absent: a script
    connects successfully and silently never runs.
  * `BackgroundColor` stored as a default went STALE the moment a script assigned
    `BackgroundColor3`. It has to be computed from the live value.

So treat a clean run as "nothing is missing", never as "everything is right".\n"""
import argparse
import io
import json
import os
import re
import sys
import urllib.request

DUMP_URL = ("https://raw.githubusercontent.com/MaximumADHD/"
            "Roblox-Client-Tracker/roblox/API-Dump.json")

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)


# *** TWO ENUMS WHERE THE DUMP IS KNOWN-WRONG, NOT THE HOST. ***
#
# This audit treats the API dump as ground truth, which it usually is. For these
# two it is not, measured 2026-09-03 against a live client through the Studio
# harness (probes ENUMCOUNT1, ENUMFIX1):
#
#   SolidPrimitiveType   renamed upstream to BasicMeshPartShape, same three
#                        items. A client has NO Enum.SolidPrimitiveType -- it
#                        raises -- so the host must not keep the old name, and
#                        the dump's entry cannot be asserted.
#   SlimTranscoderStatus its items CHANGED, names and values both. The dump
#                        still has the seven-item pre-change list; a client has
#                        four (Unknown=0, Transcoding=1, Succeeded=2, Failed=3).
#
# They are skipped here rather than expected-to-fail, so this audit keeps its
# meaning for everything else. The real expectations live in
# tests/enum_inventory_runtime.cmake, which asserts the CLIENT's answers.
# Delete an entry from this set when the dump catches up -- the inventory test
# will then be the thing that fails if the host is wrong.
STALE_DUMP_ENUMS = {"SolidPrimitiveType", "SlimTranscoderStatus"}


def load_dump(offline):
    """Load the API dump, CACHING a fetched one so the run is repeatable.

    Running this with no arguments fetches the LIVE dump and regenerates the
    fixture against whatever Roblox ships today. That is the canary working as
    designed, but it makes the fixture non-reproducible: the test then fails the
    moment Roblox adds a member this host lacks, and there is no way to tell that
    from a genuine regression -- or to get the previous fixture back, since the
    dump it came from was never kept.

    So a fetched dump is written next to this script. Pass --offline with it to
    regenerate deterministically, and diff two caches to see exactly what Roblox
    changed. It is ~2.5 MB and gitignored by default; keep one deliberately if
    the fixture needs to be rebuildable.
    """
    if offline:
        return json.load(io.open(offline, encoding="utf-8"))
    with urllib.request.urlopen(DUMP_URL) as response:
        raw = response.read().decode("utf-8")
    cache = os.path.join(HERE, "API-Dump.cached.json")

    # *** NEVER CLOBBER AN EXISTING CACHE. *** This used to overwrite it on
    # every no-argument run, which destroys the only copy of the dump the rest
    # of the tooling was generated from -- kMethodOwners, kSignalOwners, the
    # captured-defaults test and the service-name test all come from it, and it
    # is gitignored, so the overwrite is UNRECOVERABLE.
    #
    # No loss has actually occurred: on 2026-08-31 a bare run of this script did
    # overwrite the cache, but the bytes were identical (sha256 dbe780b2..., 909
    # classes both sides), so nothing was lost. The guard is here because the
    # hazard is real, not because it has bitten.
    #
    # For the record, since it cost an hour: the canary's absent count moving
    # 881 -> 2,682 that day was NOT this. It was modelled_classes() below, which
    # scrapes the class list out of RobloxModel.cpp, widening from 90 to 318
    # classes when 433 inheritance edges were added for unrelated IsA work. The
    # PROVENANCE line in the generated fixture said the dump was unchanged the
    # whole time. Read it before blaming the dump.
    #
    # A fetched dump now lands beside the cache under its own name, and the
    # cache is only written when it does not already exist.
    if os.path.exists(cache):
        import time
        fresh = os.path.join(
            HERE, "API-Dump.fetched-%s.json" % time.strftime("%Y%m%d-%H%M%S"))
        try:
            io.open(fresh, "w", encoding="utf-8").write(raw)
            sys.stderr.write(
                "fetched the live API dump -> %s\n"
                "KEPT the existing cache untouched: it is the reference the\n"
                "generated tables were built from. To adopt the new dump,\n"
                "replace it deliberately and REGENERATE the tables that depend\n"
                "on it, or diff the two to see exactly what Roblox changed.\n"
                % fresh)
        except OSError as ex:
            sys.stderr.write("could not write the fetched dump (%s)\n" % ex)
    else:
        try:
            io.open(cache, "w", encoding="utf-8").write(raw)
            sys.stderr.write(
                "fetched the live API dump; cached at %s\n"
                "re-run with --offline that file to regenerate deterministically\n"
                % cache)
        except OSError as ex:
            sys.stderr.write("could not cache the dump (%s)\n" % ex)
    return json.loads(raw)


def reachable(member):
    """True when a LocalScript can actually READ this member.

    Write security does NOT disqualify a member. It used to: the test was
    `read gated OR write gated -> unreachable`, which excluded 69 properties
    across 30 classes that a script can read perfectly well. Player.User is one
    of them -- {Read: None, Write: RobloxSecurity} -- and a live client returns
    a value for it while this host RAISES, a divergence neither audit reported
    because neither was looking.

    Reading is the direction that matters for fidelity: a guest reads
    AudioPlayer.IsPlaying and gets a boolean on a client and an error here.
    """
    security = member.get("Security")
    if isinstance(security, dict):
        read = security.get("Read")
    else:
        read = security
    if read not in (None, "None"):
        return False
    return "NotScriptable" not in set(member.get("Tags", []))


def members(by_name, cls):
    """Own plus inherited, reachable only."""
    found = {"Property": set(), "Function": set(), "Event": set()}
    current, seen = cls, set()
    while current in by_name and current not in seen:
        seen.add(current)
        for member in by_name[current]["Members"]:
            if member["MemberType"] in found and reachable(member):
                found[member["MemberType"]].add(member["Name"])
        current = by_name[current].get("Superclass")
    return found


def modelled_classes():
    """The classes the host's own table names, so the probe tracks the source."""
    path = os.path.join(REPO, "src", "RobloxModel.cpp")
    text = io.open(path, encoding="utf-8", errors="replace").read()
    return set(re.findall(r'\{\s*"([A-Za-z0-9_]+)"\s*,\s*"[A-Za-z0-9_]+"\s*\}', text))


PRELUDE = '''-- GENERATED by tools/gen_surface_probe.py -- do not edit by hand.
--
-- PROVENANCE: {provenance}
--
-- A RED surface-probe TEST IS NOT NECESSARILY A REGRESSION. This file is
-- generated from the LIVE Roblox API dump unless --offline is passed, so
-- re-running the generator rebuilds it against whatever Roblox ships today --
-- and it will then fail the moment Roblox adds a member this host lacks. That is
-- the canary doing its job, not a bug in the emulator. Check whether the fixture
-- was regenerated BEFORE hunting for a fault in the host; the provenance line
-- above says which dump this build came from.
--
-- A fetched dump is cached at tools/API-Dump.cached.json. Pass it back with
-- --offline to regenerate deterministically, or diff two caches to see exactly
-- what Roblox changed.
--
-- Reports members a real client has that this host does not. Existence and shape
-- only: a member can be present, the right type, and still wrong. See the
-- generator's docstring for two that were.
local total, missing = 0, 0
local gaps = {}
local function probe(cls, obj, kind, names)
    for _, name in ipairs(names) do
        total = total + 1
        local ok, value = pcall(function() return obj[name] end)
        local good
        if kind == "Property" then
            good = ok
        elseif kind == "Function" then
            good = ok and type(value) == "function"
        else
            good = ok and typeof(value) == "RBXScriptSignal"
        end
        if not good then
            missing = missing + 1
            gaps[#gaps + 1] = string.format("%-26s %-9s %s", cls, kind, name)
        end
    end
end
local enumBad, enumTotal = 0, 0
local function enumitem(enum, item, value)
    enumTotal = enumTotal + 1
    local ok, got = pcall(function() return Enum[enum][item] end)
    if not ok or got == nil then
        enumBad = enumBad + 1
        print(string.format("ENUM MISSING  Enum.%s.%s", enum, item))
    elseif got.Value ~= value then
        enumBad = enumBad + 1
        print(string.format("ENUM VALUE    Enum.%s.%s is %d, dump says %d",
            enum, item, got.Value, value))
    end
end
local svcBad, svcTotal = 0, 0
local function service(name)
    svcTotal = svcTotal + 1
    local ok, svc = pcall(function() return game:GetService(name) end)
    if not ok or svc == nil then
        svcBad = svcBad + 1
        print("SERVICE REFUSED  " .. name)
    end
end
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--offline", help="a local API-Dump.json")
    parser.add_argument("--out", default=os.path.join(REPO, "tests", "fixtures",
                                                      "surface_probe.luau"))
    args = parser.parse_args()

    dump = load_dump(args.offline)
    by_name = {c["Name"]: c for c in dump["Classes"]}
    ours = {c for c in modelled_classes() if c in by_name}
    # Deprecated is NOT skipped, matching gen_reverse_audit's policy: a
    # Deprecated class that is still creatable is still usable, and older
    # exploit samples lean on exactly these -- BodyVelocity, BodyGyro,
    # BodyPosition, Hat, RocketPropulsion. Skipping them left the FORWARD gap
    # on 35 classes unmeasured; the reverse audit already covered them, so the
    # two tools disagreed about whether they counted.
    #
    # NotCreatable and Service stay: the first cannot be Instance.new'd to probe
    # at all, and the second is reached through GetService (though only its
    # RESOLUTION is checked today, never its members -- see the note in
    # tests/surface_probe_runtime.cmake).
    skip = {"NotCreatable", "Service"}
    targets = sorted(c for c in ours if not (set(by_name[c].get("Tags", [])) & skip))

    # PRELUDE carries a Lua "{}" literal, so substitute by REPLACE rather than
    # .format() -- formatting would treat that as a field and raise.
    import hashlib
    stamp = "sha256 %s (%d enums, %d classes)" % (
        hashlib.sha256(json.dumps(dump, sort_keys=True).encode("utf-8")).hexdigest()[:32],
        len(dump.get("Enums", [])), len(dump.get("Classes", [])))
    lines = [PRELUDE.replace("{provenance}", stamp)]
    for cls in targets:
        found = members(by_name, cls)
        lines.append('do local ok, obj = pcall(Instance.new, "%s")' % cls)
        lines.append("  if ok then")
        for kind in ("Property", "Function", "Event"):
            names = sorted(found[kind])
            if names:
                items = ", ".join('"%s"' % n for n in names)
                lines.append('    probe("%s", obj, "%s", {%s})' % (cls, kind, items))
        lines.append("  end end")
    # --- enums: name AND numeric value -------------------------------------
    lines.append('-- enum items: the dump gives the value too, so both are checked')
    for enum in dump["Enums"]:
        if enum["Name"] in STALE_DUMP_ENUMS:
            continue
        for item in enum["Items"]:
            if "Deprecated" in set(item.get("Tags", [])):
                continue
            lines.append('enumitem("%s", "%s", %d)'
                         % (enum["Name"], item["Name"], item["Value"]))

    # --- services -----------------------------------------------------------
    # Fetchability, AND -- since 2026-08-29 -- their MEMBERS.
    #
    # For a long time this only checked that game:GetService(name) succeeded, so
    # a service's members were never probed at all. That is not a small gap: it
    # is exactly why Workspace reported ZERO missing members here while
    # workspace.Gravity did not exist, and the whole Workspace surface had to be
    # found by capturing a real client instead. A sample stopped on Gravity long
    # before this test said anything.
    #
    # Services are probed through GetService rather than Instance.new, which
    # refuses them by design -- that difference is the entire reason they were
    # skipped in the first place.
    lines.append('-- every class the dump tags Service must be fetchable')
    for cls in dump["Classes"]:
        if "Service" in set(cls.get("Tags", [])):
            lines.append('service("%s")' % cls["Name"])
    lines.append('-- and their members, which used to go unprobed entirely')
    # Deprecated services are included too, matching the class walk above and
    # gen_reverse_audit's policy. There are four -- Hopper, JointsService,
    # OpenCloudService, PointsService -- and three of them RESOLVE normally.
    # Hopper answers nil (measured, DEPSVC2; see the note in RobloxClassTable.hpp)
    # and the `if ok and obj` guard below skips it without reporting phantom
    # gaps, which is why including it costs nothing.
    service_targets = sorted(
        c for c in ours if "Service" in set(by_name[c].get("Tags", [])))
    for cls in service_targets:
        found = members(by_name, cls)
        lines.append('do local ok, obj = pcall(function() return game:GetService("%s") end)'
                     % cls)
        lines.append("  if ok and obj then")
        for kind in ("Property", "Function", "Event"):
            names = sorted(found[kind])
            if names:
                items = ", ".join('"%s"' % n for n in names)
                lines.append('    probe("%s", obj, "%s", {%s})' % (cls, kind, items))
        lines.append("  end end")

    # *** THE SINGLETONS ARE REACHED NEITHER WAY. *** `game` is a DataModel:
    # NotCreatable, and NOT tagged Service, so Instance.new skipped it and the
    # GetService sweep skipped it too. Its whole surface -- and everything it
    # inherits from ServiceProvider -- went unprobed for the life of this
    # canary. That hid 18 real members, among them BindToClose and the legacy
    # lowercase `game:service()` / `game:getService()`, which older and
    # obfuscated code still uses and which died here as a nil index.
    #
    # Found by a REVERSE audit that probed `game` directly and reported
    # absences the forward canary had never listed. A gap in the instrument
    # reads exactly like an absence of defects.
    lines.append("-- singletons: reachable by neither Instance.new nor GetService")
    for cls, expr in (("DataModel", "game"), ("Workspace", "workspace")):
        if cls not in by_name:
            continue
        found = members(by_name, cls)
        lines.append('do local ok, obj = pcall(function() return %s end)' % expr)
        lines.append("  if ok and obj then")
        for kind in ("Property", "Function", "Event"):
            names = sorted(found[kind])
            if names:
                items = ", ".join('"%s"' % n for n in names)
                lines.append('    probe("%s", obj, "%s", {%s})' % (cls, kind, items))
        lines.append("  end end")

    lines.append("table.sort(gaps)")
    lines.append("for _, gap in ipairs(gaps) do print(gap) end")
    lines.append('print(string.format("TOTAL %d members across %d classes, %d absent",'
                 " total, " + str(len(targets)) + ", missing))")
    lines.append('print(string.format("ENUMS %d items, %d wrong", enumTotal, enumBad))')
    lines.append('print(string.format("SERVICES %d, %d refused", svcTotal, svcBad))')

    io.open(args.out, "w", encoding="utf-8", newline="\n").write("\n".join(lines) + "\n")
    sys.stderr.write("wrote %s -- %d classes\n" % (args.out, len(targets)))


if __name__ == "__main__":
    main()
