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
    message(FATAL_ERROR "closure-structure reconstruction failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

set(decompiled "${WORK_DIR}/decompiled.lua")
set(assembly "${WORK_DIR}/autonomous-reconstruction.luauasm")
set(obsolete_structured "${WORK_DIR}/autonomous-reconstruction.structured.lua")
if(NOT EXISTS "${decompiled}" OR NOT EXISTS "${assembly}")
    message(FATAL_ERROR "closure-structure reconstruction did not publish its canonical autonomous output")
endif()
if(EXISTS "${obsolete_structured}")
    message(FATAL_ERROR "closure-structure reconstruction retained the obsolete split structured companion")
endif()

file(READ "${decompiled}" source)
foreach(fragment IN ITEMS
        "function(arg1, arg2)"
        "function(arg1)"
        "inner_generated_2"
        "generated_5_frame_2"
        "print("
        "closure-structure"
        "closure-table"
        "closure-native"
        "closure-wrapped"
        "closure-shared"
        "closure-scoped")
    string(FIND "${source}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "canonical autonomous output is missing ${fragment}\n${source}")
    endif()
endforeach()
foreach(fragment IN ITEMS "unselected-closure-body" "__frames" "__pc")
    string(FIND "${source}" "${fragment}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "canonical autonomous output retained ${fragment}\n${source}")
    endif()
endforeach()

file(SHA256 "${decompiled}" decompiled_hash)
file(SHA256 "${assembly}" assembly_hash)
if(NOT decompiled_hash STREQUAL assembly_hash)
    message(FATAL_ERROR "autonomous assembly and final decompile came from different carriers")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" "${decompiled}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE replay_result
    OUTPUT_VARIABLE replay_stdout
    ERROR_VARIABLE replay_stderr
)
if(NOT replay_result EQUAL 0)
    message(FATAL_ERROR "structured autonomous output did not replay (${replay_result})\nstdout:\n${replay_stdout}\nstderr:\n${replay_stderr}")
endif()
string(FIND "${replay_stdout}" "closure-structure" label)
string(FIND "${replay_stdout}" "11" value)
string(FIND "${replay_stdout}" "closure-table" table_label)
string(FIND "${replay_stdout}" "14" table_value)
string(FIND "${replay_stdout}" "closure-native" native_label)
string(FIND "${replay_stdout}" "8" native_value)
string(FIND "${replay_stdout}" "closure-wrapped" wrapped_label)
string(FIND "${replay_stdout}" "9" wrapped_value)
string(FIND "${replay_stdout}" "closure-shared" shared_label)
string(FIND "${replay_stdout}" "12" shared_value)
string(FIND "${replay_stdout}" "closure-scoped" scoped_label)
string(FIND "${replay_stdout}" "31" scoped_value)
if(label EQUAL -1 OR value EQUAL -1 OR table_label EQUAL -1 OR table_value EQUAL -1 OR
   native_label EQUAL -1 OR native_value EQUAL -1 OR wrapped_label EQUAL -1 OR wrapped_value EQUAL -1 OR
   shared_label EQUAL -1 OR shared_value EQUAL -1 OR scoped_label EQUAL -1 OR scoped_value EQUAL -1)
    message(FATAL_ERROR "structured autonomous replay changed observable output\n${replay_stdout}")
endif()
string(REGEX MATCHALL "closure-shared" shared_outputs "${replay_stdout}")
list(LENGTH shared_outputs shared_output_count)
if(NOT shared_output_count EQUAL 2)
    message(FATAL_ERROR "repeated function invocations were merged into duplicate bodies\n${replay_stdout}")
endif()

message(STATUS "autonomous closure/scope reconstruction regression passed")
