if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
        CUSTOM_LUAU_AUTONOMOUS_SPILL_FLOOR_BYTES=18446744073709551615
        "${EXECUTABLE}" --symbolize [false,true,false,1] -O0 -g2 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "autonomous reconstruction failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
string(FIND "${stderr}" "secondary symbolic pass" secondary_found)
if(secondary_found EQUAL -1)
    message(FATAL_ERROR "autonomous provenance did not run in the secondary VM\n${stderr}")
endif()
string(FIND "${stderr}" "autonomous spill: switched new provenance records" spill_found)
if(spill_found EQUAL -1)
    message(FATAL_ERROR "autonomous provenance did not use the forced mapped-file path\n${stderr}")
endif()
string(REGEX MATCHALL "autonomous-slice" primary_outputs "${stdout}")
list(LENGTH primary_outputs primary_output_count)
if(NOT primary_output_count EQUAL 1)
    message(FATAL_ERROR "secondary replay duplicated primary program output\n${stdout}")
endif()

set(trace "${WORK_DIR}/symbolization-pure.bin")
set(slice "${WORK_DIR}/autonomous-reconstruction.luauasm")
set(decompiled "${WORK_DIR}/decompiled.lua")
foreach(path IN ITEMS "${trace}" "${slice}" "${decompiled}")
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "expected autonomous artifact is missing: ${path}")
    endif()
endforeach()
if(EXISTS "${decompiled}.autonomous-stage1.lua")
    message(FATAL_ERROR "first-pass temporary source was not removed")
endif()

file(READ "${slice}" source)
foreach(fragment IN ITEMS "print(" "function(arg1)" "autonomous-slice" "lua-return-argument" "branchableLuaArgument" "captured")
    string(FIND "${source}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "autonomous dependency slice is missing: ${fragment}\n${source}")
    endif()
endforeach()
# The concrete write graph must retain the selected function body while
# excluding unrelated VM/data-flow noise.
foreach(fragment IN ITEMS "814229" "discard-this-branch" "__frames" "__pc")
    string(FIND "${source}" "${fragment}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "autonomous dependency slice retained noise: ${fragment}\n${source}")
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
    message(FATAL_ERROR "autonomous output did not replay (${replay_result})\nstdout:\n${replay_stdout}\nstderr:\n${replay_stderr}")
endif()
string(FIND "${replay_stdout}" "autonomous-slice" replay_label)
string(FIND "${replay_stdout}" "14" replay_value)
string(FIND "${replay_stdout}" "lua-return-argument" replay_return_label)
string(FIND "${replay_stdout}" "9" replay_return_value)
if(replay_label EQUAL -1 OR replay_value EQUAL -1 OR
   replay_return_label EQUAL -1 OR replay_return_value EQUAL -1)
    message(FATAL_ERROR "autonomous replay changed observable output\n${replay_stdout}")
endif()

message(STATUS "autonomous reconstruction runtime regression passed")
