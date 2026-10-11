# *** EVERY symbolic.* ROUTINE DOES WHAT docs/DEBUGGER.md ("Symbolic execution") SAYS. ***
#
# tests/fixtures/symbolic_api_setup.luau drives the API against
# symbolic_api_guest.luau and prints "[api] <check> <value>" lines; each is
# compared here against the value the documentation promises. The guest's own
# output must match a run without the debugger.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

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
        message(FATAL_ERROR "run (${ARGN}) failed (${result})\n${stdout}\n${stderr}")
    endif()
    string(FIND "${stderr}" "debugger callback error" callback_error)
    if(NOT callback_error EQUAL -1)
        message(FATAL_ERROR "a setup handler raised:\n${stderr}\n${stdout}")
    endif()
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(plain --executor "${GUEST}")
run(debugged --debugger "${SETUP}" --executor "${GUEST}")

string(REGEX REPLACE "\\[api\\][^\n]*\n" "" guest_output "${debugged}")
if(NOT guest_output STREQUAL plain)
    message(FATAL_ERROR "the symbolic engine changed what the program did:\n${plain}\n---\n${guest_output}")
endif()

set(expected
    "options.moves false"
    "options.maxexplorations 50"
    "vregs.buffer "
    "vregs.slot "
    "vregs_update "
    "symjcc.symbolic true"
    "jcc.request true"
    "symbolize.seq true"
    "jcc.events true"
    "symjcc.events true"
    "stats.enabled true"
    "stats.symbolized true"
    "label.Mem[0]:u32 true"
    "label.Mem[4]:u32 true"
    "label.Scratch true"
    "label.Slot true"
    "label.Acc true"
    "label.R[1] true"
    "kind.vwrite true"
    "kind.vread true"
    "kind.origin true"
    "kind.jcc true"
    "bytes.length true"
    "speculative.entries true"
    "explored.ended return"
    "explored.trace true"
    "decompile.mem true"
    "decompile.speculative true"
    "decompile.parses true"
    "decompile.compile true"
    "assemble.removed true"
    "forget 1"
    "clear 0")
foreach(line IN LISTS expected)
    string(FIND "${debugged}" "[api] ${line}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "expected '[api] ${line}' in:\n${debugged}")
    endif()
endforeach()
list(LENGTH expected count)
message(STATUS "symbolic api: ${count} checks hold; the guest's output is unchanged")
