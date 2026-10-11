# *** FUNCTIONS AND LOOPS COME FROM REPEATED BLOCKS, NOT FROM CALL DEPTH. ***
#
# tests/fixtures/symbolic_repeat_guest.lua is a flat register VM: its virtual
# CALL pushes the return pc and moves the pc, and nothing else, so there is no
# Luau call -- no depth -- for any virtual call. symbolic.decompile(1) still has
# to find (owner, 2026-10-11):
#
#   - the function: one block of 24 instructions in the log four times. Two
#     calls have a jcc just before them; it stays above the call. Two calls are
#     back to back with no jcc between: two calls, not a loop.
#   - the loop: the same 24-instruction block three times, each split from the
#     next by the same jcc, fused into `repeat ... until` on that jcc.
#   - registers: one register file for the whole VM, so they are the VM's
#     state (globals), and what the function writes the code after it reads.
#
# The listing is then RUN, and has to print exactly what the program did.
# With minblock 30 -- over every block (24; 27 for a loop turn with its jcc,
# which at 25 is itself a function called three times) -- nothing is found,
# everything is unrolled, and the listing still runs the same.
#
# Last, a program that fills 200 registers: with no function to split the
# top level, it names more locals than a Luau function may have (200). Past
# 160 a scope's names are globals, so the listing still parses and runs.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED LOCALS_GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, LOCALS_GUEST, SETUP and WORK_DIR are required")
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
        message(FATAL_ERROR "run (${ARGN}) failed (${result})\n${stdout}\n${stderr}")
    endif()
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(plain --executor "${GUEST}")
if(NOT plain STREQUAL "out\t396\nout\t11\nout\t19\nresult\t19\n")
    message(FATAL_ERROR "the guest is not the program this test expects:\n${plain}")
endif()

foreach(block 20 30)
    string(REPLACE "MIN_BLOCK" "${block}" text "${setup_text}")
    file(WRITE "${WORK_DIR}/setup_${block}.luau" "${text}")
    file(REMOVE "${WORK_DIR}/workspace/decompiled.lua")
    run(traced --debugger "${WORK_DIR}/setup_${block}.luau" --executor "${GUEST}")
    string(FIND "${traced}" "[sym] listing begin" at)
    string(SUBSTRING "${traced}" 0 ${at} guest_output)
    if(NOT guest_output STREQUAL plain)
        message(FATAL_ERROR "minblock ${block}: the engine changed what the program did:\n${guest_output}")
    endif()
    file(READ "${WORK_DIR}/workspace/decompiled.lua" listing)
    string(REPLACE "\r\n" "\n" listing "${listing}")
    set(listing_${block} "${listing}")
    # the listing is a program, and it does what the obfuscated one did
    run(rerun "${WORK_DIR}/workspace/decompiled.lua")
    if(NOT rerun STREQUAL plain)
        message(FATAL_ERROR "minblock ${block}: the listing, run, prints something else:\n${rerun}\n--- listing ---\n${listing}")
    endif()
endforeach()

foreach(expected
        "1 function(s) and 1 loop(s)"
        "-- F1: 24 instructions, called 4 times\nfunction F1()\n\tR3 = R1 + R2\n"
        "\tR10 = R7 + R5\nend\n"
        # the jcc before the function's code stays above the call
        "-- jcc: the run went where not (R2 < R1) (the other side was not explored)\nF1()\nprint(\"out\", R10)\n"
        # back to back, no jcc between: two calls
        "R9 = R10 * R10\nF1()\nF1()\nprint(\"out\", R3)\n"
        # split by the jcc: a loop on its registers
        "-- loop: 3 iterations of the same 27 instructions, split by a jcc; it went on while R11 < R12\nrepeat\n\tR8 = R13 * R12\n"
        "\tR11 = R11 + R13\nuntil not (R11 < R12)\n")
    string(FIND "${listing_20}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "minblock 20: the listing is missing:\n${expected}\n--- listing ---\n${listing_20}")
    endif()
endforeach()

# over every block: nothing repeats enough, everything as it ran
string(FIND "${listing_30}" "0 function(s) and 0 loop(s)" found)
if(found EQUAL -1)
    message(FATAL_ERROR "minblock 30 still found something:\n${listing_30}")
endif()
string(REGEX MATCHALL "R10 = R7 \\+ R5" copies "${listing_30}")
list(LENGTH copies copy_count)
# (a local of the top level when nothing is a function: `R11 += R13`)
string(REGEX MATCHALL "R11 (\\+= R13|= R11 \\+ R13)" turns "${listing_30}")
list(LENGTH turns turn_count)
if(NOT copy_count EQUAL 4 OR NOT turn_count EQUAL 3)
    message(FATAL_ERROR "minblock 30: expected the function's code 4 times and the loop's 3 (got ${copy_count}, ${turn_count}):\n${listing_30}")
endif()
# 201 registers at the top level: 160 locals, the rest globals; it still runs
run(locals_plain --executor "${LOCALS_GUEST}")
string(REPLACE "MIN_BLOCK" "20" text "${setup_text}")
file(WRITE "${WORK_DIR}/setup_locals.luau" "${text}")
file(REMOVE "${WORK_DIR}/workspace/decompiled.lua")
run(locals_traced --debugger "${WORK_DIR}/setup_locals.luau" --executor "${LOCALS_GUEST}")
run(locals_rerun "${WORK_DIR}/workspace/decompiled.lua")
if(NOT locals_rerun STREQUAL locals_plain OR NOT locals_plain STREQUAL "sum\t20100\n")
    message(FATAL_ERROR "the 200-register listing, run, prints something else:\n${locals_rerun}\n--- expected ---\n${locals_plain}")
endif()
message(STATUS "symbolic repeat: a flat VM's function and loop are rebuilt from the log, and the listing runs as the program did")
