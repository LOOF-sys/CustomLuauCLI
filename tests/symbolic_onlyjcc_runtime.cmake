# *** A JUMP `only` LEAVES OUT IS NEITHER ASKED ABOUT NOR EXPLORED. ***
# (owner, 2026-10-13; O4)
#
# tests/fixtures/symbolic_onlyjcc_guest.lua runs two virtual functions, main
# and helper, each with a symbolic jump; the setup explores every jump through
# a jcc callback. Without `only` both are asked about and explored. With
# only = { main }, helper's jump makes no event -- and is no longer asked about
# or explored either (on unknown-obfuscated 91% of the callback's questions
# were about functions `only` left out).
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${SETUP}" setup_text)

foreach(mode false true)
    string(REPLACE "ONLY_MODE" "${mode}" text "${setup_text}")
    file(WRITE "${WORK_DIR}/setup_${mode}.luau" "${text}")
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${WORK_DIR}/setup_${mode}.luau" --executor "${GUEST}"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 120
    )
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "only=${mode}: the run failed (${result}):\n${stdout}\n${stderr}")
    endif()
    if(NOT stdout MATCHES "result\thelper\n")
        message(FATAL_ERROR "only=${mode}: the program's result changed:\n${stdout}")
    endif()
    set(out_${mode} "${stdout}")
endforeach()

if(NOT out_false MATCHES "\\[jcc\\]\tfalse\tasked\t2\texplored\t2\n")
    message(FATAL_ERROR "without only, both jumps must be asked about and explored:\n${out_false}")
endif()
if(NOT out_true MATCHES "\\[jcc\\]\ttrue\tasked\t1\texplored\t1\n")
    message(FATAL_ERROR "with only = { main }, only main's jump may be asked about and explored:\n${out_true}")
endif()
message(STATUS "symbolic only + jcc: a jump in a virtual function only leaves out is not asked about or explored")
