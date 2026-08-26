if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox local Workspace "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "enum identity run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
string(FIND "${stdout}" "enum-identity-ok" found)
if(found EQUAL -1)
    message(FATAL_ERROR "enum identity checks did not all pass\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
