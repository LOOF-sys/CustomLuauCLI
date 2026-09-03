"""Generate the REVERSE audit: members this host wrongly ANSWERS.

The surface probe (gen_surface_probe.py) finds members a real client has and
this host lacks. This is the other direction, and it is the one that actually
gets an emulator caught: a member the host answers where a client refuses is a
tell that no sample has to look for, because the wrong answer arrives on its
own.

*** BOTH HALVES, OR IT IS NOT AN AUDIT. *** For every class this emits

    NEGATIVE  every scriptable member name in the dump that the class does NOT
              reach -- reading any of them must fail
    POSITIVE  every member name it DOES reach -- reading them must succeed

The positive half is not decoration. Narrowing a member to its declaring class
is exactly the change that removes it from a class that really has it, and the
first version of that work refused `part.Changed` everywhere because `Changed`
is declared on `Object`, above `Instance`.

The same shape covers IsA, where it matters most: an audit that checked only
that true relationships hold reported "0 of 724 wrong" while three edges were
wrong -- Path2D claiming its own SIBLING GuiBase2d, CornerWedgePart claiming
Part, WeldConstraint claiming Constraint. Each handed the class an entire
surface a client refuses. The negative half found all three immediately.

*** TWO ARTIFACTS THAT LOOK EXACTLY LIKE DEFECTS. *** Both cost real time:

  * Deprecated is NOT absent. A Deprecated member with no security context is
    still present and callable on a client -- BasePart.GetRenderCFrame,
    Humanoid.GetPlayingAnimationTracks, InputAction.Fire. Excluding them made a
    correct host look like it was leaking 16 methods. Only NotScriptable and a
    security context actually remove a member.

  * A name can be a member on one class and a CHILD on another, and `obj[name]`
    cannot tell them apart. `workspace.LocalPlayer` and `game.Chat` are child
    lookups, and on a real client services genuinely are children of `game`.
    The generated probe checks `v.Parent == obj` before calling it a leak
    rather than carrying a list of exceptions.

Output is ONE fixture that computes the absent set at runtime from a shared
name list. Emitting every (class, absent-member) pair literally produced 49 MB
across four files; this is ~40x smaller for the same coverage.

    python tools/gen_reverse_audit.py [--offline <api-dump.json>]

Pass --offline tools/API-Dump.cached.json to regenerate deterministically.
"""

import argparse
import io
import json
import os
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
DUMP_URL = ("https://raw.githubusercontent.com/MaximumADHD/"
            "Roblox-Client-Tracker/roblox/API-Dump.json")
KINDS = ("Property", "Function", "Event")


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

# Enums and items the HOST has and the dump does not -- because the dump is
# behind the client, not because the host invented them. Measured 2026-09-03
# (probes ENUMCOUNT1, ENUMFIX1); the client's exact item lists are asserted by
# tests/enum_inventory_runtime.cmake.
#
# This list is the reason the negative half stays meaningful: without it the
# only way to keep the audit green was to stop adding measured corrections.
# Anything NOT named here that the host exposes beyond the dump is still a
# finding. Remove an entry when the dump catches up.
MEASURED_EXTRA_ENUMS = [
    "AudioSampleFormat",
    "BasicMeshPartShape",             # dump still calls it SolidPrimitiveType
    "BranchStatus",
    "MergeResolution",
    "MergeStatus",
    "PromptCreatePlatformContentResult",
    "ScrollState",
    "SlimTranscoderStatus",           # items changed; dump has the old seven
]
MEASURED_EXTRA_ITEMS = [
    ("TeleportMethod", "Teleport"),   # added upstream, value 7
]


def load_dump(offline):
    if offline:
        return json.load(io.open(offline, encoding="utf-8"))
    cache = os.path.join(HERE, "API-Dump.cached.json")
    if os.path.exists(cache):
        sys.stderr.write("using the cached dump at %s\n" % cache)
        return json.load(io.open(cache, encoding="utf-8"))
    with urllib.request.urlopen(DUMP_URL) as response:
        raw = response.read().decode("utf-8")
    io.open(cache, "w", encoding="utf-8").write(raw)
    return json.loads(raw)


def security_free(member):
    # READ security only. Requiring write access too excluded 69 readable
    # properties across 30 classes -- Player.User, AudioPlayer.IsPlaying,
    # BaseWrap.CageMeshId and the rest -- which a script can read on a client
    # and which this host was never checked against. Same reasoning as the
    # Capabilities note below: do not excuse a gap the guest can actually see.
    security = member.get("Security")
    if isinstance(security, dict):
        return security.get("Read", "None") == "None"
    return (security or "None") == "None"


def scriptable(member):
    # Deprecated deliberately NOT excluded -- see the module docstring.
    #
    # Capabilities is deliberately NOT consulted either. It reads like Security
    # and is not: it belongs to the sandboxed-script system, not to ordinary
    # script access. Frame.BackgroundColor3 carries {Read: [UI]},
    # Humanoid.WalkSpeed {AvatarBehavior}, Sound.Volume {LegacySound}, and all
    # three are plainly reachable. Filtering on it would have excused ~91% of
    # the remaining gap as "correctly absent".
    return ("NotScriptable" not in set(member.get("Tags") or [])
            and security_free(member))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--offline")
    parser.add_argument("--out", default=os.path.join(
        REPO, "tests", "fixtures", "reverse_audit.luau"))
    args = parser.parse_args()

    dump = load_dump(args.offline)
    by_name = {c["Name"]: c for c in dump["Classes"]}

    own = {}           # class -> {kind -> set(names)}
    own_any = {}       # class -> set(names of ANY member kind)
    all_names = {k: set() for k in KINDS}
    for cls in dump["Classes"]:
        buckets = {k: set() for k in KINDS}
        every = set()
        for member in cls.get("Members") or []:
            if not scriptable(member):
                continue
            every.add(member["Name"])
            kind = member.get("MemberType")
            if kind in buckets:
                buckets[kind].add(member["Name"])
                all_names[kind].add(member["Name"])
        own[cls["Name"]] = buckets
        own_any[cls["Name"]] = every

    def walk(name, table):
        out, current = set(), name
        while current and current in by_name:
            out |= table(current)
            current = by_name[current].get("Superclass")
        return out

    def chain(name):
        out, current = [], name
        while current and current in by_name:
            out.append(current)
            current = by_name[current].get("Superclass")
        return out

    def tags(name):
        return set(by_name.get(name, {}).get("Tags") or [])

    targets = []
    for name in sorted(by_name):
        if "Service" in tags(name):
            targets.append((name, 'game:GetService("%s")' % name))
        elif "NotCreatable" not in tags(name):
            targets.append((name, 'Instance.new("%s")' % name))
    targets.append(("Workspace", "workspace"))
    targets.append(("DataModel", "game"))

    def lua_list(names):
        return "{" + ",".join('"%s"' % n for n in sorted(names)) + "}"

    out = [PRELUDE]
    out.append("local ALL = {")
    for kind in KINDS:
        out.append('  %s = %s,' % (kind, lua_list(all_names[kind])))
    out.append("}")
    out.append("local CASES = {")
    for cls, expr in targets:
        reach_any = walk(cls, lambda c: own_any[c])
        line = ['  {name = "%s", make = function() return %s end,' % (cls, expr)]
        line.append('   any = %s,' % lua_list(reach_any))
        for kind in KINDS:
            line.append('   %s = %s,'
                        % (kind, lua_list(walk(cls, lambda c: own[c][kind]))))
        line.append('   isa = %s},' % lua_list(chain(cls)))
        out.append("\n".join(line))
    out.append("}")
    out.append("local EVERY_CLASS = %s"
               % lua_list(n for n in by_name))

    # *** ENUMS, BOTH DIRECTIONS, DEPRECATED INCLUDED. *** The forward canary
    # checks that every item the dump names exists with the right value, and
    # SKIPS Deprecated ones -- so nothing had ever checked whether the host
    # carries a deprecated item (it does; they are present on a client just as
    # deprecated members are callable), nor whether it has invented an enum or
    # an item of its own. An enum item that exists only here is a direct tell.
    out.append("-- Enums/items the host has BEYOND the dump on purpose; see")
    out.append("-- MEASURED_EXTRA_ENUMS in tools/gen_reverse_audit.py.")
    out.append("local EXTRA_OK = {")
    for name in sorted(MEASURED_EXTRA_ENUMS):
        out.append('  ["%s"] = true,' % name)
    out.append("}")
    out.append("local EXTRA_OK_ITEM = {")
    for enum, item in sorted(MEASURED_EXTRA_ITEMS):
        out.append('  ["%s.%s"] = true,' % (enum, item))
    out.append("}")
    out.append("local WANT_ENUM = {")
    for enum in sorted(dump["Enums"], key=lambda e: e["Name"]):
        if enum["Name"] in STALE_DUMP_ENUMS:
            continue
        pairs = ",".join('["%s"]=%d' % (i["Name"], i["Value"])
                         for i in sorted(enum["Items"], key=lambda i: i["Name"]))
        out.append('  ["%s"] = {%s},' % (enum["Name"], pairs))
    out.append("}")
    out.append(BODY)

    io.open(args.out, "w", encoding="utf-8", newline="\n").write(
        "\n".join(out) + "\n")
    sys.stderr.write("wrote %s -- %d classes\n" % (args.out, len(targets)))


PRELUDE = '''-- GENERATED by tools/gen_reverse_audit.py -- do not edit by hand.
--
-- The REVERSE audit: members this host wrongly ANSWERS, and ancestors it
-- wrongly CLAIMS. Both halves of both directions are checked; see the
-- generator's docstring for why the positive half is not optional.
--
-- A member is only a leak if it is not a CHILD: `obj[name]` finds children too,
-- and on a real client services are children of `game`.'''

BODY = '''
local leaked, missing, claimed, unmet = 0, 0, 0, 0
-- A cap PER CATEGORY, not one shared budget: with thousands of MISSING rows a
-- single cap swallows the four categories that matter and the run looks clean.
local shown = {}
-- Detail lines are capped per tag so a large gap does not bury the summary.
-- The cap is ANNOUNCED rather than silent: 25 MISSING lines under a summary
-- reading "missing = 1485" otherwise looks like a sample, or like something
-- went wrong, and a reader has no way to tell truncation from completeness.
local NOTE_CAP = 25
local function note(tag, text)
  shown[tag] = (shown[tag] or 0) + 1
  if shown[tag] <= NOTE_CAP then
    print(text)
  elseif shown[tag] == NOTE_CAP + 1 then
    print("RA| ... more " .. tag .. " lines follow; only the first " ..
          NOTE_CAP .. " are shown. The count below is the whole set.")
  end
end

local function set(list)
  local out = {}
  for _, name in ipairs(list) do out[name] = true end
  return out
end

for _, case in ipairs(CASES) do
  local ok, obj = pcall(case.make)
  if ok and obj then
    local reachable = set(case.any)
    for _, kind in ipairs({"Property", "Function", "Event"}) do
      -- NEGATIVE: nothing outside the class's own surface may answer
      for _, name in ipairs(ALL[kind]) do
        if not reachable[name] then
          local got, value = pcall(function() return obj[name] end)
          if got and value ~= nil then
            -- a CHILD of this object is not a leaked member
            local isChild = false
            if typeof(value) == "Instance" then
              local okp, parent = pcall(function() return value.Parent end)
              isChild = okp and parent == obj
            end
            if not isChild then
              leaked = leaked + 1
              note("LEAK", "RA| LEAK " .. case.name .. "." .. name)
            end
          end
        end
      end
      -- POSITIVE: everything it does reach must answer.
      -- *** A nil VALUE IS NOT AN ABSENT MEMBER. *** This host RAISES for a
      -- member a class does not have, so pcall succeeding IS the existence
      -- test. Treating nil as absent reported Instance.Parent and
      -- Model.PrimaryPart missing on every freshly constructed object, where
      -- nil is simply the correct value.
      for _, name in ipairs(case[kind]) do
        local got = pcall(function() return obj[name] end)
        if not got then
          missing = missing + 1
          note("MISSING", "RA| MISSING " .. case.name .. "." .. name)
        end
      end
    end
    -- IsA, both directions
    local ancestors = set(case.isa)
    for _, other in ipairs(EVERY_CLASS) do
      local got, answer = pcall(function() return obj:IsA(other) end)
      if ancestors[other] then
        if not (got and answer == true) then
          unmet = unmet + 1
          note("UNMET", "RA| UNMET " .. case.name .. " IsA(" .. other .. ")")
        end
      elseif got and answer == true then
        claimed = claimed + 1
        note("CLAIMS", "RA| CLAIMS " .. case.name .. " IsA(" .. other .. ")")
      end
    end
  end
end

-- ENUMS -- positive half
local enumBad, enumExtra = 0, 0
for enumName, items in pairs(WANT_ENUM) do
  local ok, e = pcall(function() return Enum[enumName] end)
  if not ok or e == nil then
    enumBad = enumBad + 1
    note("ENUM", "RA| ENUM MISSING Enum." .. enumName)
  else
    for itemName, value in pairs(items) do
      local got, item = pcall(function() return e[itemName] end)
      if not got or item == nil then
        enumBad = enumBad + 1
        note("ENUM", "RA| ENUM MISSING Enum." .. enumName .. "." .. itemName)
      elseif item.Value ~= value then
        enumBad = enumBad + 1
        note("ENUM", string.format("RA| ENUM VALUE Enum.%s.%s is %s want %d",
          enumName, itemName, tostring(item.Value), value))
      end
    end
  end
end

-- ENUMS -- negative half. Walk what the host ACTUALLY exposes; an enum or item
-- the dump does not name exists only here.
local okAll, all = pcall(function() return Enum:GetEnums() end)
if not okAll then
  enumExtra = enumExtra + 1
  print("RA| ENUM GetEnums UNAVAILABLE -- the negative half cannot run, and a")
  print("RA| zero below would be vacuous rather than clean")
else
  for _, e in ipairs(all) do
    local name = tostring(e)
    local want = WANT_ENUM[name]
    if want == nil then
      if not EXTRA_OK[name] then
        enumExtra = enumExtra + 1
        note("ENUM", "RA| ENUM EXTRA Enum." .. name)
      end
    else
      local okItems, items = pcall(function() return e:GetEnumItems() end)
      if okItems then
        for _, item in ipairs(items) do
          if want[item.Name] == nil
             and not EXTRA_OK_ITEM[name .. "." .. item.Name] then
            enumExtra = enumExtra + 1
            note("ENUM", "RA| ENUM EXTRA Enum." .. name .. "." .. item.Name)
          end
        end
      end
    end
  end
end

print("RA| enumWrong = " .. tostring(enumBad))
print("RA| enumExtra = " .. tostring(enumExtra))
print("RA| leaked = " .. tostring(leaked))
print("RA| claimed = " .. tostring(claimed))
print("RA| missing = " .. tostring(missing))
print("RA| unmet = " .. tostring(unmet))
'''


if __name__ == "__main__":
    main()
