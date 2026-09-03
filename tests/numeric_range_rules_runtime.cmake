# Which datatypes CLAMP their arguments, and which do not.
#
# Captured from a real Roblox client 2026-08-30 (Studio harness, probe CLAMP1)
# after PhysicalProperties turned out to clamp silently. The sweep's value is
# mostly NEGATIVE -- almost nothing else clamps -- and two of the three
# divergences were this host clamping where a client does NOT:
#
#     Color3.fromRGB(300, -5, 0)
#       was: 1, 0, 0                     (clamped to [0,1])
#       is:  1.17647, -0.0196078, 0      (divided by 255 and left alone)
#
#     NumberRange.new(5, 1)
#       was: accepted, Min > Max
#       is:  raises "NumberRange: invalid range"
#
# The Color3 one mattered beyond the value: Color3.new is unclamped here, so
# clamping fromRGB made the two constructors disagree about the same channel.
#
# The NEGATIVE rows are the point of this test. Anyone who sees an out-of-range
# value reach a datatype will be tempted to "fix" it by clamping; these assert
# that a client does not, so that instinct fails loudly rather than silently
# changing every colour and keypoint in the emulator.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/ranges.lua"
"local function tos(v) local ok,s = pcall(tostring,v) return ok and s or \"<raised>\" end
local function e(label, f)
  local ok, r = pcall(f)
  print(\"CL \" .. label .. \" = \" .. (ok and tos(r) or (\"RAISED \" .. (tostring(r):gsub(\"^.*:%d+: \", \"\")))))
end
e(\"color3\", function() return Color3.new(2, -1, 0.5) end)
e(\"fromrgb\", function() return Color3.fromRGB(300, -5, 0) end)
e(\"nskp\", function() return NumberSequenceKeypoint.new(2, 1) end)
e(\"nseq\", function() return NumberSequence.new(5) end)
e(\"range-bad\", function() return NumberRange.new(5, 1) end)
e(\"range-ok\", function() return NumberRange.new(1, 5) end)
e(\"range-equal\", function() return NumberRange.new(3, 3) end)
e(\"udim\", function() return UDim.new(2, 5) end)
local p = Instance.new(\"Part\")
p.Parent = workspace
e(\"transparency\", function() p.Transparency = 5 return p.Transparency end)
e(\"reflectance\", function() p.Reflectance = 5 return p.Reflectance end)
p:Destroy()
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/ranges.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # *** NOT clamped -- these are the rows that stop a well-meaning "fix" ***
        "CL color3 = 2, -1, 0.5"
        "CL fromrgb = 1.17647, -0.0196078, 0"
        "CL nskp = 2 1 0 "
        "CL nseq = 0 5 0 1 5 0 "
        "CL udim = 2, 5"
        "CL transparency = 5"
        "CL reflectance = 5"
        # ...but an inverted NumberRange IS refused
        "CL range-bad = RAISED NumberRange: invalid range"
        "CL range-ok = 1 5 "
        # equal bounds are a valid range, not an inverted one
        "CL range-equal = 3 3 ")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "numeric range handling no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()

# ---------------------------------------------------------------------------
# Color3.fromHSV, in range. All eleven rows measured 2026-08-30 (probe HSV1) and
# all eleven already matched -- pinned because the sector boundaries and the
# saturation mix are exactly the kind of arithmetic a refactor gets subtly wrong,
# and (0.25, 0.5, 0.75) -> 0.5625, 0.75, 0.375 would catch that.
#
# OUT OF RANGE IS A KNOWN, UNIMPLEMENTED DIVERGENCE and is deliberately NOT
# asserted. A client answers a degenerate unclamped result:
#
#     fromHSV(2,   -1, 0.5)  ->  0.5, 1, 4
#     fromHSV(1.5,  1, 1)    ->  1, 0, -3
#     fromHSV(2,    1, 1)    ->  1, 0, -6
#     fromHSV(-0.5, 1, 1)    ->  0, 0, 0
#
# The blue channel fits an unclamped 2 - |6h - 4| (-3 at h=1.5, -6 at h=2), but
# red and green ARE clamped in the same call, and h=-0.5 fits neither reading.
# Eight points were not enough to separate those, and a wrong formula here would
# be worse than a known gap. Capture is in studio-harness/HSV1.txt.
file(WRITE "${WORK_DIR}/hsv.lua"
"local function shot(label, h, s, v)
  print(\"HS \" .. label .. \" = \" .. tostring(Color3.fromHSV(h, s, v)))
end
shot(\"red\", 0, 1, 1)
shot(\"yellow\", 1/6, 1, 1)
shot(\"green\", 2/6, 1, 1)
shot(\"cyan\", 3/6, 1, 1)
shot(\"blue\", 4/6, 1, 1)
shot(\"magenta\", 5/6, 1, 1)
shot(\"wrap\", 1, 1, 1)
shot(\"grey\", 0, 0, 0.5)
shot(\"halfsat\", 0, 0.5, 0.5)
shot(\"mixed\", 0.25, 0.5, 0.75)
")
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/hsv.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE h_out ERROR_VARIABLE h_err RESULT_VARIABLE h_res)
if(NOT h_res EQUAL 0)
    message(FATAL_ERROR "hsv run failed (${h_res}):\n${h_out}${h_err}")
endif()
set(h_all "${h_out}${h_err}")
foreach(expected
        "HS red = 1, 0, 0"
        "HS yellow = 1, 1, 0"
        "HS green = 0, 1, 0"
        "HS cyan = 0, 1, 1"
        "HS blue = 0, 0, 1"
        "HS magenta = 1, 0, 1"
        "HS wrap = 1, 0, 0"
        "HS grey = 0.5, 0.5, 0.5"
        "HS halfsat = 0.5, 0.25, 0.25"
        "HS mixed = 0.5625, 0.75, 0.375")
    string(FIND "${h_all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "Color3.fromHSV no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${h_all}")
    endif()
endforeach()
