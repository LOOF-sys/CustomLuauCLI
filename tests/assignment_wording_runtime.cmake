# Assigning to a datatype member: THREE different sentences, and Vector3 is the
# odd one out.
#
# Swept across fifteen datatypes against a real Roblox client 2026-08-30 (Studio
# harness, probes FMT1 and ASSIGN1). This host used the Vector3 wording for
# everything, so fourteen of fifteen were wrong.
#
#   Vector3.X = 1        X cannot be assigned to
#   <anything else>.M    M member of <Type> is read-only and cannot be assigned to
#   <anything>.<unknown> <unknown> is not a valid member of <Type>
#   EnumItem.Name = 1    Name is not a valid member of EnumItem
#
# Vector3 keeps the short form because it is a NATIVE VECTOR here rather than a
# boxed value, so it never reaches the shared write path -- which is exactly why
# it must be asserted: it is the one row a "unify the wording" change would break
# while making the other fourteen look right.
#
# Note the asymmetry with READS: the unknown-member WRITE is bare even for
# datatypes whose READ quotes the member name (see missing_member_wording). The
# two reflection paths genuinely disagree on a client.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/assign.lua"
"local function w(label, f, member)
  local built, v = pcall(f)
  if not built then print(label .. \" CTOR-RAISED\") return end
  local ok, e = pcall(function() v[member] = 1 end)
  print(\"AS \" .. label .. \".\" .. member .. \" = \"
    .. (ok and \"NO ERROR\" or (tostring(e):gsub(\"^.*:%d+: \", \"\"))))
end
local function u(label, f)
  local ok, v = pcall(f)
  if not ok then print(label .. \" CTOR-RAISED\") return end
  local o, e = pcall(function() v.NoSuchMemberXYZ = 1 end)
  print(\"UN \" .. label .. \" = \" .. (o and \"NO ERROR\" or (tostring(e):gsub(\"^.*:%d+: \", \"\"))))
end
w(\"Vector3\", function() return Vector3.new(1,2,3) end, \"X\")
w(\"Vector2\", function() return Vector2.new(1,2) end, \"X\")
w(\"Vector3int16\", function() return Vector3int16.new(1,2,3) end, \"X\")
w(\"Color3\", function() return Color3.new(1,0,0) end, \"R\")
w(\"CFrame\", function() return CFrame.new() end, \"Position\")
w(\"UDim\", function() return UDim.new(1,2) end, \"Scale\")
w(\"UDim2\", function() return UDim2.new(1,2,3,4) end, \"X\")
w(\"NumberRange\", function() return NumberRange.new(1,2) end, \"Min\")
w(\"Rect\", function() return Rect.new(Vector2.new(), Vector2.new()) end, \"Min\")
w(\"Ray\", function() return Ray.new(Vector3.new(), Vector3.new()) end, \"Origin\")
w(\"Region3\", function() return Region3.new(Vector3.new(), Vector3.new(1,1,1)) end, \"Size\")
w(\"Axes\", function() return Axes.new(Enum.Axis.X) end, \"X\")
w(\"BrickColor\", function() return BrickColor.new(\"Bright red\") end, \"Name\")
w(\"NSKp\", function() return NumberSequenceKeypoint.new(0,1) end, \"Value\")
w(\"EnumItem\", function() return Enum.Axis.X end, \"Name\")
u(\"UDim\", function() return UDim.new(1,2) end)
u(\"TweenInfo\", function() return TweenInfo.new(1) end)
u(\"PathWaypoint\", function() return PathWaypoint.new(Vector3.new()) end)
u(\"FloatCurveKey\", function() return FloatCurveKey.new(0,1) end)
u(\"Vector3\", function() return Vector3.new(1,2,3) end)
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/assign.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # *** the one datatype that uses the short form -- assert it stays ***
        "AS Vector3.X = X cannot be assigned to"
        # the other fourteen name the member AND the type, and say read-only
        "AS Vector2.X = X member of Vector2 is read-only and cannot be assigned to"
        "AS Vector3int16.X = X member of Vector3int16 is read-only and cannot be assigned to"
        "AS Color3.R = R member of Color3 is read-only and cannot be assigned to"
        "AS CFrame.Position = Position member of CFrame is read-only and cannot be assigned to"
        "AS UDim.Scale = Scale member of UDim is read-only and cannot be assigned to"
        "AS UDim2.X = X member of UDim2 is read-only and cannot be assigned to"
        "AS NumberRange.Min = Min member of NumberRange is read-only and cannot be assigned to"
        "AS Rect.Min = Min member of Rect is read-only and cannot be assigned to"
        "AS Ray.Origin = Origin member of Ray is read-only and cannot be assigned to"
        "AS Region3.Size = Size member of Region3 is read-only and cannot be assigned to"
        "AS Axes.X = X member of Axes is read-only and cannot be assigned to"
        "AS BrickColor.Name = Name member of BrickColor is read-only and cannot be assigned to"
        "AS NSKp.Value = Value member of NumberSequenceKeypoint is read-only and cannot be assigned to"
        # EnumItem is different again
        "AS EnumItem.Name = Name is not a valid member of EnumItem"
        # an UNKNOWN member is refused as "not a valid member", bare -- note this
        # differs from the READ path, which quotes the name for these types
        "UN UDim = NoSuchMemberXYZ is not a valid member of UDim"
        "UN TweenInfo = NoSuchMemberXYZ is not a valid member of TweenInfo"
        "UN PathWaypoint = NoSuchMemberXYZ is not a valid member of PathWaypoint"
        "UN FloatCurveKey = NoSuchMemberXYZ is not a valid member of FloatCurveKey"
        # ...except Vector3, which keeps its own wording here too
        "UN Vector3 = NoSuchMemberXYZ cannot be assigned to")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "assignment wording no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
