foreach(required IN ITEMS EXECUTABLE SOURCE WORK_DIR)
    if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
        message(FATAL_ERROR "missing required -D${required}=...")
    endif()
endforeach()

file(MAKE_DIRECTORY "${WORK_DIR}")

set(trigger_dir "${WORK_DIR}/concat-math")
file(MAKE_DIRECTORY "${trigger_dir}")
file(REMOVE
    "${trigger_dir}/decompiled.lua"
    "${trigger_dir}/disassembly.txt"
    "${trigger_dir}/symbolization.txt"
)

execute_process(
    COMMAND "${EXECUTABLE}"
        --symbolize
        "[false,false,false,false,0,0,50,false,0,false,20,0,true,false,0,true]"
        -O0
        -g2
        "${SOURCE}"
    WORKING_DIRECTORY "${trigger_dir}"
    RESULT_VARIABLE trigger_result
    OUTPUT_VARIABLE trigger_stdout
    ERROR_VARIABLE trigger_stderr
)
if(NOT trigger_result EQUAL 0)
    message(FATAL_ERROR
        "concat/math symbolization fixture failed (${trigger_result})\n"
        "stdout:\n${trigger_stdout}\n"
        "stderr:\n${trigger_stderr}"
    )
endif()

set(trigger_trace "${trigger_dir}/symbolization.txt")
set(trigger_decompiled "${trigger_dir}/decompiled.lua")
if(NOT EXISTS "${trigger_trace}" OR NOT EXISTS "${trigger_decompiled}")
    message(FATAL_ERROR "concat/math run did not publish trace and decompilation")
endif()
file(READ "${trigger_trace}" trigger_trace_text)
file(READ "${trigger_decompiled}" trigger_decompiled_text)

foreach(expected IN ITEMS
    "symbolize_variable_creation: 0"
    "math_symbolization: true"
    "STRING_CONCAT_SYMBOLIZATION CONCAT"
    "MATH_SYMBOLIZATION ADD"
    "MATH_SYMBOLIZATION math.floor"
    "origin-table:"
    "attached"
    "concat-left"
    "concat-right"
    "concat-leftconcat-right"
    "number:37"
)
    string(FIND "${trigger_trace_text}" "${expected}" expected_position)
    if(expected_position EQUAL -1)
        message(FATAL_ERROR "concat/math trace is missing: ${expected}")
    endif()
endforeach()

foreach(expected IN ITEMS
    "-- symbolize: STRING_CONCAT_SYMBOLIZATION CONCAT"
    "-- symbolize: MATH_SYMBOLIZATION ADD"
    "-- symbolize: MATH_SYMBOLIZATION math.floor"
    "concat-left"
    "concat-right"
    "concat-leftconcat-right"
    "number:37"
)
    string(FIND "${trigger_decompiled_text}" "${expected}" expected_position)
    if(expected_position EQUAL -1)
        message(FATAL_ERROR "concat/math decompilation is missing: ${expected}")
    endif()
endforeach()

string(FIND "${trigger_decompiled_text}" "if false then print(" synthetic_print_position)
if(NOT synthetic_print_position EQUAL -1)
    message(FATAL_ERROR "full decompilation still contains a synthetic disabled print")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --disassemble "${trigger_decompiled}"
    WORKING_DIRECTORY "${trigger_dir}"
    RESULT_VARIABLE trigger_parse_result
    OUTPUT_VARIABLE trigger_parse_stdout
    ERROR_VARIABLE trigger_parse_stderr
)
if(NOT trigger_parse_result EQUAL 0)
    message(FATAL_ERROR
        "concat/math decompilation is not valid Luau (${trigger_parse_result})\n"
        "stdout:\n${trigger_parse_stdout}\n"
        "stderr:\n${trigger_parse_stderr}"
    )
endif()

set(creation_dir "${WORK_DIR}/variable-creation")
file(MAKE_DIRECTORY "${creation_dir}")
file(REMOVE
    "${creation_dir}/decompiled.lua"
    "${creation_dir}/disassembly.txt"
    "${creation_dir}/symbolization.txt"
)

execute_process(
    COMMAND "${EXECUTABLE}"
        --symbolize
        "[false,false,false,false,0,0,50,false,0,false,20,0,true,false,3,false]"
        -O0
        -g2
        "${SOURCE}"
    WORKING_DIRECTORY "${creation_dir}"
    RESULT_VARIABLE creation_result
    OUTPUT_VARIABLE creation_stdout
    ERROR_VARIABLE creation_stderr
)
if(NOT creation_result EQUAL 0)
    message(FATAL_ERROR
        "variable-creation symbolization fixture failed (${creation_result})\n"
        "stdout:\n${creation_stdout}\n"
        "stderr:\n${creation_stderr}"
    )
endif()

set(creation_trace "${creation_dir}/symbolization.txt")
set(creation_decompiled "${creation_dir}/decompiled.lua")
file(READ "${creation_trace}" creation_trace_text)
file(READ "${creation_decompiled}" creation_decompiled_text)

foreach(expected IN ITEMS
    "symbolize_variable_creation: 3"
    "math_symbolization: false"
    "VARIABLE_CREATION_SYMBOLIZATION"
    "creation_symbolized=true"
    "creation_age=3"
    "variable-creation-marker"
    "-- symbolize: VARIABLE_CREATION"
)
    if(expected MATCHES "^--")
        string(FIND "${creation_decompiled_text}" "${expected}" expected_position)
    else()
        string(FIND "${creation_trace_text}" "${expected}" expected_position)
    endif()
    if(expected_position EQUAL -1)
        message(FATAL_ERROR "variable-creation output is missing: ${expected}")
    endif()
endforeach()

string(REGEX MATCH
    "variable_creation_symbols_expired: [1-9][0-9]*"
    creation_expiry
    "${creation_trace_text}"
)
if(creation_expiry STREQUAL "")
    message(FATAL_ERROR "short-lived variable-creation symbols did not expire")
endif()

string(FIND "${creation_decompiled_text}" "if false then print(" creation_print_position)
if(NOT creation_print_position EQUAL -1)
    message(FATAL_ERROR "variable-creation decompilation contains a synthetic disabled print")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --disassemble "${creation_decompiled}"
    WORKING_DIRECTORY "${creation_dir}"
    RESULT_VARIABLE creation_parse_result
    OUTPUT_VARIABLE creation_parse_stdout
    ERROR_VARIABLE creation_parse_stderr
)
if(NOT creation_parse_result EQUAL 0)
    message(FATAL_ERROR
        "variable-creation decompilation is not valid Luau (${creation_parse_result})\n"
        "stdout:\n${creation_parse_stdout}\n"
        "stderr:\n${creation_parse_stderr}"
    )
endif()
