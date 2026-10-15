# *** symbolic.vip: A VIRTUAL JUMP NO CONDITIONAL JUMP MAKES. *** (owner,
# 2026-10-14)
#
# tests/fixtures/symbolic_vip_guest.lua is a toy VM whose JLT computes its
# destination -- a subtraction, a shift and a two-entry jump table -- so no Luau
# conditional jump sees its registers; JEQ is an ordinary `if`. The setup makes
# R virtual context and names the local `vip` with symbolic.vip(LX, location,
# 60, -1, -1, NEST, callback):
#   ignore    every write is put to the callback (49 of them: 24 in the first
#             run, 25 in the second, whose `local vip = 1` is one), which
#             returns "ignore_jcc": nothing is explored. The first JLT write is
#             a C-symbolic event whose output is the callback: symbolic_data is
#             what csymcb gets for one event (strings, bytes, code, entries,
#             events), the write first, register_history its pathway (the same
#             tables), every index naming what it says, the locals named; what
#             the rshift call and a vread already used is linked by seq, not
#             walked. What a callback was handed is used up: no entry of the
#             run is handed twice, and each of the 26 increments is one entry,
#             the ADDK from the previous value. Bad arguments raise.
#   explore6  the first JLT write (VIP = 4) is explored with VIP = 6: the path
#             runs JEQ (R[1] ~= R[3] there), falls to `R1 = 99` and returns --
#             the listing has it under `if not (R[1] >= R[3]) then`.
#   explore4  the control: the same write explored with what the run wrote
#             loops instead -- no RETURN in its trace, no `R[1] = 99`.
#   nest      every JLT write explored with VIP = 5 while its level < 3:
#             vip_nested_max -1 asks only the run's writes, 1 also those on the
#             first paths, 0 (no limit) as deep as the callback goes.
#   jccvip    symbolic.jcc(1, 80, -1, -1, VIP_JCCVIP): the writes on a jump's
#             explored side are asked only with its vip_nested_max >= 0.
#   off       a limit of 0 is off: symbolic.jcc(1, 0, ..., cb) never asks cb,
#             and symbolic.vip(1, location, 0) between the runs stops it.
# The program's own output is unchanged in every mode.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${SETUP}" setup_text)

function(vip_run name mode nest jccvip)
    string(REPLACE "VIP_MODE" "\"${mode}\"" text "${setup_text}")
    string(REPLACE "VIP_NEST" "${nest}" text "${text}")
    string(REPLACE "VIP_JCCVIP" "${jccvip}" text "${text}")
    file(WRITE "${WORK_DIR}/setup_${name}.luau" "${text}")
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${WORK_DIR}/setup_${name}.luau" --executor "${GUEST}"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 120
    )
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${name}: the run failed (${result}):\n${stdout}\n${stderr}")
    endif()
    if(NOT stdout MATCHES "first\t10\n" OR NOT stdout MATCHES "second\t10\n")
        message(FATAL_ERROR "${name}: the program's output changed:\n${stdout}")
    endif()
    string(REGEX REPLACE "(first|second)\t10\n" "" got "${stdout}")
    set(got_${name} "${got}" PARENT_SCOPE)
endfunction()

function(expect name expected)
    if(NOT got_${name} STREQUAL expected)
        message(FATAL_ERROR "${name}:\n--- expected\n${expected}--- got\n${got_${name}}")
    endif()
endfunction()

set(removed "[remove]\ttrue\tfalse\ttrue\n")

vip_run(ignore ignore -1 -1)
expect(ignore "[limit-1]\tfalse\tsymbolic.vip: execute_limit is a number of instructions (0 turns it off), not -1: a path's instructions are never unlimited
[nest-2]\tfalse\tsymbolic.vip: jcc_nested_max is -1 (none), 0 (no limit) or a number of levels, not -2
[nocb]\tfalse\tsymbolic.vip: the callback (argument 7) is missing
[jcc-2]\tfalse\tsymbolic.jcc: cb_nested_max is -1 (none), 0 (no limit) or a number of levels, not -2
[vip]\ttrue
[ctx]\tvip\t4\t5\tregister\t60\t-1\t-1\t-1\t0\tfalse
[write]\tGETTABLE\tvip\tload\tsurfaced\ttrue
[names]\tbelow ins targets vip
[used]\tbelow ins
[consistent]\ttrue
[stats]\t49\t49\t0\t49\t0
[handed]\t0\t26
[levels]\t0
[99]\tfalse
${removed}")

set(path6 "-- virtual jump: the VIP set to 6 (the run wrote 4), up to the limit; ended: return after 36 instruction(s)")
vip_run(explore6 explore6 -1 -1)
expect(explore6 "[vip]\ttrue
[stats]\t49\t49\t1\t49\t0
[handed]\t0\t26
[levels]\t0
[explored]\tvip\t1\treturn\ttrue
[listing]\t${path6}
[listing]\tif not (R[1] >= R[3]) then
[99]\ttrue
${removed}")
# the path itself, as the listing has it
string(REPLACE "VIP_MODE" "\"explore6\"" listing_setup "${setup_text}")
string(REPLACE "VIP_NEST" "-1" listing_setup "${listing_setup}")
string(REPLACE "VIP_JCCVIP" "-1" listing_setup "${listing_setup}")
string(APPEND listing_setup "\nxdebug.fend(function() writefile(\"listing.lua\", symbolic.decompile(1)[1]) end)\n")
file(WRITE "${WORK_DIR}/listing_setup.luau" "${listing_setup}")
execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${WORK_DIR}/listing_setup.luau" --executor "${GUEST}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_QUIET
    ERROR_VARIABLE stderr
    TIMEOUT 120
)
file(READ "${WORK_DIR}/workspace/listing.lua" listing)
string(REPLACE "\r\n" "\n" listing "${listing}")
string(FIND "${listing}" "${path6}\nif not (R[1] >= R[3]) then\n\t-- jcc: the run went where R[1] ~= R[3] (the other side was not explored)\n\tR[1] = 99\n\treturn R[1]\nend\n" at)
if(at EQUAL -1)
    message(FATAL_ERROR "explore6: the listing does not have the path under its condition:\n${listing}\n${stderr}")
endif()

vip_run(explore4 explore4 -1 -1)
expect(explore4 "[vip]\ttrue
[stats]\t49\t49\t1\t49\t0
[handed]\t0\t26
[levels]\t0
[explored]\tvip\t1\tlimit\tfalse
[listing]\t-- virtual jump: the VIP set to 4 (the run wrote 4), up to the limit; ended: limit after 61 instruction(s)
[listing]\tif not (R[1] >= R[3]) then
[99]\tfalse
${removed}")

vip_run(nest_none nest -1 -1)
expect(nest_none "[vip]\ttrue
[stats]\t49\t49\t1\t49\t0
[handed]\t0\t26
[levels]\t0
[explored]\tvip\t1\tlimit\tfalse
[listing]\t-- virtual jump: the VIP set to 5 (the run wrote 4), up to the limit; ended: limit after 61 instruction(s)
[listing]\tif not (level 0) then
[99]\tfalse
${removed}")

vip_run(nest_one nest 1 -1)
if(NOT got_nest_one MATCHES "\\[stats\\]\t52\t52\t3\t52\t3\n\\[handed\\]\t0\t26\n\\[levels\\]\t0 1\n\\[explored\\]\tvip\t2\tlimit\tfalse\n\\[explored\\]\tvip\t2\tlimit\tfalse\n\\[explored\\]\tvip\t1\tlimit\tfalse\n")
    message(FATAL_ERROR "nest_one: vip_nested_max 1 asks the first paths' writes, and no deeper:\n${got_nest_one}")
endif()

vip_run(nest_unlimited nest 0 -1)
if(NOT got_nest_unlimited MATCHES "\\[stats\\]\t70\t70\t7\t70\t21\n\\[handed\\]\t0\t26\n\\[levels\\]\t0 1 2 3\n")
    message(FATAL_ERROR "nest_unlimited: vip_nested_max 0 is no limit -- as deep as the callback goes:\n${got_nest_unlimited}")
endif()

vip_run(jcc_none jccvip -1 -1)
expect(jcc_none "[jcc]\ttrue
[options]\t-1\t-1\t-1
[vip]\ttrue
[stats]\t49\t49\t0\t49\t0
[handed]\t0\t26
[levels]\t0
[99]\tfalse
${removed}")

vip_run(jcc_one jccvip -1 1)
if(NOT got_jcc_one MATCHES "\\[options\\]\t-1\t-1\t1\n" OR NOT got_jcc_one MATCHES "\\[stats\\]\t[0-9]+\t[0-9]+\t0\t[0-9]+\t[1-9][0-9]*\n")
    message(FATAL_ERROR "jcc_one: with symbolic.jcc's vip_nested_max 1 the writes on a jump's side are asked:\n${got_jcc_one}")
endif()
# a limit of 0 is off: symbolic.jcc's callback is never asked, and the VIP
# given 0 between the runs is asked only in the first (24 writes)
vip_run(off off -1 -1)
expect(off "[jcc0]\ttrue
[vip]\ttrue
[vip0]\ttrue\tfalse
[off]\t24\t0\ttrue
")
message(STATUS "symbolic vip: every write to the VIP goes to the callback with its register history; {value, condition} explores it as `if not (condition)`; -1/0/n nesting")
