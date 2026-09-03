# An EXPLICIT nil argument is not the same as an ABSENT one, and what it means
# is decided PER CONSTRUCTOR.
#
# Captured from a real Roblox client 2026-09-01 through the Studio harness
# (probes FINGER2B, NILVAL1, NILVAL2) by running the same calls there and
# diffing. Every argc==0 row already matched; all eight divergences were on a
# call that PASSES nil. The three behaviours a nil can have here are:
#
#   absent    NumberSequence / ColorSequence keep the bespoke sentence they
#             give a no-argument call.
#   refused   TweenInfo and DockWidgetPluginGuiInfo raise -- while the SAME
#             constructor with the argument genuinely absent succeeds. Both
#             also keep blaming the FIRST argument at two and three arguments
#             rather than moving on to the second.
#   accepted  PhysicalProperties, FloatCurveKey and RotationCurveKey build an
#             object, reading the nil as 0.
#
# BrickColor does all three depending on COUNT: one nil is refused (naming
# Color3, the overload it lands on), two or three nils give the no-argument
# default "Really black".
#
# *** DO NOT COLLAPSE THIS INTO A RULE. *** "Treat trailing nils as absent"
# fits NumberSequence and ColorSequence and gets the other six wrong. The
# earlier bug was the mirror image: a single `count == 0` gate that was right
# for zero arguments and wrong for every nil.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/nilargs.lua"
"local out = {}
local function say(s) out[#out + 1] = \"NA| \" .. s end
local function g(x)
    if type(x) == \"number\" then return string.format(\"%.17g\", x) end
    return tostring(x)
end
-- pcall(fn, ...) is called DIRECTLY: routing it through a wrapper closure
-- would prepend \"chunk:line:\" and the message would stop being comparable.
local function shot(label, fn, n, ...)
    local ok, v = pcall(fn, ...)
    if not ok then
        say(label .. \" = RAISED \" .. tostring(v))
    else
        say(label .. \" = ok typeof=\" .. typeof(v))
    end
end
local function fields(label, v, names)
    local parts = {}
    for _, f in ipairs(names) do
        local ok, got = pcall(function() return v[f] end)
        parts[#parts + 1] = f .. \"=\" .. (ok and g(got) or \"ERR\")
    end
    say(label .. \" \" .. table.concat(parts, \" \"))
end

shot(\"NumberSequence()\", NumberSequence.new, 0)
shot(\"NumberSequence(nil)\", NumberSequence.new, 1, nil)
shot(\"NumberSequence(nil,nil)\", NumberSequence.new, 2, nil, nil)
shot(\"ColorSequence()\", ColorSequence.new, 0)
shot(\"ColorSequence(nil)\", ColorSequence.new, 1, nil)
shot(\"ColorSequence(nil,nil)\", ColorSequence.new, 2, nil, nil)

shot(\"TweenInfo()\", TweenInfo.new, 0)
shot(\"TweenInfo(nil)\", TweenInfo.new, 1, nil)
shot(\"TweenInfo(nil,nil)\", TweenInfo.new, 2, nil, nil)
shot(\"Dock()\", DockWidgetPluginGuiInfo.new, 0)
shot(\"Dock(nil)\", DockWidgetPluginGuiInfo.new, 1, nil)
shot(\"Dock(nil,nil)\", DockWidgetPluginGuiInfo.new, 2, nil, nil)

shot(\"BrickColor()\", BrickColor.new, 0)
shot(\"BrickColor(nil)\", BrickColor.new, 1, nil)
shot(\"BrickColor(nil,nil)\", BrickColor.new, 2, nil, nil)
shot(\"BrickColor(nil,nil,nil)\", BrickColor.new, 3, nil, nil, nil)
fields(\"BrickColorNilNil\", BrickColor.new(nil, nil), {\"Name\", \"Number\"})

shot(\"PhysProps()\", PhysicalProperties.new, 0)
shot(\"PhysProps(nil)\", PhysicalProperties.new, 1, nil)
shot(\"PhysProps(nil,nil)\", PhysicalProperties.new, 2, nil, nil)
shot(\"PhysProps(nil,nil,nil)\", PhysicalProperties.new, 3, nil, nil, nil)
fields(\"PhysPropsNil\", PhysicalProperties.new(nil),
    {\"Density\", \"Friction\", \"Elasticity\", \"FrictionWeight\", \"ElasticityWeight\"})
fields(\"PhysPropsNil3\", PhysicalProperties.new(nil, nil, nil),
    {\"Density\", \"Friction\", \"Elasticity\", \"FrictionWeight\", \"ElasticityWeight\"})
fields(\"PhysPropsNil11\", PhysicalProperties.new(nil, 1, 1),
    {\"Density\", \"Friction\", \"Elasticity\"})

shot(\"FloatCurveKey(nil)\", FloatCurveKey.new, 1, nil)
shot(\"FloatCurveKey(nil,nil)\", FloatCurveKey.new, 2, nil, nil)
shot(\"RotationCurveKey(nil,nil)\", RotationCurveKey.new, 2, nil, nil)
fields(\"FCKNilNil\", FloatCurveKey.new(nil, nil),
    {\"Time\", \"Value\", \"Interpolation\", \"LeftTangent\", \"RightTangent\"})
fields(\"FCKNil7\", FloatCurveKey.new(nil, 7), {\"Time\", \"Value\"})
fields(\"FCK3Nil\", FloatCurveKey.new(3, nil), {\"Time\", \"Value\"})
fields(\"RCKNilNil\", RotationCurveKey.new(nil, nil),
    {\"Time\", \"Interpolation\", \"LeftTangent\", \"RightTangent\"})

-- Font is the control: it agreed with a client at every arity already, so it
-- must NOT be swept along by the nil handling beside it.
shot(\"Font()\", Font.new, 0)
shot(\"Font(nil)\", Font.new, 1, nil)
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/nilargs.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()

set(all "${out}${err}")

# A floor on how much actually ran: if the script died early the FIND loop below
# would pass vacuously on an empty expectation list, so count the rows first.
string(REGEX MATCHALL "NA\\| " rows "${all}")
list(LENGTH rows row_count)
if(row_count LESS 30)
    message(FATAL_ERROR
        "only ${row_count} probe rows came back, expected at least 30 -- the "
        "script died early and the assertions below would pass vacuously:\n${all}")
endif()

foreach(expected
        # --- nil behaves as ABSENT: the bespoke sentence survives ---
        "NumberSequence() = RAISED NumberSequence.new(): table of NumberSequenceKeypoints expected."
        "NumberSequence(nil) = RAISED NumberSequence.new(): table of NumberSequenceKeypoints expected."
        "NumberSequence(nil,nil) = RAISED NumberSequence.new(): table of NumberSequenceKeypoints expected."
        "ColorSequence() = RAISED ColorSequence.new(): table expected."
        "ColorSequence(nil) = RAISED ColorSequence.new(): table expected."
        "ColorSequence(nil,nil) = RAISED ColorSequence.new(): table expected."
        # --- nil is REFUSED, while absent succeeds; the FIRST argument stays blamed ---
        "TweenInfo() = ok typeof=TweenInfo"
        "TweenInfo(nil) = RAISED TweenInfo.new first argument expects a number for time."
        "TweenInfo(nil,nil) = RAISED TweenInfo.new first argument expects a number for time."
        "Dock() = ok typeof=DockWidgetPluginGuiInfo"
        "Dock(nil) = RAISED DockWidgetPluginGuiInfo.new first argument expects InitialDockState input"
        "Dock(nil,nil) = RAISED DockWidgetPluginGuiInfo.new first argument expects InitialDockState input"
        # --- BrickColor: one nil refused naming Color3, two or three defaulted ---
        "BrickColor() = ok typeof=BrickColor"
        "BrickColor(nil) = RAISED invalid argument #1 to 'new' (Color3 expected, got nil)"
        "BrickColor(nil,nil) = ok typeof=BrickColor"
        "BrickColor(nil,nil,nil) = ok typeof=BrickColor"
        "BrickColorNilNil Name=Really black Number=1003"
        # --- nil ACCEPTED, read as 0 ---
        "PhysProps(nil) = ok typeof=PhysicalProperties"
        "PhysProps(nil,nil,nil) = ok typeof=PhysicalProperties"
        # a lone nil is the all-zero "default" object, like a lone number
        "PhysPropsNil Density=0 Friction=0 Elasticity=0 FrictionWeight=0 ElasticityWeight=0"
        # three PROVIDED nils read 0 (density then floored); the ABSENT slots keep 1
        "PhysPropsNil3 Density=9.9999997473787516e-05 Friction=0 Elasticity=0 FrictionWeight=1 ElasticityWeight=1"
        "PhysPropsNil11 Density=9.9999997473787516e-05 Friction=1 Elasticity=1"
        # arities 0 and 2 are still refused -- the nil handling must not widen them
        "PhysProps() = RAISED Invalid number of arguments: 0."
        "PhysProps(nil,nil) = RAISED Invalid number of arguments: 2."
        # --- curve keys: each slot defaults independently ---
        "FloatCurveKey(nil) = RAISED FloatCurveKey.new expects 2 or 3 input arguments"
        "FloatCurveKey(nil,nil) = ok typeof=FloatCurveKey"
        "RotationCurveKey(nil,nil) = ok typeof=RotationCurveKey"
        "FCKNilNil Time=0 Value=0 Interpolation=Enum.KeyInterpolationMode.Cubic LeftTangent=nil RightTangent=nil"
        "FCKNil7 Time=0 Value=7"
        "FCK3Nil Time=3 Value=0"
        # RotationCurveKey starts its tangents at 0 where FloatCurveKey leaves them nil
        "RCKNilNil Time=0 Interpolation=Enum.KeyInterpolationMode.Cubic LeftTangent=0 RightTangent=0"
        # --- control: Font already agreed and must not have changed ---
        "Font() = RAISED missing argument #1 to 'new' (string expected)"
        "Font(nil) = RAISED invalid argument #1 to 'new' (string expected, got nil)")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "explicit-nil handling no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
