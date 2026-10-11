# *** NESTED VMs: ONE SYMBOLIC ENGINE PER VM LEVEL. ***
#
# tests/fixtures/symbolic_levels_guest.lua is a VM inside a VM: L1 (vm1, its
# register file R) runs a program that is itself an interpreter, L2, whose
# register file S is a table held in L1's R[2] and whose program prints 12 and
# 84. Owner, 2026-10-11: symbolic.vregs/vcontext(LX, ...) declare a level's
# context, LX one past the deepest making the next; each level has its own
# T-sym and C-sym and its own output, and symbolic.decompile(LX) writes that
# level's program. symbolic.csymcb(LX, cb) is a level's C-symbolic callback,
# cb(context, symbolic_data), called once an instruction's C-sym walks are
# done and before the history they used up goes. S lives in L1's context (R[2]),
# so the setup declares L2 from inside L1's callback, from the very vwrite that
# stores S there -- its container, its key and the value about to be stored.
#
#   - L1's output names only R and has the interpreter's dispatch jumps (27);
#     L2's names only S: its five writes, eight reads, its one jump and its
#     two prints. Nothing of either level's context is an event of the other.
#   - each callback got every entry its level made, in order, as text, as
#     bytes and as entry tables, with the standard context, and each event
#     with its pathway: every entry is on exactly one;
#   - real mode is a level's own;
#   - decompile(2) is the L2 program, and run, prints what the guest did.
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
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(plain --executor "${GUEST}")
if(NOT plain STREQUAL "12\n84\n")
    message(FATAL_ERROR "the guest is not the program this test expects:\n${plain}")
endif()

run(traced --debugger "${SETUP}" --executor "${GUEST}")
foreach(expected
        "[levels] L1 callback was\tnil\n[levels] at the start\t1\n"
        # levels are made in order, and every routine names its level
        "[levels] skip\tfalse\tsymbolic.vcontext: there is no level 3; the levels are 1..1, and 2 makes the next"
        "[levels] missing\tfalse\tsymbolic.stats: there is no level 2"
        "[levels] unnamed\tfalse\tsymbolic.stats: expected the VM level first"
        "[levels] bad callback\tfalse\tsymbolic.csymcb: expected (LX, callback)"
        "[levels] no level\tfalse\tsymbolic.csymcb: there is no level 2"
        # found in L1's vwrite R[2] := {}, before the store: declared from it
        "[levels] L2's register file, in L1's vwrite\tR[2]\tstored yet:\tfalse\n[levels] L2 callback was\tnil\n12\n84\n"
        "[levels] at the end\t2\n"
        "[L1] vread=238 vwrite=96 jcc=27 call=2 contexts=R\n"
        "[L2] vread=8 vwrite=5 jcc=1 call=2 contexts=S\n"
        "[cb L1] called=true all=true paths=true continuous=true consistent=true\n"
        "[cb L2] called=true all=true paths=true continuous=true consistent=true\n"
        # vmexit(2) was off; L1 stays symbolic, L2 is in real mode; vmenter(2)
        "[real]\tfalse\tfalse\ttrue\ttrue\n")
    string(FIND "${traced}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "the traced run is missing:\n${expected}\n--- output ---\n${traced}")
    endif()
endforeach()

file(READ "${WORK_DIR}/workspace/level2.lua" level2)
string(REPLACE "\r\n" "\n" level2 "${level2}")
set(program "local S1 = 5\nlocal S2 = 7\nlocal S3 = S1 + S2\n\nprint(S3)\nlocal S4 = S3 * S2\nlocal S5 = 100\n-- jcc: the run went where S4 < S5 (the other side was not explored)\nprint(S4)\n")
string(FIND "${level2}" "${program}" found)
if(found EQUAL -1)
    message(FATAL_ERROR "decompile(2) is not the L2 program:\n${level2}")
endif()
run(rerun "${WORK_DIR}/workspace/level2.lua")
if(NOT rerun STREQUAL plain)
    message(FATAL_ERROR "decompile(2), run, prints something else:\n${rerun}")
endif()
# L1's listing is the interpreter: its registers and its print, nothing of S
file(READ "${WORK_DIR}/workspace/level1.lua" level1)
if(NOT level1 MATCHES "R8\\(R15\\)" OR level1 MATCHES "S[0-9]")
    message(FATAL_ERROR "decompile(1) is not L1's program:\n${level1}")
endif()
message(STATUS "symbolic levels: L2 declared from L1's callback; each level's T-sym, events and listing are its own")
