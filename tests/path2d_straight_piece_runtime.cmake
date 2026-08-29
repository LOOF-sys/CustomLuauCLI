# A straight Path2D piece is not marched: it is arc/chord with one divide.
# Structural difference read from the Studio binary; invisible to any
# tolerance-based check because the 32-step march converges to the same value
# mathematically. See the fixture header.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()
if(NOT EXISTS "${SOURCE}")
    message(FATAL_ERROR "fixture missing: ${SOURCE}")
endif()
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --roblox local Workspace "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 120)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res})\n${out}\n${err}")
endif()
if(NOT "${out}${err}" MATCHES "path2d-straight-piece-ok")
    message(FATAL_ERROR "straight-piece regression:\n${out}${err}")
endif()
