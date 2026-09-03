# The missing-member message is QUOTED for some datatypes and BARE for others,
# and the split is not structural.
#
# Swept across the whole datatype set against a real Roblox client 2026-08-30
# (Studio harness, probe MISS1). EIGHTEEN of twenty-eight were wrong here: this
# host used the bare form for everything except three types measured earlier.
#
# The split follows nothing visible from this side. `Ray` and `Region3` are
# records in this host and answer BARE, while `TweenInfo` beside them answers
# QUOTED; `UDim` quotes and `UDim2` does not. Two reflection paths inside a
# client, so the only correct model is a LIST OF EXCEPTIONS -- which is why this
# test pins every row rather than asserting a rule. A rule here would be a guess,
# and anyone who later "simplifies" the list needs this to fail loudly.
#
# Every expectation below is the client's literal answer.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/miss.lua" "local out = {}
local function say(s) out[#out + 1] = \"MS| \" .. s end
local function miss(label, f)
  local built, v = pcall(f)
  if not built then say(label .. \" = CTOR-RAISED\") return end
  local ok, e = pcall(function() return v.NoSuchMemberXYZ end)
  if ok then say(label .. \" = NO ERROR\") else
    say(label .. \" = \" .. (tostring(e):gsub(\"^.*:%d+: \", \"\"))) end
end
miss(\"Vector3\", function() return Vector3.new(1, 2, 3) end)
miss(\"Vector2\", function() return Vector2.new(1, 2) end)
miss(\"Vector3int16\", function() return Vector3int16.new(1, 2, 3) end)
miss(\"Vector2int16\", function() return Vector2int16.new(1, 2) end)
miss(\"Color3\", function() return Color3.new(1, 0, 0) end)
miss(\"UDim\", function() return UDim.new(1, 2) end)
miss(\"UDim2\", function() return UDim2.new(1, 2, 3, 4) end)
miss(\"CFrame\", function() return CFrame.new() end)
miss(\"NumberRange\", function() return NumberRange.new(1, 2) end)
miss(\"Rect\", function() return Rect.new(Vector2.new(), Vector2.new()) end)
miss(\"Ray\", function() return Ray.new(Vector3.new(), Vector3.new()) end)
miss(\"Region3\", function() return Region3.new(Vector3.new(), Vector3.new(1,1,1)) end)
miss(\"Region3int16\", function() return Region3int16.new(Vector3int16.new(), Vector3int16.new()) end)
miss(\"TweenInfo\", function() return TweenInfo.new(1) end)
miss(\"NumberSequence\", function() return NumberSequence.new(0, 1) end)
miss(\"ColorSequence\", function() return ColorSequence.new(Color3.new()) end)
miss(\"NumberSequenceKeypoint\", function() return NumberSequenceKeypoint.new(0, 1) end)
miss(\"ColorSequenceKeypoint\", function() return ColorSequenceKeypoint.new(0, Color3.new()) end)
miss(\"PhysicalProperties\", function() return PhysicalProperties.new(1) end)
miss(\"Axes\", function() return Axes.new(Enum.Axis.X) end)
miss(\"Faces\", function() return Faces.new(Enum.NormalId.Top) end)
miss(\"DateTime\", function() return DateTime.now() end)
miss(\"PathWaypoint\", function() return PathWaypoint.new(Vector3.new()) end)
miss(\"BrickColor\", function() return BrickColor.new(\"Bright red\") end)
miss(\"Font\", function() return Font.new(\"rbxasset://x\") end)
miss(\"FloatCurveKey\", function() return FloatCurveKey.new(0, 1) end)
miss(\"EnumItem\", function() return Enum.Axis.X end)
miss(\"Enum\", function() return Enum.Axis end)
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/miss.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        "MS| Vector3 = NoSuchMemberXYZ is not a valid member of Vector3"
        "MS| Vector2 = NoSuchMemberXYZ is not a valid member of Vector2"
        "MS| Vector3int16 = 'NoSuchMemberXYZ' is not a valid member of Vector3int16"
        "MS| Vector2int16 = 'NoSuchMemberXYZ' is not a valid member of Vector2int16"
        "MS| Color3 = NoSuchMemberXYZ is not a valid member of Color3"
        "MS| UDim = 'NoSuchMemberXYZ' is not a valid member of UDim"
        "MS| UDim2 = NoSuchMemberXYZ is not a valid member of UDim2"
        "MS| CFrame = NoSuchMemberXYZ is not a valid member of CFrame"
        "MS| NumberRange = 'NoSuchMemberXYZ' is not a valid member of NumberRange"
        "MS| Rect = 'NoSuchMemberXYZ' is not a valid member of Rect"
        "MS| Ray = NoSuchMemberXYZ is not a valid member of Ray"
        "MS| Region3 = NoSuchMemberXYZ is not a valid member of Region3"
        "MS| Region3int16 = 'NoSuchMemberXYZ' is not a valid member of Region3int16"
        "MS| TweenInfo = 'NoSuchMemberXYZ' is not a valid member of TweenInfo"
        "MS| NumberSequence = 'NoSuchMemberXYZ' is not a valid member of NumberSequence"
        "MS| ColorSequence = 'NoSuchMemberXYZ' is not a valid member of ColorSequence"
        "MS| NumberSequenceKeypoint = 'NoSuchMemberXYZ' is not a valid member of NumberSequenceKeypoint"
        "MS| ColorSequenceKeypoint = 'NoSuchMemberXYZ' is not a valid member of ColorSequenceKeypoint"
        "MS| PhysicalProperties = 'NoSuchMemberXYZ' is not a valid member of PhysicalProperties"
        "MS| Axes = 'NoSuchMemberXYZ' is not a valid member of Axes"
        "MS| Faces = 'NoSuchMemberXYZ' is not a valid member of Faces"
        "MS| DateTime = NoSuchMemberXYZ is not a valid member of DateTime"
        "MS| PathWaypoint = 'NoSuchMemberXYZ' is not a valid member of PathWaypoint"
        "MS| BrickColor = 'NoSuchMemberXYZ' is not a valid member of BrickColor"
        "MS| Font = 'NoSuchMemberXYZ' is not a valid member of Font"
        "MS| FloatCurveKey = 'NoSuchMemberXYZ' is not a valid member of FloatCurveKey"
        "MS| EnumItem = NoSuchMemberXYZ is not a valid member of \"Enum.Axis.X\""
        "MS| Enum = NoSuchMemberXYZ is not a valid member of \"Enum.Axis\"")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "missing-member wording no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
