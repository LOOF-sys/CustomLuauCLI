# *** A T-SYMBOL'S LIMITS: symbolic.options tsym_transfers / tsym_csymlimit
# AND symbolic.tsym_status. *** (owner, 2026-10-12)
#
# tests/fixtures/symbolic_tsymlimits_guest.luau reads V.a (a C-symbolic read:
# a fresh T-symbol), branches on it, derives b, c, d from it one after the
# other and e from it again, prints d, e and a three times, then reads V.a
# again and prints f + 1, then stores f in a table, loads it back as g and
# prints g + 1. Which prints are C-symbolic events says what the limits did:
#   none       every print: 15,17,18,19,20,22,26
#   transfers  tsym_transfers = 2: a gives one to b, b one to c, and c has
#              none left for d, so d is no T-symbol (no 15); e takes a's
#              second. Passing a value to print moves it (MOVE) and moving is
#              no transfer, so a's prints stay events; the second read of V.a
#              is fresh (22), and storing it and loading it back moves it too:
#              g is f, with the transfer f + 1 left it (26).
#   csym       tsym_csymlimit = 2: the branch and print(a1) use up a's two
#              events, so print(a2) and print(a3) are none (19, 20 gone);
#              what was made from a carries the events it had left.
#   jcc        tsym_transfers = 2 with autojcc: the explored side of the
#              branch spends a's transfers (z = a + 5, then b on the path)
#              and is put back -- the run's own events are the transfers
#              mode's, and the path's are speculative ones beside them
#              (10, then the rest of the function as the path ran it).
#   status     tsym_transfers = 3: tsym_status reads a's limits (no event
#              limit, 3 transfers), sets its transfers to 0 (nothing made
#              from a is a T-symbol), then its events to 1 (print(a1) uses it
#              up). A container with no T-symbol gives nil, a buffer is
#              refused, a negative limit is refused.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURES OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURES and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${FIXTURES}/symbolic_tsymlimits_setup.luau" setup_text)

foreach(mode none transfers csym jcc status)
    string(REPLACE "LIMITS_MODE" "${mode}" text "${setup_text}")
    file(WRITE "${WORK_DIR}/setup_${mode}.luau" "${text}")
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${WORK_DIR}/setup_${mode}.luau" --executor "${FIXTURES}/symbolic_tsymlimits_guest.luau"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
        TIMEOUT 60
    )
    string(REPLACE "\r\n" "\n" out "${out}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${mode}: the run failed (${result}):\n${out}\n${err}")
    endif()
    # (a handler's own lines can fall between the program's)
    foreach(line "d\t7" "e\t8" "a1\t4" "a2\t4" "a3\t4" "f\t5" "g\t5")
        if(NOT out MATCHES "\n${line}\n")
            message(FATAL_ERROR "${mode}: the program did not print ${line}:\n${out}\n${err}")
        endif()
    endforeach()
    if(NOT out MATCHES "\\[bad option\\]\tfalse\t[^\n]*tsym_transfers is a whole number >= 0")
        message(FATAL_ERROR "${mode}: a negative tsym_transfers was taken:\n${out}")
    endif()
    if(mode STREQUAL "none")
        set(events "15,17,18,19,20,22,26")
        set(options "transfers=0 csym=0")
        set(states "false")
    elseif(mode STREQUAL "transfers")
        set(events "17,18,19,20,22,26")
        set(options "transfers=2 csym=0")
        set(states "true")
    elseif(mode STREQUAL "csym")
        set(events "15,17,18,22,26")
        set(options "transfers=0 csym=2")
        set(states "true")
    elseif(mode STREQUAL "jcc")
        set(events "10,17,18,18,19,19,20,20,22,22,26,26")
        set(options "transfers=2 csym=0")
        set(states "true")
    else()
        set(events "18,22,26")
        set(options "transfers=3 csym=0")
        set(states "true")
        foreach(check "\\[status a\\]\tinf/3\n" "\\[status set\\]\tinf/0\tinf\t0\n" "\\[status b\\]\tnil\n"
                "\\[status buffer\\]\tfalse\t[^\n]*a buffer's bytes keep history"
                "\\[status bad\\]\tfalse\t[^\n]*tsym_csymlimit is a count >= 0" "\\[status events\\]\t1/0\n")
            if(NOT out MATCHES "${check}")
                message(FATAL_ERROR "status: expected ${check}:\n${out}")
            endif()
        endforeach()
    endif()
    if(NOT out MATCHES "\\[options\\] ${options}\n")
        message(FATAL_ERROR "${mode}: expected [options] ${options}:\n${out}")
    endif()
    if(NOT out MATCHES "\\[events\\] ${events}\n")
        message(FATAL_ERROR "${mode}: expected [events] ${events}:\n${out}")
    endif()
    if(NOT out MATCHES "\\[tsymstates\\]\t${states}\n")
        message(FATAL_ERROR "${mode}: expected [tsymstates] ${states}:\n${out}")
    endif()
endforeach()
message(STATUS "symbolic tsym limits: transfers, event limits, a fresh vread, rollback on a path, tsym_status")
