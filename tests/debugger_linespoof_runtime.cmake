# *** LINE SPOOFING: THE GUEST READS ITS SOURCE AS ONE LINE. *** (owner,
# 2026-10-13)
#
# tests/fixtures/debugger_linespoof_guest.lua reads its lines every way a
# script can -- debug.info "l" of a frame and of a function, a runtime error's
# and error()'s "chunk:line:", debug.traceback -- and loads a three-line chunk
# without a name (named after its source: [string "..."]).
#   - without --debugger: the real lines;
#   - with --debugger (line spoofing on by default): every line is 1, and the
#     chunk is named after its source with the newlines removed -- what the
#     one-line original of a formatted script reads -- while the debugger's
#     own watch still reports the real line (8);
#   - with xdebug.line_spoofing(false): exactly what it reads without the
#     debugger.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${SETUP}" setup_text)

function(run out_var)
    execute_process(
        COMMAND "${EXECUTABLE}" ${ARGN}
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 120
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${out_var}: the run failed (${result}):\n${stdout}\n${stderr}")
    endif()
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    string(REPLACE "${GUEST}" "GUEST" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(plain --executor "${GUEST}")
foreach(mode default off)
    string(REPLACE "LINESPOOF_MODE" "${mode}" text "${setup_text}")
    file(WRITE "${WORK_DIR}/setup_${mode}.luau" "${text}")
    run(out_${mode} --debugger "${WORK_DIR}/setup_${mode}.luau" --executor "${GUEST}")
endforeach()

set(expected_plain "currentline\t4
linedefined\t3
runtime error\tfalse\tGUEST:11: attempt to index nil with 'x'
error level 1\tfalse\tGUEST:14: up
chunk error\tfalse\t[string \"local a = 1...\"]:3: attempt to index nil with 'c'
chunk name\t[string \"local a = 1...\"]
traceback\ttb | GUEST:19
")
if(NOT plain STREQUAL expected_plain)
    message(FATAL_ERROR "without the debugger the guest must read its real lines:\n--- expected\n${expected_plain}--- got\n${plain}")
endif()

set(expected_default "currentline\t1
linedefined\t1
[watch] line\t8
runtime error\tfalse\tGUEST:1: attempt to index nil with 'x'
error level 1\tfalse\tGUEST:1: up
chunk error\tfalse\t[string \"local a = 1local b = nilreturn b.c\"]:1: attempt to index nil with 'c'
chunk name\t[string \"local a = 1local b = nilreturn b.c\"]
traceback\ttb | GUEST:1
[setup] spoofing\ttrue
")
if(NOT out_default STREQUAL expected_default)
    message(FATAL_ERROR "with the debugger (spoofing on) every line must be 1 and the chunk one line:\n--- expected\n${expected_default}--- got\n${out_default}")
endif()

string(REGEX REPLACE "\\[(setup|watch)\\][^\n]*\n" "" off_guest "${out_off}")
if(NOT off_guest STREQUAL plain)
    message(FATAL_ERROR "xdebug.line_spoofing(false) must give what the guest reads without the debugger:\n--- without\n${plain}--- off\n${out_off}")
endif()
if(NOT out_off MATCHES "\\[setup\\] was on\ttrue\n" OR NOT out_off MATCHES "\\[watch\\] line\t8\n")
    message(FATAL_ERROR "off: line_spoofing must report it was on, and the watch the real line:\n${out_off}")
endif()
message(STATUS "debugger line spoofing: the guest reads line 1 and one-line chunk names; the debugger and line_spoofing(false) read the real lines")
