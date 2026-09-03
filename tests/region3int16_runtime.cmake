# Region3int16 takes Vector3int16, and this host had it EXACTLY BACKWARDS.
#
# The constructor carried a comment reading "Roblox takes Vector3int16 here;
# this host has no such datatype, so it accepts Vector3". That ceased to be true
# when Vector3int16 was added as a record type, and the constructor was never
# revisited. The result was the worst possible pairing:
#
#   * every CORRECT use raised   -- Region3int16.new(Vector3int16, Vector3int16)
#                                   answered "Vector3 expected, got Vector3int16"
#   * every INCORRECT use passed -- Region3int16.new(Vector3, Vector3) was accepted
#   * and the members came back as Vector3, so typeof(r.Min) answered "Vector3"
#
# Captured from a real Roblox client 2026-08-30 through the Studio harness
# (probe R3I16). All four rows below are that capture.
#
# The `typeof(Min)` assertion is the one that would not survive a lazy fix: the
# members must be nested Vector3int16 RECORDS, not Vector3 values that merely
# print the same. `tostring` cannot tell those apart -- both render "0, 0, 0".
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/r3i16.lua"
"local function try(label, f)
  local ok, v = pcall(f)
  if not ok then
    print(label .. \" RAISED \" .. (tostring(v):gsub(\"^.*:%d+: \", \"\")))
    return
  end
  print(label .. \" Min=\" .. tostring(v.Min) .. \" Max=\" .. tostring(v.Max)
    .. \" typeofMin=\" .. typeof(v.Min) .. \" typeofR=\" .. typeof(v))
end
try(\"INT16\", function() return Region3int16.new(Vector3int16.new(0,0,0), Vector3int16.new(1,2,3)) end)
try(\"V3\", function() return Region3int16.new(Vector3.new(0,0,0), Vector3.new(1,1,1)) end)
try(\"MIXED\", function() return Region3int16.new(Vector3int16.new(0,0,0), Vector3.new(1,1,1)) end)
try(\"NOARGS\", function() return Region3int16.new() end)
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/r3i16.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # the correct call must WORK, and its members must be Vector3int16
        "INT16 Min=0, 0, 0 Max=1, 2, 3 typeofMin=Vector3int16 typeofR=Region3int16"
        # a Vector3 must be REFUSED, with the client's wording and argument number
        "V3 RAISED invalid argument #1 to 'new' (Vector3int16 expected, got Vector3)"
        "MIXED RAISED invalid argument #2 to 'new' (Vector3int16 expected, got Vector3)"
        # omitted corners are (0,0,0), still as Vector3int16
        "NOARGS Min=0, 0, 0 Max=0, 0, 0 typeofMin=Vector3int16 typeofR=Region3int16")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "Region3int16 no longer matches the captured client behaviour:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
