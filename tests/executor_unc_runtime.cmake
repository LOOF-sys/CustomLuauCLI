if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --executor "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "executor UNC compatibility run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
string(FIND "${stdout}" "executor-unc-surface-ok" marker)
if(marker EQUAL -1)
    message(FATAL_ERROR "executor UNC compatibility marker is missing\n${stdout}")
endif()
if(EXISTS "${WORK_DIR}/.tests")
    message(FATAL_ERROR "executor virtual filesystem escaped into the host working directory")
endif()

message(STATUS "executor UNC compatibility regression passed")
