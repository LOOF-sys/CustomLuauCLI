foreach(required IN ITEMS EXECUTABLE SOURCE WORK_DIR)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "missing required -D${required}=...")
    endif()
endforeach()

file(MAKE_DIRECTORY "${WORK_DIR}")
file(REMOVE
    "${WORK_DIR}/decompiled-seg-1.lua"
    "${WORK_DIR}/symbolization.txt"
    "${WORK_DIR}/disassembly.txt"
)

execute_process(
    COMMAND "${EXECUTABLE}"
        --symbolize
        "[false,false,false,false,2000,10000,0,false,0,false,0,0,true,true]"
        "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE run_result
    OUTPUT_VARIABLE run_stdout
    ERROR_VARIABLE run_stderr
)
if(NOT run_result EQUAL 0)
    message(FATAL_ERROR
        "segmented runtime fixture failed (${run_result})\n"
        "stdout:\n${run_stdout}\n"
        "stderr:\n${run_stderr}"
    )
endif()

set(segment "${WORK_DIR}/decompiled-seg-1.lua")
if(NOT EXISTS "${segment}")
    message(FATAL_ERROR "segmented runtime fixture did not publish ${segment}")
endif()
file(READ "${segment}" segment_text)

foreach(expected IN ITEMS
    "snapshot: final"
    "scope: cumulative"
    "high-signal behavior calls: 1"
    "High-signal observed behavior"
    "print(\"segmented indirect native marker\", 42, 2)"
    "select(\"#\", false, nil --[[observed runtime nil]])"
)
    string(FIND "${segment_text}" "${expected}" expected_position)
    if(expected_position EQUAL -1)
        message(FATAL_ERROR "final segment is missing: ${expected}")
    endif()
endforeach()

string(FIND "${segment_text}" "unavailable runtime value" unavailable_position)
if(NOT unavailable_position EQUAL -1)
    message(FATAL_ERROR
        "dynamic CALL argument capture escaped the prototype register frame"
    )
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --disassemble "${segment}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE compile_result
    OUTPUT_VARIABLE compile_stdout
    ERROR_VARIABLE compile_stderr
)
if(NOT compile_result EQUAL 0)
    message(FATAL_ERROR
        "final segment is not valid Luau (${compile_result})\n"
        "stdout:\n${compile_stdout}\n"
        "stderr:\n${compile_stderr}"
    )
endif()

set(full_dir "${WORK_DIR}/full-native-identity")
file(MAKE_DIRECTORY "${full_dir}")
file(REMOVE
    "${full_dir}/decompiled.lua"
    "${full_dir}/symbolization.txt"
    "${full_dir}/disassembly.txt"
)

execute_process(
    COMMAND "${EXECUTABLE}"
        --symbolize
        "[false,false,false,false,100,100,1,true,0,false,1000,0,true,false]"
        "${SOURCE}"
    WORKING_DIRECTORY "${full_dir}"
    RESULT_VARIABLE full_result
    OUTPUT_VARIABLE full_stdout
    ERROR_VARIABLE full_stderr
)
if(NOT full_result EQUAL 0)
    message(FATAL_ERROR
        "full native-identity fixture failed (${full_result})\n"
        "stdout:\n${full_stdout}\n"
        "stderr:\n${full_stderr}"
    )
endif()

set(full_trace "${full_dir}/symbolization.txt")
set(full_decompiled "${full_dir}/decompiled.lua")
if(NOT EXISTS "${full_trace}" OR NOT EXISTS "${full_decompiled}")
    message(FATAL_ERROR "full native-identity fixture did not publish trace and decompilation")
endif()
file(READ "${full_trace}" full_trace_text)
file(READ "${full_decompiled}" full_decompiled_text)

foreach(expected IN ITEMS
    "NATIVE_IDENTITY_FUNCTION_CALL"
    "segmented indirect native marker"
    "value=\"string:\\\"segmented indirect native marker\\\"\""
)
    string(FIND "${full_trace_text}" "${expected}" expected_position)
    if(expected_position EQUAL -1)
        message(FATAL_ERROR "full identity trace is missing: ${expected}")
    endif()
endforeach()

string(FIND "${full_decompiled_text}" "if false then print(" observed_print_position)
if(NOT observed_print_position EQUAL -1)
    message(FATAL_ERROR "full decompilation still synthesizes a disabled concrete print")
endif()
string(FIND "${full_decompiled_text}" "__decompiled_slice_" full_slice_position)
if(NOT full_slice_position EQUAL -1)
    message(FATAL_ERROR "full native-call output unexpectedly contains segmented helpers")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --disassemble "${full_decompiled}"
    WORKING_DIRECTORY "${full_dir}"
    RESULT_VARIABLE full_compile_result
    OUTPUT_VARIABLE full_compile_stdout
    ERROR_VARIABLE full_compile_stderr
)
if(NOT full_compile_result EQUAL 0)
    message(FATAL_ERROR
        "full native-call decompilation is not valid Luau (${full_compile_result})\n"
        "stdout:\n${full_compile_stdout}\n"
        "stderr:\n${full_compile_stderr}"
    )
endif()

set(quiet_dir "${WORK_DIR}/comment-free-no-output")
file(MAKE_DIRECTORY "${quiet_dir}")
# Seed both primary artifacts to verify --symbolize field 18 removes stale
# files instead of making an old run look like current output.
file(WRITE "${quiet_dir}/symbolization.txt" "stale symbolization output\n")
file(WRITE "${quiet_dir}/reassembly.bin" "stale reassembly output\n")
file(REMOVE
    "${quiet_dir}/decompiled-seg-1.lua"
    "${quiet_dir}/disassembly.txt"
)

execute_process(
    COMMAND "${EXECUTABLE}"
        --symbolize
        "[false,false,false,false,2000,10000,0,false,0,false,0,0,true,true,0,false,false,true,false]"
        "${SOURCE}"
    WORKING_DIRECTORY "${quiet_dir}"
    RESULT_VARIABLE quiet_result
    OUTPUT_VARIABLE quiet_stdout
    ERROR_VARIABLE quiet_stderr
)
if(NOT quiet_result EQUAL 0)
    message(FATAL_ERROR
        "comment-free no-output fixture failed (${quiet_result})\n"
        "stdout:\n${quiet_stdout}\n"
        "stderr:\n${quiet_stderr}"
    )
endif()

set(quiet_segment "${quiet_dir}/decompiled-seg-1.lua")
if(NOT EXISTS "${quiet_segment}")
    message(FATAL_ERROR "no-output incorrectly suppressed decompiled output")
endif()
if(EXISTS "${quiet_dir}/symbolization.txt" OR EXISTS "${quiet_dir}/reassembly.bin")
    message(FATAL_ERROR "no-output left a primary or stale symbolization artifact")
endif()
file(READ "${quiet_segment}" quiet_segment_text)
foreach(unexpected IN ITEMS
    "CustomLuau segmented live decompilation"
    "-- sequence"
    "-- prototype:"
    "High-signal observed behavior"
)
    string(FIND "${quiet_segment_text}" "${unexpected}" unexpected_position)
    if(NOT unexpected_position EQUAL -1)
        message(FATAL_ERROR "comment-free segment still contains: ${unexpected}")
    endif()
endforeach()
string(FIND "${quiet_segment_text}" "print(\"segmented indirect native marker\", 42, 2)" quiet_print_position)
if(quiet_print_position EQUAL -1)
    message(FATAL_ERROR "comment-free mode removed decompiled runtime content")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --disassemble "${quiet_segment}"
    WORKING_DIRECTORY "${quiet_dir}"
    RESULT_VARIABLE quiet_compile_result
    OUTPUT_VARIABLE quiet_compile_stdout
    ERROR_VARIABLE quiet_compile_stderr
)
if(NOT quiet_compile_result EQUAL 0)
    message(FATAL_ERROR
        "comment-free segment is not valid Luau (${quiet_compile_result})\n"
        "stdout:\n${quiet_compile_stdout}\n"
        "stderr:\n${quiet_compile_stderr}"
    )
endif()
