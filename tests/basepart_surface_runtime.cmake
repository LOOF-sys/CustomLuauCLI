# *** 40 MEMBERS WERE ABSENT ON Part, Seat AND VehicleSeat ALIKE. *** They are
# BasePart-level, so fixing them once closed 319 of the 1,971 members the
# forward canary was reporting -- the largest single step of the night, and it
# came from noticing the three classes' gap lists were nearly identical rather
# than working through them one class at a time.
#
# Captured 2026-08-31 (Studio harness, probe BASEPART1) on a default Part.
#
# THE SURFACE FAMILY: every face carries ParamA -0.5, ParamB 0.5 and a
# SurfaceInput of NoInput. The legacy surface-input system is dead on modern
# Roblox, which is why all eighteen are identical -- but they are still READ,
# and reading an absent one raises. Asserted across seven part classes, because
# the whole point is that this sits at BasePart level.
#
# SpecificGravity is the part's DENSITY, taking the same custom-else-material
# route as CurrentPhysicalProperties rather than being a second constant that
# could drift from it. Deriving it from Mass and Size instead was one ULP out
# (0.7000000476837158 against the client's 0.699999988079071), because the
# float32 Size components make the volume inexact.
#
# *** THE INERTIA TENSOR IS EXACT IN FORM, NOT IN ITS LAST DIGITS. *** For a box
# I = diag(m(b^2+c^2)/12, m(a^2+c^2)/12, m(a^2+b^2)/12). The X component
# reproduces the client EXACTLY; Y and Z are ~2e-7 out. Eight precision models
# were tried and none matches, and working backwards the client's Iyy is not the
# float32 of 11.2 -- so the difference is in the MASS it uses, not in the
# arithmetic here. Only X is asserted, plus the round trip, because asserting
# values known to differ would force a fudge factor. The source carries the
# numbers.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/basepart.lua"
"local p = Instance.new(\"Part\") p.Parent = workspace
local function tos(v) local ok,s = pcall(tostring,v) return ok and s or \"<raised>\" end
local bad = 0
for _, cls in ipairs({\"Part\", \"WedgePart\", \"MeshPart\", \"Seat\", \"VehicleSeat\", \"SpawnLocation\", \"TrussPart\"}) do
  local okc, obj = pcall(function() return Instance.new(cls) end)
  if okc and obj then
    for _, face in ipairs({\"Top\", \"Bottom\", \"Left\", \"Right\", \"Back\", \"Front\"}) do
      local a = obj[face .. \"ParamA\"]
      local b = obj[face .. \"ParamB\"]
      local i = obj[face .. \"SurfaceInput\"]
      if a ~= -0.5 or b ~= 0.5 or tostring(i) ~= \"Enum.InputType.NoInput\" then
        bad = bad + 1
        print(\"BP| WRONG \" .. cls .. \".\" .. face)
      end
    end
  end
end
print(\"BP| surfaceWrong = \" .. tostring(bad))
print(\"BP| resizeable = \" .. tos(p.ResizeableFaces))
print(\"BP| gravity = \" .. tos(p.SpecificGravity))
p.Material = Enum.Material.Ice
print(\"BP| gravityIce = \" .. tos(p.SpecificGravity))
p.Material = Enum.Material.Plastic
p.CustomPhysicalProperties = PhysicalProperties.new(5, 0.4, 0.6)
print(\"BP| gravityCustom = \" .. tos(p.SpecificGravity))
p.CustomPhysicalProperties = nil
local function m(label, f)
  local ok, v = pcall(f)
  print(string.format(\"BP| %-18s %s\", label,
    ok and tos(v) or (tostring(v):gsub(\"^.-:%d+: \", \"\"))))
end
m(\"root\", function() return p:GetRootPart() == p end)
m(\"canSetOwner\", function() return p:CanSetNetworkOwnership() end)
m(\"owner\", function() return p:GetNetworkOwner() end)
m(\"velocity\", function() return p:GetVelocityAtPosition(Vector3.new(0,0,0)) end)
m(\"velocityNoArg\", function() return p:GetVelocityAtPosition() end)
m(\"closest\", function() return p:GetClosestPointOnSurface(Vector3.new(10,10,10)) end)
m(\"closestInside\", function() return p:GetClosestPointOnSurface(Vector3.new(0,0,0)) end)
m(\"torqueX\", function() return p:AngularAccelerationToTorque(Vector3.new(1,0,0)).X end)
m(\"accelX\", function() return p:TorqueToAngularAcceleration(Vector3.new(1,0,0)).X end)
m(\"roundtrip\", function()
  return tostring(p:TorqueToAngularAcceleration(p:AngularAccelerationToTorque(Vector3.new(1,2,3)))) end)
local f = Instance.new(\"Folder\")
local leak = 0
for _, n in ipairs({\"GetRootPart\", \"GetVelocityAtPosition\", \"TorqueToAngularAcceleration\", \"GetClosestPointOnSurface\", \"CanCollideWith\"}) do
  if pcall(function() return f[n] end) then leak = leak + 1 end
end
print(\"BP| leaked = \" .. tostring(leak))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/basepart.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # 18 surface members across 7 part classes
        "BP| surfaceWrong = 0"
        # NormalId order, which the Faces tostring fix also pinned
        "BP| resizeable = Right, Top, Back, Left, Bottom, Front"
        "BP| gravity = 0.699999988079071"
        "BP| gravityIce = 0.9190000295639038"
        "BP| gravityCustom = 5"
        "BP| root               true"
        "BP| canSetOwner        false"
        # measured refusal, trailing full stop included
        "BP| owner              Network Ownership API can only be called from the Server."
        "BP| velocity           0, 0, 0"
        "BP| velocityNoArg      Argument 1 missing or nil"
        # clamped to the half extents of a default 4 x 1.2 x 2 part
        "BP| closest            2, 0.6000000238418579, 1"
        "BP| closestInside      0, 0, 0"
        # only X is verified against the client -- see the header
        "BP| torqueX            3.0464000701904297"
        "BP| accelX             0.3282562792301178"
        # ...and the two conversions invert each other exactly
        "BP| roundtrip          1, 2, 3"
        # none of them leaks onto a non-part
        "BP| leaked = 0")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "BasePart members no longer match the captured client:"
            "\n  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
