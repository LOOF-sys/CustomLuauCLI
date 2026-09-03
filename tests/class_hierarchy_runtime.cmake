# *** IsA MUST FOLLOW THE REAL CLASS HIERARCHY. ***
#
# The inheritance map was hand-written and partial. An audit of every creatable
# class against every ancestor the Roblox API dump gives it found 259 of 724
# relationships answering FALSE where a client answers true:
#
#     BodyVelocity:IsA("BodyMover")            false
#     BlurEffect:IsA("PostEffect")             false
#     CharacterMesh:IsA("CharacterAppearance") false
#     ChorusSoundEffect:IsA("SoundEffect")     false
#     TextLabel:IsA("GuiLabel")                false
#     Part:IsA("FormFactorPart")               false
#
# IsA is exactly what an anti-tamper sample asks -- the ones run against this
# host used IsA("WorldRoot"), IsA("ScreenGui"), IsA("Folder") and IsA("Part") --
# so a false answer is a direct tell, not an internal detail. It is now 0 of 724.
#
# This surfaced from the method-scoping work rather than from a sample:
# AdGui:GetLayoutNodeTree stopped resolving once methods were scoped to their
# declaring class, because the host had AdGui inheriting straight from Instance
# instead of through LayerCollector. The scoping was right; the hierarchy was
# wrong, and had been all along -- scoping just made it visible.
#
# The fix was in two passes, both conservative:
#   * 431 missing edges ADDED from the dump, touching nothing that existed.
#   * 18 shortcut edges REFINED (Part went straight to BasePart where a client
#     goes through FormFactorPart), and only where the old parent stays
#     reachable through the new chain -- so no IsA that answered true before
#     answers false now.
#
# 40 conflicting edges were deliberately LEFT ALONE and are asserted below: the
# synthetic "Service" base this host inserts (the dump has no such class, but
# Lighting:IsA("Service") answers true here and things depend on it).
#
# *** THE AUDIT BEHIND ALL OF THIS WAS ONE-SIDED, AND SAID SO NOWHERE. ***
# "0 of 724" only ever meant every relationship that SHOULD hold DOES. It never
# asked the opposite question -- whether a class claims an ancestor it has no
# right to -- which is the direction that actually gets an emulator caught,
# because the class then answers a whole surface a client refuses.
#
# Adding that half on 2026-08-31 (317,633 negative checks across 353 classes)
# found three wrong edges the positive half could never see, all of them
# shortcuts to a SIBLING or a descendant rather than the real parent:
#
#     CornerWedgePart -> Part        should be BasePart
#     WeldConstraint  -> Constraint  should be Instance
#     Path2D          -> GuiBase2d   should be GuiBase
#
# Path2D was the one previously recorded here as measured. It was not -- see
# the assertion below. An audit that can only confirm is not an audit.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/isa.lua"
"local bad = 0
local function want(expr, cls, anc, expected)
  local ok, r = pcall(function() return expr:IsA(anc) end)
  if not ok or r ~= expected then
    bad = bad + 1
    print(string.format(\"IA| WRONG %-24s IsA(%-22s) = %s want %s\",
      cls, anc, ok and tostring(r) or \"RAISED\", tostring(expected)))
  end
end
want(Instance.new(\"BodyVelocity\"), \"BodyVelocity\", \"BodyMover\", true)
want(Instance.new(\"BodyGyro\"), \"BodyGyro\", \"BodyMover\", true)
want(Instance.new(\"BlurEffect\"), \"BlurEffect\", \"PostEffect\", true)
want(Instance.new(\"ColorCorrectionEffect\"), \"ColorCorrectionEffect\", \"PostEffect\", true)
want(Instance.new(\"CharacterMesh\"), \"CharacterMesh\", \"CharacterAppearance\", true)
want(Instance.new(\"BodyColors\"), \"BodyColors\", \"CharacterAppearance\", true)
want(Instance.new(\"ChorusSoundEffect\"), \"ChorusSoundEffect\", \"SoundEffect\", true)
want(Instance.new(\"CompressorSoundEffect\"), \"CompressorSoundEffect\", \"SoundEffect\", true)
want(Instance.new(\"BuoyancySensor\"), \"BuoyancySensor\", \"SensorBase\", true)
want(Instance.new(\"BoxHandleAdornment\"), \"BoxHandleAdornment\", \"HandleAdornment\", true)
want(Instance.new(\"BoxHandleAdornment\"), \"BoxHandleAdornment\", \"GuiBase3d\", true)
want(Instance.new(\"Part\"), \"Part\", \"FormFactorPart\", true)
want(Instance.new(\"Part\"), \"Part\", \"BasePart\", true)
want(Instance.new(\"Part\"), \"Part\", \"PVInstance\", true)
want(Instance.new(\"MeshPart\"), \"MeshPart\", \"TriangleMeshPart\", true)
want(Instance.new(\"MeshPart\"), \"MeshPart\", \"BasePart\", true)
want(Instance.new(\"TextLabel\"), \"TextLabel\", \"GuiLabel\", true)
want(Instance.new(\"TextLabel\"), \"TextLabel\", \"GuiObject\", true)
want(Instance.new(\"TextLabel\"), \"TextLabel\", \"GuiBase2d\", true)
want(Instance.new(\"TextLabel\"), \"TextLabel\", \"GuiBase\", true)
want(Instance.new(\"ImageLabel\"), \"ImageLabel\", \"GuiLabel\", true)
want(Instance.new(\"SurfaceGui\"), \"SurfaceGui\", \"SurfaceGuiBase\", true)
want(Instance.new(\"SurfaceGui\"), \"SurfaceGui\", \"LayerCollector\", true)
want(Instance.new(\"AdGui\"), \"AdGui\", \"LayerCollector\", true)
want(Instance.new(\"AdGui\"), \"AdGui\", \"GuiBase2d\", true)
want(Instance.new(\"Tool\"), \"Tool\", \"BackpackItem\", true)
want(Instance.new(\"Tool\"), \"Tool\", \"Model\", true)
want(Instance.new(\"UIListLayout\"), \"UIListLayout\", \"UIGridStyleLayout\", true)
want(Instance.new(\"UIListLayout\"), \"UIListLayout\", \"UILayout\", true)
want(Instance.new(\"UIListLayout\"), \"UIListLayout\", \"UIComponent\", true)
want(Instance.new(\"UIListLayout\"), \"UIListLayout\", \"UIBase\", true)
want(Instance.new(\"UISizeConstraint\"), \"UISizeConstraint\", \"UIConstraint\", true)
want(Instance.new(\"SelectionBox\"), \"SelectionBox\", \"InstanceAdornment\", true)
want(Instance.new(\"ScreenGui\"), \"ScreenGui\", \"LayerCollector\", true)
want(Instance.new(\"Frame\"), \"Frame\", \"GuiObject\", true)
want(Instance.new(\"Model\"), \"Model\", \"PVInstance\", true)
want(Instance.new(\"Folder\"), \"Folder\", \"Instance\", true)
want(Instance.new(\"Part\"), \"Part\", \"Model\", false)
want(Instance.new(\"Folder\"), \"Folder\", \"BasePart\", false)
want(Instance.new(\"Frame\"), \"Frame\", \"BasePart\", false)
want(Instance.new(\"Part\"), \"Part\", \"GuiObject\", false)
want(game:GetService(\"Lighting\"), \"Lighting\", \"Service\", true)
want(game:GetService(\"Players\"), \"Players\", \"Service\", true)
want(game:GetService(\"Debris\"), \"Debris\", \"Service\", true)
-- *** PATH2D IS A GuiBase, NOT A GuiBase2d -- THEY ARE SIBLINGS. ***
-- This asserted true until 2026-08-31 on the strength of a source comment
-- this file cited as "measured". It was not: the comment named no probe and
-- no date, and the reason it gave -- "it carries the Absolute members" -- is
-- contradicted by the dump, where Path2D declares 23 members of its own and
-- not one is an Absolute. Every capture that reads AbsolutePosition reads it
-- on BillboardGui, SurfaceGui or Frame; none ever read a Path2D.
-- The false edge handed Path2D the whole GuiBase2d surface -- the three
-- Absolutes, AutoLocalize, Localize, RootLocalizationTable, the four
-- SelectionBehaviour properties, SelectionGroup and SelectionChanged -- all
-- of which a client refuses on a Path2D. A REAL capture of any one of them
-- answering would overturn this; a comment asserting it is not enough.
want(Instance.new(\"Path2D\"), \"Path2D\", \"GuiBase2d\", false)
want(Instance.new(\"Path2D\"), \"Path2D\", \"GuiBase\", true)
want(Instance.new(\"Path2D\"), \"Path2D\", \"Instance\", true)
-- ...and the two other edges the NEGATIVE half of the audit caught
want(Instance.new(\"CornerWedgePart\"), \"CornerWedgePart\", \"Part\", false)
want(Instance.new(\"CornerWedgePart\"), \"CornerWedgePart\", \"BasePart\", true)
want(Instance.new(\"WeldConstraint\"), \"WeldConstraint\", \"Constraint\", false)
want(Instance.new(\"WeldConstraint\"), \"WeldConstraint\", \"Instance\", true)
-- the method that exposed the gap: it lives on LayerCollector
print(\"IA| adgui-method = \" .. typeof(Instance.new(\"AdGui\").GetLayoutNodeTree))
print(\"IA| wrong = \" .. tostring(bad))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox local "StarterPlayer.StarterPlayerScripts"
            "${WORK_DIR}/isa.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # every relationship above, in both directions, and the exceptions
        "IA| wrong = 0"
        # the method whose disappearance exposed the AdGui gap
        "IA| adgui-method = function")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "the class hierarchy no longer matches the API dump:"
            "\n  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
