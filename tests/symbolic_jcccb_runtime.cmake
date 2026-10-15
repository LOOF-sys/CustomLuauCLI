# *** symbolic.jcc(LX, limit, cb_nested_max, jcc_nested_max, cb) AND symbolic.csymlist. ***
#
# tests/fixtures/symbolic_jcccb_guest.luau fails a key check on the run, so
# its program is on the side not taken: a loop longer than the configured 40
# instructions, then a symbolic jump of its own. Owner, 2026-10-11: the jcc
# callback is asked whenever the jcc handler is about to explore a symbolic
# jump's other side, as cb(context): true explores it as configured, false
# skips it, {limit, cb_nested_max, jcc_nested_max} explores it with those -- for that path and the
# jumps on it. symbolic.csymlist(LX, {from, to} | last) lists what was
# C-symbolized, from 0, each entry {address, string, bytearray, extra}.
#
#   plain  no callback: the side is cut at its limit, nothing of the program
#   true   the callback is asked (event jcc, the jump on context.jcc) and the
#          side is explored exactly as with no callback
#   false  nothing is explored
#   table  the callback finds the read of the key among the last instructions
#          C-symbolized and returns {5000, -1, 1}: the side runs to its end, the
#          callback is asked again on the path (level 1, the limits it gave),
#          and the program's own jump is explored inside it
#   invert the callback returns "!" for the key check: the RUN takes the other
#          side -- the guest prints what its program prints, not "invalid key"
#          -- neither side is explored, the jump's entry is `inverted` and the
#          listing says so; the program's own jump is asked about as usual
#   meta   (tests/fixtures/symbolic_jcccb_meta_guest.luau) "!" on a comparison
#          only an __lt metamethod decides: the negated comparison runs, the
#          metamethod with it, and the guest prints "not less" instead of "less"
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED META_GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, META_GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${SETUP}" setup_text)

set(asked "[callback] event=jcc kind=symbolic level=0 limit=40 cb_nested_max=-1 jcc_nested_max=-1 explore=taken\n")
set(cut "[explored] level=1 ended=limit instructions=41\n")
set(nothing "[listing] \"big\"\tfalse\n[listing] \"small\"\tfalse\n[listing] \"done\"\tfalse\n")
foreach(mode plain true false table invert meta)
    string(REPLACE "JCC_MODE" "${mode}" text "${setup_text}")
    file(WRITE "${WORK_DIR}/setup_${mode}.luau" "${text}")
    set(guest "${GUEST}")
    set(prints "invalid key\n")
    if(mode STREQUAL "invert")
        set(prints "big\t975\ndone\t975\n")
    elseif(mode STREQUAL "meta")
        set(guest "${META_GUEST}")
        set(prints "not less\n")
    endif()
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${WORK_DIR}/setup_${mode}.luau" --executor "${guest}"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err
        TIMEOUT 60
    )
    string(REPLACE "\r\n" "\n" out "${out}")
    if(NOT result EQUAL 0 OR err MATCHES "callback error" OR (NOT mode STREQUAL "invert" AND out MATCHES "big\t")
            OR (mode STREQUAL "invert" AND out MATCHES "invalid key") OR (mode STREQUAL "meta" AND out MATCHES "\nless\n"))
        message(FATAL_ERROR "${mode}: the run failed or changed (${result}):\n${out}\n${err}")
    endif()
    set(expected "[jcc]\ttrue\n" "[jcc bad callback]\tfalse\tsymbolic.jcc: the callback is a function" "${prints}")
    if(mode STREQUAL "invert" OR mode STREQUAL "meta")
        list(APPEND expected "[listing] inverted\ttrue\n[inverted]\tjcc\ttrue\n")
    elseif(out MATCHES "\\[inverted\\]")
        message(FATAL_ERROR "${mode}: a jump was inverted:\n${out}")
    endif()
    if(mode STREQUAL "plain")
        list(APPEND expected "${cut}" "${nothing}")
        if(out MATCHES "\\[callback\\]")
            message(FATAL_ERROR "plain: a callback was asked:\n${out}")
        endif()
    elseif(mode STREQUAL "true")
        list(APPEND expected "${asked}${cut}" "${nothing}")
    elseif(mode STREQUAL "false")
        list(APPEND expected "${asked}" "${nothing}")
        if(out MATCHES "\\[explored\\]")
            message(FATAL_ERROR "false: something was explored:\n${out}")
        endif()
    elseif(mode STREQUAL "invert")
        # the key check inverted, not explored; the program's own jump, now on
        # the run, asked about and explored as configured
        list(APPEND expected "${asked}[callback] key check: [1] GETTABLEKS\n${asked}[explored] level=1 ended=return")
        string(REGEX MATCHALL "\\[explored\\]" explored "${out}")
        list(LENGTH explored explored_count)
        if(NOT explored_count EQUAL 1)
            message(FATAL_ERROR "invert: expected the program's jump explored, and nothing else:\n${out}")
        endif()
    elseif(mode STREQUAL "meta")
        # a metamethod decides it: no side is known ahead (explore = nil)
        list(APPEND expected "[callback] event=jcc kind=symbolic level=0 limit=40 cb_nested_max=-1 jcc_nested_max=-1 explore=nil\n")
    else()
        list(APPEND expected
            "${asked}[callback] key check: [1] GETTABLEKS\n[callback] event=jcc kind=symbolic level=1 limit=5000 cb_nested_max=-1 jcc_nested_max=-1 explore=taken\n"
            "[listing] \"big\"\ttrue\n[listing] \"small\"\ttrue\n[listing] \"done\"\ttrue\n"
            "[csymlist]\ttrue\ttrue\n[csymlist last]\ttrue\ttrue\n[csymlist bad]\tfalse\tsymbolic.csymlist: expected 0 <= from <= to\n")
        # the program's own jump explored inside the path (level 2), and the
        # path itself run to the return, past the 40 it would have had
        if(NOT out MATCHES "\\[explored\\] level=2 ended=return instructions=[0-9]+\n\\[explored\\] level=1 ended=return instructions=([0-9]+)\n")
            message(FATAL_ERROR "table: the explorations are not the override's:\n${out}")
        endif()
        if(CMAKE_MATCH_1 LESS 41)
            message(FATAL_ERROR "table: the path ran ${CMAKE_MATCH_1} instructions, no more than the configured limit:\n${out}")
        endif()
    endif()
    foreach(piece IN LISTS expected)
        string(FIND "${out}" "${piece}" found)
        if(found EQUAL -1)
            message(FATAL_ERROR "${mode}: missing\n${piece}\n--- output ---\n${out}")
        endif()
    endforeach()
endforeach()
message(STATUS "symbolic jcc callback: true as configured, false skipped, {limit, cb_nested_max, jcc_nested_max} for the path and its jumps, \"!\" inverts the jump on the run; csymlist lists what was C-symbolized")
