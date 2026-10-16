# *** xdebug.fire_signal: THE ENGINE FIRES A SIGNAL, AND THE ENGINE SEES IT. ***
# (owner, 2026-10-14)
#
# tests/fixtures/debugger_firesignal_guest.lua connects a handler to a
# BindableEvent's Event and to a Part's GetPropertyChangedSignal("Name"),
# parks a thread in Event:Wait(), and fires none of them. From a calls monitor
# on task.wait -- a debugger callback -- the setup fires both with
# xdebug.fire_signal, with R declared virtual context.
#
#   - a value that is not an RBXScriptSignal (an Instance, nothing) is an error
#     naming what was given
#   - the fire waits for the scheduler's next step: nothing has run when the
#     callback returns (R[1] still 0)
#   - then the parked Wait() wakes with the arguments, and the handler runs
#     with them on a thread of its own (debug.info(2, "f") is nil); a signal
#     fired with no arguments passes none
#   - the engine sees the handler: its write to R and its print are listed.
#     The executor's firesignal, called from the same callback, runs the
#     handler at once inside the callback, and the engine lists nothing of it
#     (checked when this test was written: [engine saw the handler] false).
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${SETUP}" --executor "${GUEST}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 120
)
string(REPLACE "\r\n" "\n" stdout "${stdout}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the run failed (${result}):\n${stdout}\n${stderr}")
endif()
set(expected "[bad]\tfalse\txdebug.fire_signal: expected an RBXScriptSignal, got Instance
[bad]\tfalse\txdebug.fire_signal: expected an RBXScriptSignal, got no value
[queued]\t0
waited\t1\tfired
handler\t42\tfired\ttrue
name signal\t0
guest done\t42
[engine saw the handler]\ttrue
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
message(STATUS "debugger fire_signal: fired at the scheduler's next step, every handler on its own thread, seen by the engine")
