# *** A MISSING PAIR OF BRACES PUT TWELVE ScreenGui PROPERTIES ON EVERY
# INSTANCE. *** The seeding code read:
#
#     if (className_ == "ScreenGui")
#         properties_["ZIndexBehavior"] = ...;
#         properties_["AbsolutePosition"] = ...;      // <-- unconditional
#         properties_["ScreenInsets"] = ...;          // <-- unconditional
#         ...
#
# Only the FIRST line was guarded. Everything after it ran for every instance,
# so part.ScreenInsets, part.SelectionBehaviorUp and ten others answered a value
# where a real client raises "ScreenInsets is not a valid member of Part".
#
# Found by the REVERSE audit for properties: every scriptable property in the
# API dump that a Part should NOT have -- 1569 of them -- read off a Part to see
# which answered. Twelve did, and all twelve came from this one `if`. The same
# audit for METHODS found 128 leaking, so this is that defect's other half.
#
# Confirmed against a real client 2026-08-31 (Studio harness, probe PROPLEAK1),
# which also settles a distinction a coarser fix would have missed: ScreenGui
# has all twelve, but a Frame has only NINE. ClipToDeviceSafeArea,
# SafeAreaCompatibility and ScreenInsets are ScreenGui-only, and the other nine
# are GuiObject-wide. All three objects are asserted below, because a fix that
# simply moved everything into the ScreenGui branch would take those nine away
# from Frame and be just as wrong in the other direction.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/propleak.lua"
"local part = Instance.new(\"Part\")
local screen = Instance.new(\"ScreenGui\")
local frame = Instance.new(\"Frame\")
local bad = 0
local function want(name, onPart, onScreen, onFrame)
  local a = pcall(function() return part[name] end)
  local b = pcall(function() return screen[name] end)
  local c = pcall(function() return frame[name] end)
  if a ~= onPart or b ~= onScreen or c ~= onFrame then
    bad = bad + 1
    print(string.format(\"PL| WRONG %-24s part=%s screen=%s frame=%s\",
      name, tostring(a), tostring(b), tostring(c)))
  end
end
want(\"AbsolutePosition\", false, true, true)
want(\"AutoLocalize\", false, true, true)
want(\"ClipToDeviceSafeArea\", false, true, false)
want(\"Localize\", false, true, true)
want(\"RootLocalizationTable\", false, true, true)
want(\"SafeAreaCompatibility\", false, true, false)
want(\"ScreenInsets\", false, true, false)
want(\"SelectionBehaviorDown\", false, true, true)
want(\"SelectionBehaviorLeft\", false, true, true)
want(\"SelectionBehaviorRight\", false, true, true)
want(\"SelectionBehaviorUp\", false, true, true)
want(\"SelectionGroup\", false, true, true)
print(\"PL| wrong = \" .. tostring(bad))
-- the exact refusal a client gives, verbatim
local ok, err = pcall(function() return part.ScreenInsets end)
print(\"PL| msg = \" .. (tostring(err):gsub(\"^.-:%d+: \", \"\")))
-- ZIndexBehavior was the ONE line the broken `if` actually guarded
print(\"PL| zindex = \" .. tostring(pcall(function() return screen.ZIndexBehavior end))
  .. \" \" .. tostring(pcall(function() return part.ZIndexBehavior end)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/propleak.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # all twelve, on all three objects, in both directions
        "PL| wrong = 0"
        # the refusal reads exactly as a client's
        "PL| msg = ScreenInsets is not a valid member of Part \"Part\""
        # ZIndexBehavior was the one line the broken `if` did guard: still
        # ScreenGui-only, so the fix did not widen it
        "PL| zindex = true false")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "ScreenGui properties leaked onto other instances again:"
            "\n  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()

# *** TWO MORE OVER-BROAD SEEDINGS, FROM THE SAME AUDIT WIDENED TO 23 CLASSES. ***
# 37,237 property reads; seven answered where the dump says the class has no
# such member. All seven were these two blocks (the eighth apparent hit,
# workspace.LocalPlayer, is NOT a leak -- it resolves to a CHILD of that name,
# which is ordinary Roblox name lookup).
#
#   * Shape was seeded for every BasePart, so WedgePart.Shape and MeshPart.Shape
#     answered Block. A client raises; the dump declares Shape on Part,
#     ParticleEmitter, SurfaceGui and AudioTremolo, NOT on BasePart.
#
#   * DisplayOrder and IgnoreGuiInset were seeded for every LayerCollector, so
#     BillboardGui and SurfaceGui had them. The dump declares both on ScreenGui
#     ALONE -- while Enabled and ResetOnSpawn really are LayerCollector-wide.
#
# Both measured against a real client 2026-08-31 (probe PROPLEAK2).
#
# The negative AND positive cases are asserted together because each fix had an
# obvious wrong version: scoping Shape to Part could have dropped
# ParticleEmitter's own Shape, and moving all four LayerCollector properties to
# ScreenGui would have taken Enabled away from every BillboardGui.
file(WRITE "${WORK_DIR}/propscope.lua"
"local bad = 0
local function want(cls, prop, expected)
  local ok = pcall(function() return Instance.new(cls)[prop] end)
  if ok ~= expected then
    bad = bad + 1
    print(string.format(\"PS| WRONG %s.%s host=%s client=%s\",
      cls, prop, tostring(ok), tostring(expected)))
  end
end
want(\"Part\", \"Shape\", true)
want(\"WedgePart\", \"Shape\", false)
want(\"MeshPart\", \"Shape\", false)
want(\"ParticleEmitter\", \"Shape\", true)
want(\"ScreenGui\", \"DisplayOrder\", true)
want(\"ScreenGui\", \"IgnoreGuiInset\", true)
want(\"BillboardGui\", \"DisplayOrder\", false)
want(\"BillboardGui\", \"IgnoreGuiInset\", false)
want(\"SurfaceGui\", \"DisplayOrder\", false)
want(\"SurfaceGui\", \"IgnoreGuiInset\", false)
want(\"BillboardGui\", \"Enabled\", true)
want(\"BillboardGui\", \"ResetOnSpawn\", true)
want(\"SurfaceGui\", \"Enabled\", true)
want(\"SurfaceGui\", \"ResetOnSpawn\", true)
want(\"ScreenGui\", \"Enabled\", true)
print(\"PS| wrong = \" .. tostring(bad))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/propscope.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE s_out ERROR_VARIABLE s_err RESULT_VARIABLE s_res)
if(NOT s_res EQUAL 0)
    message(FATAL_ERROR "scope run failed (${s_res}):\n${s_out}${s_err}")
endif()
if(NOT "${s_out}${s_err}" MATCHES "PS\\| wrong = 0")
    message(FATAL_ERROR
        "a property is scoped to the wrong classes:\n${s_out}${s_err}")
endif()
