# FloatCurveKey and RotationCurveKey, pinned against a real client.
#
# Captured 2026-08-30 from Roblox Studio (studio-harness DTYPE1..DTYPE4).
# Before that capture RotationCurveKey constructed an object with NO MEMBERS --
# every one of the five a client exposes answered "not a valid member" -- and
# FloatCurveKey was wrong about its arity, its error sentence and both tangents.
#
# None of it raised on the way in, so no sample stopped and nothing showed in a
# log: the wrong answers were simply computed. That is why this test asserts
# VALUES rather than existence, and why it pins error SENTENCES: a sample that
# matches on message text is broken by a reworded error just as surely as by a
# missing member.
#
# The fixture prints one line per assertion and a final verdict. Checking the
# verdict alone would pass a run that never reached it, so the individual lines
# are required too.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

if(NOT EXISTS "${SOURCE}")
    message(FATAL_ERROR
        "SOURCE does not exist:
  ${SOURCE}
"
        "This test's fixture is missing. If this is a fresh checkout, the file "
        "is referenced by CMakeLists.txt but may not be tracked by git.")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor -O0 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE run_output
    ERROR_VARIABLE run_error
    RESULT_VARIABLE run_result)

if(NOT run_result EQUAL 0)
    message(FATAL_ERROR "custom-luau failed (${run_result}):\n${run_output}\n${run_error}")
endif()

set(combined "${run_output}${run_error}")

# A FAIL line means the fixture ran and disagreed; report those directly rather
# than making the reader diff two long blocks.
if(combined MATCHES "\nFAIL ")
    message(FATAL_ERROR
        "curve-key assertions disagreed with the captured client values:\n${combined}")
endif()

foreach(expected
        # arity: two OR three, same bare sentence at every wrong count
        "ok   fck.new() error = FloatCurveKey.new expects 2 or 3 input arguments"
        "ok   rck.new(0) error = RotationCurveKey.new expects 2 or 3 input arguments"
        "ok   fck 2-arg interpolation = Enum.KeyInterpolationMode.Cubic"
        # the two types disagree about their tangents, and both were 0 before
        "ok   fck LeftTangent starts nil = nil"
        "ok   fck tostring fresh = {Cubic, 0, 5, nil, nil}"
        "ok   fck tostring after L=7 = {Cubic, 0, 5, 7, nil}"
        "ok   rck LeftTangent starts 0 = 0"
        # a rotation key keeps the basis and drops the position
        "ok   rck Value drops position = 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1"
        "ok   rck write Value drops position = 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1"
        "ok   rck tostring = {Cubic, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0}"
        # the five members that did not exist at all before this capture
        "ok   rck .Time readable = true"
        "ok   rck .Value readable = true"
        "ok   rck .Interpolation readable = true"
        "ok   rck .LeftTangent readable = true"
        "ok   rck .RightTangent readable = true"
        # wording: bare for the enum, and the member name is QUOTED for this type
        "ok   rck string interpolation error = Invalid value for enum 'KeyInterpolationMode'"
        "ok   rck absent member is quoted = 'RotationValue' is not a valid member of RotationCurveKey"
        "CURVE-KEYS OK")
    string(FIND "${combined}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "expected line not found: ${expected}\n--- output ---\n${combined}")
    endif()
endforeach()
