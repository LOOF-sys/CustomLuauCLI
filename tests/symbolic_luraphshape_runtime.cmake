# *** A VM SHAPED LIKE LURAPH 14.7. ***
#
# tests/fixtures/symbolic_luraphshape_guest.lua is a toy VM with the four
# features of Luraph 14.7 that its devirtualization needed engine changes for:
#
#   1. Its virtual code patches its own code (an opcode it computes, a constant
#      it computes). `{ "code", ... }` declares the instruction and operand
#      arrays: a read of them is a constant, so the dispatcher never turns
#      symbolic on a patched opcode and a patched constant reads as itself.
#      The control run (no `code`) shows both going symbolic.
#   2. The vpc rule is on the wrapper F, which was already suspended in its
#      pcall(interpreter) when the engine was enabled: its activation must get
#      a frame serial of its own (it had 0, and its helper's `...` was then
#      taken for the activation's own arguments: `print(arg1)`).
#   3. A Lua helper packs call results as `return select("#", ...), {...}`:
#      the count it returned concrete stays concrete, so the copy loop on it
#      is not a symbolic jump.
#   4. A virtual function reached twice as a metamethod (`__index = F`) from
#      the same place is two activations, not one with a statement after its
#      `return` (which did not parse).
#   5. options({ only = {...} }) keeps every other virtual function out of the
#      events (Luraph's runtime helpers, in practice).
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

function(listing_of out_var traced)
    string(FIND "${traced}" "[sym] listing begin\n" begin)
    string(FIND "${traced}" "[sym] listing end" end)
    if(begin LESS 0 OR end LESS 0)
        message(FATAL_ERROR "no listing in:\n${traced}")
    endif()
    math(EXPR begin "${begin} + 20")
    math(EXPR length "${end} - ${begin}")
    string(SUBSTRING "${traced}" ${begin} ${length} listing)
    set(${out_var} "${listing}" PARENT_SCOPE)
endfunction()

file(READ "${SETUP}" setup_text)
string(REPLACE "ONLY_MAIN" "false" all_functions "${setup_text}")
string(REPLACE "ONLY_MAIN" "true" only_main "${setup_text}")
string(REPLACE "DECLARE_CODE" "true" with_code "${all_functions}")
string(REPLACE "DECLARE_CODE" "false" without_code "${all_functions}")
string(REPLACE "DECLARE_CODE" "true" with_only "${only_main}")
file(WRITE "${WORK_DIR}/setup_code.luau" "${with_code}")
file(WRITE "${WORK_DIR}/setup_control.luau" "${without_code}")
file(WRITE "${WORK_DIR}/setup_only.luau" "${with_only}")

run(plain --executor "${GUEST}")
run(traced --debugger "${WORK_DIR}/setup_code.luau" --executor "${GUEST}")
# the listing (writefile roots at the working directory's workspace) parses
run(parsed --decompile "${WORK_DIR}/workspace/decompiled.lua")
run(control --debugger "${WORK_DIR}/setup_control.luau" --executor "${GUEST}")
run(only --debugger "${WORK_DIR}/setup_only.luau" --executor "${GUEST}")

# the program does exactly what it does without the debugger
string(FIND "${traced}" "[fend]" at)
string(SUBSTRING "${traced}" 0 ${at} guest_output)
if(NOT guest_output STREQUAL plain)
    message(FATAL_ERROR "the engine changed what the program did:\n${plain}\n---\n${guest_output}")
endif()

listing_of(listing "${traced}")
listing_of(control_listing "${control}")

foreach(expected
        # 1. the constant the program computed and patched in reads as itself
        "local Stk8 = 42\n"
        # 2. and 3. print(tostring(7)): the call's result, through the packer
        "Stk9 = Stk9(Stk10)\n"
        "local Stk12 = Stk9\n"
        "Stk11(Stk12)\n"
        # the virtual return is F's `return unpack(stk, a, b)`; the run goes
        # on past it, so it is a comment
        "-- returns Stk15, Stk16\n"
        # 4. double, twice through the host: both runs, each with its return
        # (it was once one activation with a statement after its `return`)
        "Stk1 = 4\nStk2 = Stk1 + Stk1\n-- returns Stk2\n"
        "Stk1 = 5\nStk2 = Stk1 + Stk1\n-- returns Stk2\n")
    string(FIND "${listing}" "${expected}" found)
    if(found LESS 0)
        message(FATAL_ERROR "missing from the listing: ${expected}\n${listing}")
    endif()
endforeach()
foreach(absent
        # 1. and 3.: no jump turned symbolic -- not the dispatch on a patched
        # opcode, not the copy loop on a result count
        "the run went where"
        # 2.: the packer's `...` is not the activation's argument
        "arg1")
    string(FIND "${listing}" "${absent}" found)
    if(NOT found LESS 0)
        message(FATAL_ERROR "should not be in the listing: ${absent}\n${listing}")
    endif()
endforeach()

# the control: without `code`, the patched opcode makes dispatch symbolic and
# the patched constant is the register it was computed in
foreach(expected
        "the run went where Stk3 == 1 "
        "local Stk8 = Stk6\n")
    string(FIND "${control_listing}" "${expected}" found)
    if(found LESS 0)
        message(FATAL_ERROR "missing from the control listing: ${expected}\n${control_listing}")
    endif()
endforeach()

# 5. options({ only = { main } }): main's statements as before, double's none --
# its two activations are tracked (its result still reaches main's return) but
# make no event of their own
listing_of(only_listing "${only}")
foreach(expected
        "local Stk8 = 42
"
        "Stk11(Stk12)
"
        "-- returns Stk15, Stk16
")
    string(FIND "${only_listing}" "${expected}" found)
    if(found LESS 0)
        message(FATAL_ERROR "missing from the only = { main } listing: ${expected}
${only_listing}")
    endif()
endforeach()
string(FIND "${only_listing}" "Stk1 = 4" found)
if(NOT found LESS 0)
    message(FATAL_ERROR "only = { main } still lists another virtual function's statements:
${only_listing}")
endif()
