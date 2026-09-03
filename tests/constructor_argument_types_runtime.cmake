# The whole captured constructor-argument matrix, in one place.
#
# Captured from a real Roblox client 2026-08-30 through the Studio harness
# (probe CTOR1) by running THIS EXACT SCRIPT there and diffing. Two of the
# seventeen rows diverged and were fixed; the other fifteen already matched and
# are pinned here so they cannot quietly stop matching.
#
# The two that were wrong:
#
#   Rect.new(Vector3, Vector3)
#       was: invalid argument #1 to 'new' (number expected, got Vector3)
#       is:  invalid argument #1 to 'new' (Vector2 expected, got Vector3)
#     A Vector3 is a native vector here rather than a ValueBox, so it missed the
#     Vector2 branch and fell through to the numeric overload, naming a type the
#     caller never mentioned.
#
#   ColorSequenceKeypoint.new(0, Vector3)
#       was: invalid argument #2 to 'new' (Color3 expected, got Vector3)
#       is:  could not parse arg #2 to ColorSequenceKeypoint.new(), Color3 expected.
#     A FOURTH error wording -- "arg" not "argument", type spelled out, trailing
#     full stop. NumberSequenceKeypoint shares the same constructor and uses the
#     GENERIC form, which is why both are asserted below: the wording is
#     per-datatype even inside one code path.
#
# The typeof() assertions matter as much as the messages. `Region3int16` used to
# return Vector3 members that tostring renders identically to Vector3int16 --
# only typeof separates them.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/ctor.lua"
"local out = {}
local function say(s) out[#out + 1] = \"CT| \" .. s end
local function shot(label, f, members)
    local ok, v = pcall(f)
    if not ok then
        say(label .. \" = RAISED \" .. (tostring(v):gsub(\"^.*:%d+: \", \"\")))
        return
    end
    local parts = {}
    for _, m in ipairs(members or {}) do
        local o, r = pcall(function() return v[m] end)
        parts[#parts + 1] = m .. \"(\" .. (o and typeof(r) or \"RAISES\") .. \")\"
    end
    say(label .. \" = ok typeof=\" .. typeof(v)
        .. (next(parts) and (\"  \" .. table.concat(parts, \" \")) or \"\"))
end
local V3, V2 = Vector3.new(1,2,3), Vector2.new(1,2)
local V3i = Vector3int16.new(1,2,3)
local C3 = Color3.new(1,0,0)
shot(\"Region3(V3,V3)\", function() return Region3.new(V3, V3) end, {\"CFrame\",\"Size\"})
shot(\"Region3int16(V3i,V3i)\", function() return Region3int16.new(V3i, V3i) end, {\"Min\",\"Max\"})
shot(\"Ray(V3,V3)\", function() return Ray.new(V3, V3) end, {\"Origin\",\"Direction\"})
shot(\"NumberRange(1,2)\", function() return NumberRange.new(1, 2) end, {\"Min\",\"Max\"})
shot(\"Rect(V2,V2)\", function() return Rect.new(V2, V2) end, {\"Min\",\"Max\"})
shot(\"NSKp(0,1)\", function() return NumberSequenceKeypoint.new(0, 1) end, {\"Time\",\"Value\"})
shot(\"CSKp(0,C3)\", function() return ColorSequenceKeypoint.new(0, C3) end, {\"Time\",\"Value\"})
shot(\"PhysProps(1)\", function() return PhysicalProperties.new(1) end, {\"Density\"})
shot(\"Region3(V3i,V3i)\", function() return Region3.new(V3i, V3i) end, {\"Size\"})
shot(\"Region3int16(V3,V3)\", function() return Region3int16.new(V3, V3) end, {\"Min\"})
shot(\"Ray(V2,V2)\", function() return Ray.new(V2, V2) end, {\"Origin\"})
shot(\"Rect(V3,V3)\", function() return Rect.new(V3, V3) end, {\"Min\"})
shot(\"CSKp(0,V3)\", function() return ColorSequenceKeypoint.new(0, V3) end, {\"Value\"})
shot(\"NSKp(0,C3)\", function() return NumberSequenceKeypoint.new(0, C3) end, {\"Value\"})
shot(\"NumberRange(V3)\", function() return NumberRange.new(V3) end, {\"Min\"})
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/ctor.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # --- correct argument types, with the member TYPES they produce ---
        "Region3(V3,V3) = ok typeof=Region3  CFrame(CFrame) Size(Vector3)"
        "Region3int16(V3i,V3i) = ok typeof=Region3int16  Min(Vector3int16) Max(Vector3int16)"
        "Ray(V3,V3) = ok typeof=Ray  Origin(Vector3) Direction(Vector3)"
        "NumberRange(1,2) = ok typeof=NumberRange  Min(number) Max(number)"
        "Rect(V2,V2) = ok typeof=Rect  Min(Vector2) Max(Vector2)"
        "NSKp(0,1) = ok typeof=NumberSequenceKeypoint  Time(number) Value(number)"
        "CSKp(0,C3) = ok typeof=ColorSequenceKeypoint  Time(number) Value(Color3)"
        "PhysProps(1) = ok typeof=PhysicalProperties  Density(number)"
        # --- wrong argument types must be REFUSED, naming the right type ---
        "Region3(V3i,V3i) = RAISED invalid argument #1 to 'new' (Vector3 expected, got Vector3int16)"
        "Region3int16(V3,V3) = RAISED invalid argument #1 to 'new' (Vector3int16 expected, got Vector3)"
        "Ray(V2,V2) = RAISED invalid argument #1 to 'new' (Vector3 expected, got Vector2)"
        # *** was "number expected" -- named a type the caller never mentioned ***
        "Rect(V3,V3) = RAISED invalid argument #1 to 'new' (Vector2 expected, got Vector3)"
        # *** the fourth wording: "arg", spelled-out type, trailing full stop ***
        "CSKp(0,V3) = RAISED could not parse arg #2 to ColorSequenceKeypoint.new(), Color3 expected."
        # ...while its constructor-sharing sibling uses the GENERIC form
        "NSKp(0,C3) = RAISED invalid argument #2 to 'new' (number expected, got Color3)"
        "NumberRange(V3) = RAISED invalid argument #1 to 'new' (number expected, got Vector3)")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "constructor argument handling no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
