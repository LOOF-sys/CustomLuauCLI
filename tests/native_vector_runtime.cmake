# The `vector` library's values ARE Vector3s, and Vector3.Unit is float32.
#
# Two defects, both measured 2026-09-03 through the Studio harness (probes
# VECLIB1 and VECUNIT1), both found by following a corpus sample that kept
# advancing as each blocker was removed.
#
#  1. vector.create(1,2,3).X RAISED "X is not a valid member of Vector3".
#     Only vectors from the `vector` library reach lVectorIndex -- Vector3.new
#     builds a boxed record on a different path -- so `vector.create(1,2,3).X`
#     raised while `Vector3.new(1,2,3).X` answered 1, for two values that
#     compare EQUAL and both report typeof "Vector3". The note beside that
#     metatable claimed "X/Y/Z are answered by the VM itself"; installing an
#     __index takes the lookup, so they were not.
#
#  2. Vector3.Unit was computed at the wrong width, on BOTH paths. A client has
#     the boxed property, the native property and vector.normalize all
#     identical, and all three are float32.
#
#     *** TWO THINGS ARE LOAD-BEARING and each was checked to matter alone: ***
#     the components are narrowed BEFORE the arithmetic, and the division is a
#     RECIPROCAL MULTIPLY. Dividing by the magnitude with narrowed inputs gives
#     0.26726120710372925 for (0.1,0.2,0.3); a reciprocal without narrowing
#     gets the third component wrong instead. Only both together reproduce the
#     client.
#
#     (0.1,0.2,0.3) is the discriminating vector: its unit is EXACTLY that of
#     (1,2,3) on a client. Pythagorean triples like (3,4,0) agree under every
#     variant, so a test built only from those proves nothing -- the same
#     one-ULP trap magnitudeFloat32 documents.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/vec.lua"
"local out = {}
local function say(s) out[#out + 1] = \"NV| \" .. s end
local function g(v) return string.format(\"%.17g, %.17g, %.17g\", v.X, v.Y, v.Z) end
local nv = vector.create(1, 2, 3)
say(\"typeof \" .. typeof(nv))
say(\"components \" .. nv.X .. \" \" .. nv.Y .. \" \" .. nv.Z)
say(\"lowercase \" .. nv.x .. \" \" .. nv.y .. \" \" .. nv.z)
say(\"equals boxed \" .. tostring(nv == Vector3.new(1, 2, 3)))
-- the three routes to a unit vector must agree, at float32
say(\"boxed unit \" .. g(Vector3.new(1, 2, 3).Unit))
say(\"native unit \" .. g(nv.Unit))
say(\"normalize \" .. g(vector.normalize(nv)))
-- the discriminating vector: same unit as (1,2,3) on a client
say(\"scaled unit \" .. g(Vector3.new(0.1, 0.2, 0.3).Unit))
say(\"scaled native \" .. g(vector.create(0.1, 0.2, 0.3).Unit))
-- an exact case, which every wrong variant also gets right
say(\"triple unit \" .. g(Vector3.new(3, 4, 0).Unit))
-- magnitude agrees across all three routes too
say(\"mag \" .. string.format(\"%.17g %.17g %.17g\",
    Vector3.new(1, 2, 3).Magnitude, nv.Magnitude, vector.magnitude(nv)))
-- the zero vector is NaN, not a guarded zero
say(\"zero unit \" .. g(Vector3.new(0, 0, 0).Unit))
-- a genuinely absent member must still raise
local ok, err = pcall(function() return nv.NoSuchThing end)
say(\"absent \" .. tostring(ok) .. \" \" .. tostring(err):gsub(\"^.*: \", \"\"))
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/vec.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()

set(all "${out}${err}")

string(REGEX MATCHALL "NV\\| " rows "${all}")
list(LENGTH rows row_count)
if(NOT row_count EQUAL 13)
    message(FATAL_ERROR
        "expected exactly 13 probe rows, got ${row_count} -- the script died "
        "early and the assertions below prove nothing:\n${all}")
endif()

foreach(expected
        "NV| typeof Vector3"
        # the components, which used to raise
        "NV| components 1 2 3"
        "NV| lowercase 1 2 3"
        "NV| equals boxed true"
        # all three routes identical, at float32
        "NV| boxed unit 0.26726123690605164, 0.53452247381210327, 0.80178368091583252"
        "NV| native unit 0.26726123690605164, 0.53452247381210327, 0.80178368091583252"
        "NV| normalize 0.26726123690605164, 0.53452247381210327, 0.80178368091583252"
        # THE DISCRIMINATING ROWS: same unit as (1,2,3) on a client
        "NV| scaled unit 0.26726123690605164, 0.53452247381210327, 0.80178368091583252"
        "NV| scaled native 0.26726123690605164, 0.53452247381210327, 0.80178368091583252"
        # an exact case every wrong variant also passes -- kept for contrast
        "NV| triple unit 0.60000002384185791, 0.80000001192092896, 0"
        "NV| mag 3.7416574954986572 3.7416574954986572 3.7416574954986572"
        # NaN, not a guarded zero
        "NV| zero unit -nan(ind), -nan(ind), -nan(ind)"
        # and an absent member still raises
        "NV| absent false NoSuchThing is not a valid member of Vector3")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "native vector behaviour no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
