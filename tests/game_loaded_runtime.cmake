# *** THE GAME FINISHES LOADING 100 MS INTO THE SCRIPT. ***
#
# Offline the DataModel was loaded from the start and game.Loaded never fired,
# so `game.Loaded:Wait()` waited forever (owner, 2026-10-11: fire it after
# 100 ms of script execution, in --roblox and --executor). Now IsLoaded() is
# false at the start, Loaded fires about 100 ms in -- its handlers see
# IsLoaded() true -- and a script that only connects a handler and returns
# still sees it run.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURE and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${FIXTURE}" fixture)

foreach(mode wait connect)
    string(REPLACE "LOAD_MODE" "${mode}" text "${fixture}")
    file(WRITE "${WORK_DIR}/loaded_${mode}.luau" "${text}")
    foreach(host "--executor" "--roblox;local;Workspace")
        execute_process(
            COMMAND "${EXECUTABLE}" ${host} "${WORK_DIR}/loaded_${mode}.luau"
            WORKING_DIRECTORY "${WORK_DIR}"
            RESULT_VARIABLE result
            OUTPUT_VARIABLE stdout
            ERROR_VARIABLE stderr
            TIMEOUT 30
        )
        string(REPLACE "\r\n" "\n" stdout "${stdout}")
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "${mode} under ${host} failed (${result}):\n${stdout}\n${stderr}")
        endif()
        # Wait() is a connection made after the handler, and a signal runs its
        # connections last-connected first (measured on a client: Heartbeat
        # handlers 1,2,3,4 run 4,3,2,1)
        if(mode STREQUAL "wait")
            set(expected "at start\tfalse\nafter wait\ttrue\nhandler\ttrue\ttrue\n")
        else()
            set(expected "at start\tfalse\nhandler\ttrue\ttrue\n")
        endif()
        if(NOT stdout STREQUAL expected)
            message(FATAL_ERROR "${mode} under ${host}:\n${stdout}\n--- expected ---\n${expected}")
        endif()
    endforeach()
endforeach()
# A waiter the program closed before Loaded fired is dropped: resuming it
# printed "Roblox scheduler: cannot resume dead coroutine" (Luraph v15 did
# this once Loaded began to fire), which a client never does.
file(WRITE "${WORK_DIR}/closed_waiter.luau" "local co = coroutine.create(function() game.Loaded:Wait() print('never') end)\ncoroutine.resume(co)\ncoroutine.close(co)\nprint('closed', coroutine.status(co))\ntask.wait(0.3)\nprint('loaded', game:IsLoaded())\n")
execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/closed_waiter.luau"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 30
)
string(REPLACE "\r\n" "\n" stdout "${stdout}")
if(NOT result EQUAL 0 OR NOT stdout STREQUAL "closed\tdead\nloaded\ttrue\n" OR stderr MATCHES "cannot resume dead coroutine")
    message(FATAL_ERROR "a closed Loaded waiter (${result}):\n${stdout}\n${stderr}")
endif()
message(STATUS "game loaded: IsLoaded false at the start, Loaded fires about 100 ms in, under --executor and --roblox; a closed waiter is dropped")
