# The Luraph v14.7 sample's OWN Path2D curve, pinned to a real client.
#
# This sample (HelloWorld_obfuscated_intense_compressed_ROBLOXTarget) builds
# ScreenGui > Frame(253x283) > Path2D, sets three control points, then calls
# GetLength and fourteen curve queries -- and DIGESTS the answers. That is the
# mechanism recorded in the project memory: the key is a digest of the host's
# own float32 replies, so one wrong bit stops a stage decrypting and surfaces
# somewhere that looks nothing like a geometry bug.
#
# The geometry and the fourteen query parameters were recovered from the
# sample's own `--envdump 0 true nested true` log; the expected values are a
# real client's, captured 2026-09-01 through the Studio harness (probe
# P2DSAMPLE1). Every row matched on capture -- this test exists so they cannot
# quietly stop matching, NOT because anything was wrong.
#
# *** THE QUERY PARAMETERS ARE THE SAMPLE'S, NOT ROUND NUMBERS. *** They arrive
# as float32-rounded values (0.80000001192093, 0.15384615957737, ...) and must
# be kept exactly: re-rounding them to 0.8 or 2/13 moves the answers.
#
# This is a DIFFERENT curve from tests/fixtures/path2d_sample_curve.luau, which
# pins the 104x267 RBX_126 shape. Both are needed: one shape is not a rule.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/p2d.lua"
"local out = {}
local function say(s) out[#out + 1] = \"P2| \" .. s end
local function g(x) return string.format(\"%.17g\", x) end
local gui = Instance.new(\"ScreenGui\")
gui.Parent = game:GetService(\"CoreGui\")
local fr = Instance.new(\"Frame\")
fr.Position = UDim2.new(0, 0, 0, 0)
fr.Size = UDim2.new(0, 253, 0, 283)
fr.Parent = gui
local path = Instance.new(\"Path2D\")
path.Parent = fr
path:SetControlPoints({
    Path2DControlPoint.new(UDim2.new(0.25, 8, 0.25, 4),  UDim2.new(0, -3, -0.125, 5), UDim2.new(0, 0, 0, 0)),
    Path2DControlPoint.new(UDim2.new(0, 1, 0, 9),        UDim2.new(0, -4, 0, -7),     UDim2.new(0, 7, 0, -2)),
    Path2DControlPoint.new(UDim2.new(0.5, -5, 0.5, -4),  UDim2.new(0, 7, 0, -1),      UDim2.new(0.125, 0, 0, -2)),
})
say(\"FRAME \" .. g(fr.AbsoluteSize.X) .. \" \" .. g(fr.AbsoluteSize.Y))
say(\"GetLength \" .. g(path:GetLength()))
local POC  = {0.80000001192093, 0.15384615957737, 0.5, 0.57142859697342}
local POCa = {0.35714286565781, 0.18181818723679, 0.66666668653488}
local TOC  = {0.875, 0.55555558204651, 0.4285714328289, 0.375}
local TOCa = {0.9230769276619, 0.90909093618393, 0.60000002384186}
for _, t in ipairs(POC) do
    local p = path:GetPositionOnCurve(t)
    say(string.format(\"POC  %s = %s %s %s %s\", g(t), g(p.X.Scale), g(p.X.Offset), g(p.Y.Scale), g(p.Y.Offset)))
end
for _, t in ipairs(POCa) do
    local p = path:GetPositionOnCurveArcLength(t)
    say(string.format(\"POCa %s = %s %s %s %s\", g(t), g(p.X.Scale), g(p.X.Offset), g(p.Y.Scale), g(p.Y.Offset)))
end
for _, t in ipairs(TOC) do
    local v = path:GetTangentOnCurve(t)
    say(string.format(\"TOC  %s = %s %s\", g(t), g(v.X), g(v.Y)))
end
for _, t in ipairs(TOCa) do
    local v = path:GetTangentOnCurveArcLength(t)
    say(string.format(\"TOCa %s = %s %s\", g(t), g(v.X), g(v.Y)))
end
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/p2d.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()

set(all "${out}${err}")

# A floor: if the curve failed to build, every FIND below would still have to
# match, but an early death would leave nothing and the loop must not pass on
# an empty log.
string(REGEX MATCHALL "P2\\| " rows "${all}")
list(LENGTH rows row_count)
if(NOT row_count EQUAL 16)
    message(FATAL_ERROR
        "expected exactly 16 probe rows, got ${row_count} -- the curve did not "
        "build or the query set changed:\n${all}")
endif()

foreach(expected
        # the frame must resolve, or every arc-length answer below is meaningless
        "FRAME 253 283"
        "GetLength 274.85467529296875"
        "POC  0.80000001192092995 = 0.3325059711933136 0 0.32247352600097656 0"
        "POC  0.15384615957737 = 0.13030028343200684 0 0.13261859118938446 0"
        "POC  0.5 = 0.0039525693282485008 0 0.031802121549844742 0"
        "POC  0.57142859697341997 = 0.040499448776245117 0 0.054543692618608475 0"
        "POCa 0.35714286565781 = 0.006494336761534214 0 0.032021373510360718 0"
        "POCa 0.18181818723679 = 0.14004388451576233 0 0.14099812507629395 0"
        "POCa 0.66666668653488004 = 0.24860933423042297 0 0.24127133190631866 0"
        "TOC  0.875 = 125.0625 147"
        "TOC  0.55555558204651001 = 87.740768432617188 72.037071228027344"
        "TOC  0.42857143282889998 = -14.357147216796875 -8.78570556640625"
        "TOC  0.375 = -31.125 -25.875"
        "TOCa 0.92307692766189997 = 109.89983367919922 132.561279296875"
        "TOCa 0.90909093618393 = 119.55239105224609 141.77984619140625"
        "TOCa 0.60000002384186002 = 178.64381408691406 186.32139587402344")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "the Luraph sample's Path2D curve no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
