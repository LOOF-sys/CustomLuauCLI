foreach(required IN ITEMS EXECUTABLE SOURCE WORK_DIR)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "missing required -D${required}=...")
    endif()
endforeach()

file(MAKE_DIRECTORY "${WORK_DIR}")
file(REMOVE
    "${WORK_DIR}/decompiled.lua"
    "${WORK_DIR}/disassembly.txt"
    "${WORK_DIR}/symbolization.txt"
)

execute_process(
    COMMAND "${EXECUTABLE}"
        --symbolize
        "[true,false,true,false,0,0,100,true,2,false,100,0,true,false]"
        -O0
        -g2
        "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE run_result
    OUTPUT_VARIABLE run_stdout
    ERROR_VARIABLE run_stderr
)
if(NOT run_result EQUAL 0)
    message(FATAL_ERROR
        "vreg learning fixture failed (${run_result})\n"
        "stdout:\n${run_stdout}\n"
        "stderr:\n${run_stderr}"
    )
endif()

set(trace "${WORK_DIR}/symbolization.txt")
set(decompiled "${WORK_DIR}/decompiled.lua")
if(NOT EXISTS "${trace}" OR NOT EXISTS "${decompiled}")
    message(FATAL_ERROR "vreg learning fixture did not publish both trace and decompilation")
endif()
file(READ "${trace}" trace_text)
file(READ "${decompiled}" decompiled_text)

foreach(expected IN ITEMS
    "table_vreg_time: 100"
    "vreg_learning: true"
    "vreg_output_reinforcement: 2"
    "output_reinforcement: non reinforced references=1 required=2"
    "output_reinforcement: reinforced references=2 required=2"
    "vreg_age=110"
)
    string(FIND "${trace_text}" "${expected}" expected_position)
    if(expected_position EQUAL -1)
        message(FATAL_ERROR "vreg learning trace is missing: ${expected}")
    endif()
endforeach()

string(REGEX MATCHALL
    "instruction: GETTABLE A=[^\n]*\noutput_reinforcement: non reinforced references=1 required=2"
    reset_matches
    "${trace_text}"
)
list(LENGTH reset_matches reset_match_count)
if(reset_match_count LESS 2)
    message(FATAL_ERROR
        "table-entry reference lifetime did not reset after overwrite; "
        "expected two first-reference GETTABLE events, found ${reset_match_count}"
    )
endif()

foreach(expected_counter IN ITEMS
    "table_vreg_reinforcements: 3"
    "vreg_reinforcements: 6"
    "output_reinforced_instructions: 2"
    "output_non_reinforced_instructions: 29"
)
    string(FIND "${trace_text}" "${expected_counter}" counter_position)
    if(counter_position EQUAL -1)
        message(FATAL_ERROR "unexpected lifetime accounting; missing ${expected_counter}")
    endif()
endforeach()

string(FIND "${decompiled_text}" "__decompiled_slice_" slice_position)
if(NOT slice_position EQUAL -1)
    message(FATAL_ERROR "filtered full decompilation unexpectedly contains slice helpers")
endif()
string(FIND "${decompiled_text}" "local __frames = {}" frame_position)
if(NOT frame_position EQUAL 0)
    message(FATAL_ERROR "filtered full decompilation does not begin with cumulative frame state")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --disassemble "${decompiled}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE parse_result
    OUTPUT_VARIABLE parse_stdout
    ERROR_VARIABLE parse_stderr
)
if(NOT parse_result EQUAL 0)
    message(FATAL_ERROR
        "filtered full decompilation is not valid Luau (${parse_result})\n"
        "stdout:\n${parse_stdout}\n"
        "stderr:\n${parse_stderr}"
    )
endif()

set(expiry_dir "${WORK_DIR}/table-expiry")
file(MAKE_DIRECTORY "${expiry_dir}")
file(REMOVE "${expiry_dir}/symbolization.txt")
execute_process(
    COMMAND "${EXECUTABLE}"
        --symbolize
        "[true,false,false,false,0,0,1,false,0,false,100,0,false,false]"
        -O0
        -g2
        "${SOURCE}"
    WORKING_DIRECTORY "${expiry_dir}"
    RESULT_VARIABLE expiry_result
    OUTPUT_VARIABLE expiry_stdout
    ERROR_VARIABLE expiry_stderr
)
if(NOT expiry_result EQUAL 0)
    message(FATAL_ERROR
        "table-vreg expiry fixture failed (${expiry_result})\n"
        "stdout:\n${expiry_stdout}\n"
        "stderr:\n${expiry_stderr}"
    )
endif()
file(READ "${expiry_dir}/symbolization.txt" expiry_trace)
string(FIND "${expiry_trace}" "table_vreg_time: 1" expiry_header)
if(expiry_header EQUAL -1)
    message(FATAL_ERROR "table-vreg expiry setting was not published")
endif()
string(REGEX MATCH "table_vreg_symbols_expired: [1-9][0-9]*" expiry_count "${expiry_trace}")
if(expiry_count STREQUAL "")
    message(FATAL_ERROR "finite table-vreg entries did not expire")
endif()
