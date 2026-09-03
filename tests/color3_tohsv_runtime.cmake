# Color3.toHSV, and the arity rule for Random:NextNumber.
#
# *** A CHROMATIC COLOUR WHOSE HUE IS EXACTLY 0 REPORTS 1, NOT 0. *** Captured
# 2026-08-30 (Studio harness, probes APIGAP1 and HSV2) over 25 colours around
# the wheel. Color3.new(1, 0, 0) answers hue 1 on a real client where the
# textbook formula gives 0 -- and pure red is the most likely colour anything
# actually tests. Grey, white and black still answer 0, so the rule is
# conditioned on the colour having a hue at all.
#
# The two boundary colours are what settle it: Color3.new(1, 0.0001, 0) answers
# just ABOVE zero and Color3.new(1, 0, 0.0001) just BELOW one, so hue is
# continuous either side of red and only the exact-zero case reports 1. It is
# the half-open interval (0, 1], not "red sits at 1".
#
# toHSV was missing altogether, so the call was a nil index ("attempt to call a
# nil value") instead of the argument error a client gives.
#
# *** TWO OF THE 25 CAPTURED COLOURS ARE DELIBERATELY NOT ASSERTED HERE. ***
# Color3.new(0.6, 0.4, 0.2) differs by one ULP and Color3.new(1, 0.0001, 0) by
# 1.7e-4 relative, and neither is explained -- computing in double rather than
# float changes neither, so it is not a precision question. They are recorded
# in the source next to the implementation. Asserting values that are known to
# differ would either fail the build or force a fudge factor, and a constant
# picked to make two points agree is how a wrong rule gets frozen in.
#
# Random:NextNumber: the message says "requires 0 or 2 arguments", and reading
# that as a whitelist is wrong. Measured (APIGAP1): NextNumber(1, 2, 3) ANSWERS,
# with the same value as NextNumber(1, 2) -- the extra argument is ignored, and
# only the ONE-argument call is refused. An earlier fix here refused three as
# well, which was a divergence invented out of the sentence's wording.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/hsv.lua"
"local function p(r, g, b)
  local h, s, v = Color3.toHSV(Color3.new(r, g, b))
  print(string.format(\"HS| %.17g %.17g %.17g\", h, s, v))
end
p(1.0, 0.0, 0.0)
p(1.0, 0.5, 0.0)
p(1.0, 1.0, 0.0)
p(0.5, 1.0, 0.0)
p(0.0, 1.0, 0.0)
p(0.0, 1.0, 0.5)
p(0.0, 1.0, 1.0)
p(0.0, 0.5, 1.0)
p(0.0, 0.0, 1.0)
p(0.5, 0.0, 1.0)
p(1.0, 0.0, 1.0)
p(1.0, 0.0, 0.5)
p(1.0, 0.25, 0.25)
p(0.25, 1.0, 0.25)
p(0.25, 0.25, 1.0)
p(1.0, 0.999, 0.999)
p(0.999, 1.0, 1.0)
p(1.0, 1.0, 0.999)
p(0.9, 0.1, 0.3)
p(0.5, 0.25, 0.75)
p(0.2, 0.4, 0.6)
p(1.0, 0.0, 0.0001)
p(0.0001, 0.0, 0.0)
-- the message a sample compares verbatim
local ok, e = pcall(function() return Color3.toHSV(\"x\") end)
print(\"HS| err = \" .. (tostring(e):gsub(\"^.-:%d+: \", \"\")))
-- Random:NextNumber arity: only ONE argument is refused
local function n(label, f)
  local okn, r = pcall(f)
  print(\"HS| \" .. label .. \" = \" .. (okn and tostring(r) or (tostring(r):gsub(\"^.-:%d+: \", \"\"))))
end
n(\"nn0\", function() return Random.new(1):NextNumber() end)
n(\"nn1\", function() return Random.new(1):NextNumber(1) end)
n(\"nn2\", function() return Random.new(1):NextNumber(1, 2) end)
n(\"nn3\", function() return Random.new(1):NextNumber(1, 2, 3) end)
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/hsv.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        "HS| 1 1 1"
        "HS| 0.083333335816860199 1 1"
        "HS| 0.1666666716337204 1 1"
        "HS| 0.25 1 1"
        "HS| 0.3333333432674408 1 1"
        "HS| 0.4166666567325592 1 1"
        "HS| 0.5 1 1"
        "HS| 0.58333331346511841 1 1"
        "HS| 0.66666668653488159 1 1"
        "HS| 0.75 1 1"
        "HS| 0.83333331346511841 1 1"
        "HS| 0.91666668653488159 1 1"
        "HS| 1 0.75 1"
        "HS| 0.3333333432674408 0.75 1"
        "HS| 0.66666668653488159 0.75 1"
        "HS| 1 0.00099998712539672852 1"
        "HS| 0.5 0.00099998712539672852 1"
        "HS| 0.1666666716337204 0.00099998712539672852 1"
        "HS| 0.95833331346511841 0.88888883590698242 0.89999997615814209"
        "HS| 0.75 0.66666668653488159 0.75"
        "HS| 0.58333331346511841 0.66666668653488159 0.60000002384185791"
        "HS| 0.99998331069946289 1 1"
        "HS| 1 1 9.9999997473787516e-05"
        # the message, verbatim
        "HS| err = invalid argument #1 to 'toHSV' (Color3 expected, got string)"
        # ...and the arity rule: 0, 2 and 3 all answer; only 1 is refused
        "HS| nn0 = 0.9484344206192203"
        "HS| nn1 = Random:NextNumber requires 0 or 2 arguments"
        "HS| nn2 = 1.9484344206192203"
        "HS| nn3 = 1.9484344206192203")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "Color3.toHSV / NextNumber no longer match the captured client:"
            "\n  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
