# *** INSTANCE TRACING AND SC-SYMBOLIC EVENTS. *** (owner, 2026-10-16)
#
# tests/fixtures/symbolic_instances_guest.lua runs one block per rule; the
# setup reads what symbolic.decompile kept and left out:
#   - made in game: Instance.new with a parent in game, and a change to it,
#     are C-symbolic (no T-symbol in either)
#   - made out of game and never put there: its creation and changes are
#     SC-symbolic and never C-symbolized -- left out
#   - made out of game, changed, then parented into workspace: every SC event
#     about it is C-symbolized, in place; an instance under one that reaches
#     game too
#   - a function handed to an instance out of game (Connect) waits: never
#     simulated while it stays out; simulated once the instance reaches game,
#     its registration resurfacing where it was made (before what came after
#     it); a Connect on an instance in game is simulated at once; one whose
#     instance reaches game on another thread is still simulated, under its
#     own registration -- so 3 Connects in the listing, 5 asks of the
#     callbacks callback (with the hook and a task.spawn probe), each handed
#     a walk
#   - a vwrite that depends on an SC creation C-symbolizes it
#   - a query (FindFirstChild) is not an event, an effect in game (WaitForChild)
#     is; FireServer on a remote out of game is nothing
#   - hookfunction of an exported function is C-symbolic, its hook probed
#   - listings mark SC entries: some still shadows, some C-symbolized
# The control: the same run with symbolic.options(1, { instances = false })
# first -- none of the instance statements, and every Connect probed at once
# (one more ask: the Connect never parented).
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

function(instances_run name setup expected)
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${setup}" --executor "${GUEST}"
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
    if(NOT stdout STREQUAL expected)
        message(FATAL_ERROR "${name}:\n--- expected\n${expected}--- got\n${stdout}\n${stderr}")
    endif()
endfunction()

instances_run(traced "${SETUP}" "[made in game]\ttrue\ttrue
[never in game]\tfalse
[parented later]\ttrue\ttrue
[subtree]\ttrue\ttrue
[connects]\t3
[resurfaced in place]\ttrue
[depended on]\ttrue\ttrue
[query, effect]\tfalse\ttrue
[remote out of game]\tfalse\tfalse
[hook]\ttrue
[cross-thread]\ttrue
[asked]\t5\t5
[sc entries]\ttrue\ttrue
")

file(READ "${SETUP}" setup_text)
file(WRITE "${WORK_DIR}/off_setup.luau" "symbolic.options(1, { instances = false })\n${setup_text}")
instances_run(control "${WORK_DIR}/off_setup.luau" "[made in game]\tfalse\tfalse
[never in game]\tfalse
[parented later]\tfalse\tfalse
[subtree]\tfalse\tfalse
[connects]\t3
[resurfaced in place]\tfalse
[depended on]\tfalse\tfalse
[query, effect]\tfalse\tfalse
[remote out of game]\tfalse\tfalse
[hook]\ttrue
[cross-thread]\ttrue
[asked]\t6\t6
[sc entries]\tfalse\tfalse
")
message(STATUS "symbolic instances: C-symbolic in game, SC-symbolic out of it until it gets there or is depended on; the control has none of it")
