if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()


# A missing fixture otherwise fails with NO output at all -- ctest reports the test
# red and prints four blank lines, which is indistinguishable from a real
# regression. These files are referenced by CMakeLists.txt; if any are untracked
# and a clean checkout drops them, this message is what tells you so.
foreach(_required SOURCE )
    if(DEFINED ${_required} AND NOT EXISTS "${${_required}}")
        message(FATAL_ERROR
            "${_required} does not exist:
  ${${_required}}
"
            "This test's fixture is missing. If this is a fresh checkout, the file "
            "is referenced by CMakeLists.txt but may not be tracked by git.")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# Deliberately absurd values: a fabricated answer would be obvious, and the
# arguments are written as plain decimals to prove the bit-pattern keying works.
file(WRITE "${WORK_DIR}/map.txt"
"# Path2D query -> value. Comments and blank lines are ignored.
GetPositionOnCurveArcLength 0.77777779102325 = 0.125 0.875
GetTangentOnCurveArcLength  0.5              = 11 22
GetLength                                    = 1234.5
this line has no equals sign and must be skipped
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${SOURCE}" --path2d-substitute "${WORK_DIR}/map.txt"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "path2d substitute run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
string(FIND "${stdout}" "path2d-substitute-ok" found)
if(found EQUAL -1)
    message(FATAL_ERROR "path2d substitute checks did not all pass\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
# The loader must ANNOUNCE itself: a silent no-op on a mistyped path would read
# as "substitution made no difference", which is the wrong answer to the only
# question this flag is for.
string(FIND "${stderr}" "3 queries loaded" announced)
if(announced EQUAL -1)
    message(FATAL_ERROR "the loader did not report its query count\nstderr:\n${stderr}")
endif()

# *** AN ENTRY THAT LOADS AND IS NEVER ASKED FOR MUST BE REPORTED. *** A map can
# load cleanly and answer questions the guest never asks -- wrong argument, wrong
# curve -- and the load count cannot see that. This is the failure mode that cost
# a real experiment: a map built for an older build reported "5 queries loaded"
# and substituted nothing.
file(WRITE "${WORK_DIR}/stale.txt"
"GetPositionOnCurveArcLength 0.77777779102325 = 0.125 0.875
GetTangentOnCurveArcLength  0.5              = 11 22
GetLength                                    = 1234.5
GetPositionOnCurveArcLength 0.123456789      = 9 9
")
execute_process(
    COMMAND "${EXECUTABLE}" --executor "${SOURCE}" --path2d-substitute "${WORK_DIR}/stale.txt"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE stdout3
    ERROR_VARIABLE stderr3
)
string(FIND "${stderr3}" "3 of 4 entries were used" counted)
if(counted EQUAL -1)
    message(FATAL_ERROR "the used/unused count was wrong or absent
stderr:
${stderr3}")
endif()
# *** AND IT MUST SAY WHAT THE GUEST DID ASK FOR. *** An argument that is not the
# exact double matches nothing -- float32(0.2) is 0.20000000298023224, and a
# hand-written 0.20000000298023 silently misses. Naming the unused entry is not
# enough to fix that; the report has to name the value to use instead.
string(FIND "${stderr3}" "the guest asked for 0.25" hinted)
if(hinted EQUAL -1)
    message(FATAL_ERROR "the near-miss hint was absent -- an unused entry was
named but the report did not say which argument the guest actually passed
stderr:
${stderr3}")
endif()

string(FIND "${stderr3}" "NEVER ASKED FOR" named)
if(named EQUAL -1)
    message(FATAL_ERROR "the unused entry was not named
stderr:
${stderr3}")
endif()

# A map that cannot be read must be LOUD, not silent.
execute_process(
    COMMAND "${EXECUTABLE}" --executor "${SOURCE}" --path2d-substitute "${WORK_DIR}/absent.txt"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE stdout2
    ERROR_VARIABLE stderr2
)
string(FIND "${stderr2}" "CANNOT READ" complained)
if(complained EQUAL -1)
    message(FATAL_ERROR "a missing substitution map was silent\nstderr:\n${stderr2}")
endif()
