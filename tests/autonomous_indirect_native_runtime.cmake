if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --symbolize [false,true,true,1] -O0 -g2 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "indirect native reconstruction failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

set(decompiled "${WORK_DIR}/decompiled.lua")
if(NOT EXISTS "${decompiled}")
    message(FATAL_ERROR "indirect native reconstruction did not publish decompiled.lua")
endif()
file(READ "${decompiled}" source)
foreach(fragment IN ITEMS "print(" "indirect-native-root" "42")
    string(FIND "${source}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "indirect native reconstruction lost ${fragment}\n${source}")
    endif()
endforeach()

execute_process(
    COMMAND "${EXECUTABLE}" "${decompiled}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE replay_result
    OUTPUT_VARIABLE replay_stdout
    ERROR_VARIABLE replay_stderr
)
if(NOT replay_result EQUAL 0)
    message(FATAL_ERROR "indirect native replay failed (${replay_result})\nstdout:\n${replay_stdout}\nstderr:\n${replay_stderr}")
endif()
string(FIND "${replay_stdout}" "indirect-native-root" label)
string(FIND "${replay_stdout}" "42" value)
if(label EQUAL -1 OR value EQUAL -1)
    message(FATAL_ERROR "indirect native replay changed observable output\n${replay_stdout}")
endif()

message(STATUS "indirect getfenv native-call reconstruction regression passed")
