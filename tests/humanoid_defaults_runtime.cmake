# Humanoid was the LARGEST single gap in the forward audit -- 59 of the 2,018
# members a client has that this host did not -- and it is the class an ESP or
# anti-cheat sample reads first. 26 properties and 7 methods are now present,
# every default CAPTURED from a real client 2026-08-31 (probe HUM1) on a fresh
# Instance.new("Humanoid") rather than written from documentation.
#
# Three would have been wrong if guessed, which is why they are captured:
#
#     FloorMaterial      Enum.Material.AIR, not a solid material. A Humanoid
#                        standing on nothing is the default, and "Plastic" is
#                        the obvious wrong answer.
#     HealthDisplayType  DisplayWhenDamaged, not AlwaysOn or AlwaysOff.
#     NameOcclusion      OccludeAll -- and its ORDINAL is 2. I wrote 3 from
#                        memory and the enum table caught it.
#
# The six instance-valued members (RootPart, Torso, SeatPart, WalkToPart and the
# two legs) are nil on a Humanoid with no character around it, which is what
# this host has and what the client answered for the same object.
#
# The seven methods answer a VALUE for a fresh Humanoid, which is why they could
# be captured at all: it is not moving, has no accessories and is in no state.
# The other 26 absent members are ACTIONS -- LoadAnimation, ApplyDescription,
# EquipTool, BuildRigFromAttachments -- which need machinery this host does not
# have, and are deliberately still absent rather than stubbed.
#
# The last assertion is the scope guard: none of the seven may appear on an
# ordinary instance, which is how the method table was widened safely.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/humanoid.lua"
"local h = Instance.new(\"Humanoid\")
local function tos(v) local ok,s = pcall(tostring,v) return ok and s or \"<raised>\" end
local bad = 0
local function want(name, ty, text)
  local ok, v = pcall(function() return h[name] end)
  if not ok or typeof(v) ~= ty or tos(v) ~= text then
    bad = bad + 1
    print(string.format(\"HU| WRONG %-24s got %s [%s] want %s [%s]\",
      name, ok and typeof(v) or \"RAISED\", tos(v), ty, text))
  end
end
want(\"AutoJumpEnabled\", \"boolean\", \"true\")
want(\"AutomaticScalingEnabled\", \"boolean\", \"true\")
want(\"BreakJointsOnDeath\", \"boolean\", \"true\")
want(\"CameraOffset\", \"Vector3\", \"0, 0, 0\")
want(\"DisplayName\", \"string\", \"\")
want(\"EvaluateStateMachine\", \"boolean\", \"true\")
want(\"FloorMaterial\", \"EnumItem\", \"Enum.Material.Air\")
want(\"HealthDisplayDistance\", \"number\", \"100\")
want(\"HealthDisplayType\", \"EnumItem\", \"Enum.HumanoidHealthDisplayType.DisplayWhenDamaged\")
want(\"Jump\", \"boolean\", \"false\")
want(\"LeftLeg\", \"nil\", \"nil\")
want(\"MoveDirection\", \"Vector3\", \"0, 0, 0\")
want(\"NameDisplayDistance\", \"number\", \"100\")
want(\"NameOcclusion\", \"EnumItem\", \"Enum.NameOcclusion.OccludeAll\")
want(\"PlatformStand\", \"boolean\", \"false\")
want(\"RequiresNeck\", \"boolean\", \"true\")
want(\"RightLeg\", \"nil\", \"nil\")
want(\"RootPart\", \"nil\", \"nil\")
want(\"SeatPart\", \"nil\", \"nil\")
want(\"Sit\", \"boolean\", \"false\")
want(\"TargetPoint\", \"Vector3\", \"0, 0, 0\")
want(\"Torso\", \"nil\", \"nil\")
want(\"UseJumpPower\", \"boolean\", \"true\")
want(\"WalkToPart\", \"nil\", \"nil\")
want(\"WalkToPoint\", \"Vector3\", \"0, 0, 0\")
want(\"maxHealth\", \"number\", \"100\")
print(\"HU| wrong = \" .. tostring(bad))
-- the seven methods that answer a value for a fresh Humanoid
print(\"HU| state = \" .. tos(h:GetState()))
print(\"HU| move = \" .. tos(h:GetMoveVelocity()))
print(\"HU| tables = \" .. #h:GetAccessories() .. #h:GetStatuses() .. #h:GetPlayingAnimationTracks())
print(\"HU| stateEnabled = \" .. tos(h:GetStateEnabled(Enum.HumanoidStateType.Jumping)))
local ok, e = pcall(function() return h:GetLimb() end)
print(\"HU| limbErr = \" .. (tostring(e):gsub(\"^.-:%d+: \", \"\")))
-- none of the seven may appear on an ordinary instance
local p = Instance.new(\"Part\")
local leak = 0
for _, n in ipairs({\"GetState\", \"GetMoveVelocity\", \"GetAccessories\", \"GetStatuses\", \"GetPlayingAnimationTracks\", \"GetStateEnabled\", \"GetLimb\"}) do
  if pcall(function() return p[n] end) then leak = leak + 1 end
end
print(\"HU| leaked = \" .. tostring(leak))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/humanoid.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # all 26 captured defaults, type and value
        "HU| wrong = 0"
        "HU| state = Enum.HumanoidStateType.None"
        "HU| move = 0, 0, 0"
        "HU| tables = 000"
        "HU| stateEnabled = true"
        "HU| limbErr = Argument 1 missing or nil"
        # ...and none of the seven leaks onto a Part
        "HU| leaked = 0")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "Humanoid no longer matches the captured client:\n  expected: ${expected}"
            "\n--- output ---\n${all}")
    endif()
endforeach()
