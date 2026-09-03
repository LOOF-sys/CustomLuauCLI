# tostring for the datatypes: FOUR formatters, none derivable from the others.
#
# Captured from a real Roblox client 2026-08-30 (Studio harness, probe FMT1).
# Twelve of twenty-six rows were wrong here. The values chosen (0.1 and 1/3) are
# not representable in binary and differ between float32 and double, so they
# expose both the storage width and the print width; round numbers hide both.
#
#   Vector3 (bare)                     Luau NUMBER formatting  0.10000000149011612
#   Vector2, UDim, UDim2, CFrame,      %.9g                    0.100000001
#     Rect, Ray, Region3, PathWaypoint,
#     FloatCurveKey
#   Color3, NumberRange, TweenInfo,    %g, six digits          0.1
#     NumberSequence, ColorSequence,
#     and the two keypoints
#
# Two refinements that are easy to get wrong and are asserted here:
#
#   * A Vector3 EMBEDDED in another datatype prints at %.9g, not at the wider
#     bare-Vector3 width. Ray, Region3 and PathWaypoint all showed full width
#     because they reused the bare formatter.
#   * FloatCurveKey stores float32 like its siblings. It kept the double, so it
#     printed 0.1 / 0.333333333 instead of 0.100000001 / 0.333333343 -- a
#     STORAGE bug that looked like a formatting one.
#
# Region3int16, PathWaypoint and DateTime had no tostring branch at all and
# printed their type name.
#
# NOT ASSERTED: PhysicalProperties. A client answers "default" for
# PhysicalProperties.new(0.1) because a single number is not a valid overload --
# it returns an all-zero object, and new() raises a four-overload usage message.
# The client tostring also carries a SIXTH component (acoustic absorption) this
# host does not model. That is implementation work, not formatting, and the
# capture is in studio-harness/PHYSPROP1.txt.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/fmt.lua"
"local function fmt(label, f)
  local ok, v = pcall(f)
  print(\"TS \" .. label .. \" = \" .. (ok and tostring(v) or \"CTOR-RAISED\"))
end
fmt(\"Vector3\", function() return Vector3.new(0.1, 1/3, -2.5) end)
fmt(\"Vector2\", function() return Vector2.new(0.1, 1/3) end)
fmt(\"Color3\", function() return Color3.new(0.1, 1/3, 1) end)
fmt(\"UDim\", function() return UDim.new(0.1, 5) end)
fmt(\"UDim2\", function() return UDim2.new(0.1, 5, 1/3, -7) end)
fmt(\"NumberRange\", function() return NumberRange.new(0.1, 1/3) end)
fmt(\"Rect\", function() return Rect.new(Vector2.new(0.1, 1/3), Vector2.new(1, 2)) end)
fmt(\"Ray\", function() return Ray.new(Vector3.new(0.1, 0, 0), Vector3.new(0, 1/3, 0)) end)
fmt(\"Region3\", function() return Region3.new(Vector3.new(0,0,0), Vector3.new(0.1,1,1)) end)
fmt(\"Region3int16\", function() return Region3int16.new(Vector3int16.new(0,0,0), Vector3int16.new(1,2,3)) end)
fmt(\"TweenInfo\", function() return TweenInfo.new(0.1) end)
fmt(\"NumberSequence\", function() return NumberSequence.new(0.1, 1/3) end)
fmt(\"ColorSequence\", function() return ColorSequence.new(Color3.new(0.1, 0, 0)) end)
fmt(\"NSKp\", function() return NumberSequenceKeypoint.new(0.1, 1/3) end)
fmt(\"CSKp\", function() return ColorSequenceKeypoint.new(0.1, Color3.new(1, 0, 0)) end)
fmt(\"PathWaypoint\", function() return PathWaypoint.new(Vector3.new(0.1,0,0)) end)
fmt(\"FloatCurveKey\", function() return FloatCurveKey.new(0.1, 1/3) end)
fmt(\"DateTime\", function() return DateTime.fromUnixTimestamp(0) end)
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/fmt.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # a BARE Vector3: Luau number formatting, wider than %.9g
        "TS Vector3 = 0.10000000149011612, 0.3333333432674408, -2.5"
        # %.9g group
        "TS Vector2 = 0.100000001, 0.333333343"
        "TS UDim = 0.100000001, 5"
        "TS UDim2 = {0.100000001, 5}, {0.333333343, -7}"
        "TS Rect = 0.100000001, 0.333333343, 1, 2"
        # ...including EMBEDDED vectors, which used to print at the bare width
        "TS Ray = {0.100000001, 0, 0}, {0, 0.333333343, 0}"
        "TS Region3 = 0.0500000007, 0.5, 0.5, 1, 0, 0, 0, 1, 0, 0, 0, 1; 0.100000001, 1, 1"
        "TS PathWaypoint = {0.100000001, 0, 0}, Walk, "
        # float32 STORAGE, printed at %.9g -- this one kept the double
        "TS FloatCurveKey = {Cubic, 0.100000001, 0.333333343, nil, nil}"
        # %g six-digit group
        "TS Color3 = 0.1, 0.333333, 1"
        "TS NumberRange = 0.1 0.333333 "
        "TS TweenInfo = Time:0.1 DelayTime:0 RepeatCount:0 Reverses:False EasingDirection:Out EasingStyle:Quad"
        "TS NumberSequence = 0 0.1 0 1 0.333333 0 "
        "TS ColorSequence = 0 0.1 0 0 0 1 0.1 0 0 0 "
        "TS NSKp = 0.1 0.333333 0 "
        "TS CSKp = 0.1 1 0 0 0 "
        # these three had no tostring at all and printed their type name
        "TS Region3int16 = 0, 0, 0; 1, 2, 3"
        "TS DateTime = 0")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "tostring no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
