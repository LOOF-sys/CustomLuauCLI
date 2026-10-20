# The debugger's registrations are every thread's (owner, 2026-10-18). Connected
# once, on the main thread, they fire on coroutines, nested coroutines,
# coroutine.wrap generators and scheduler tasks exactly as on the main thread;
# one connected from a callback on a coroutine is live everywhere, and one
# disconnected from another coroutine is gone everywhere. An error that ENDS a
# coroutine reaches the error monitor (threadended true; protected true, as the
# resume that ran it catches it), a body that is a C function included. The debugger's own code on a coroutine of
# its own is never reported.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURES OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURES and WORK_DIR are required")
endif()
foreach(_fixture debugger_threads_setup.luau debugger_threads_guest.lua)
    if(NOT EXISTS "${FIXTURES}/${_fixture}")
        message(FATAL_ERROR "fixture missing: ${FIXTURES}/${_fixture} (untracked in a fresh checkout?)")
    endif()
endforeach()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${FIXTURES}/debugger_threads_setup.luau" --roblox server ServerScriptService "${FIXTURES}/debugger_threads_guest.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 60
)
string(REPLACE "\r\n" "\n" stdout "${stdout}")
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the run failed (${result}):\n${stdout}\n${stderr}")
endif()
set(expected "call tag:main main=true same=true
call tag:coroutine main=false same=true
call tag:nested-wrap main=false same=true
error boom-coroutine main=false protected=true threadended=nil
call tag:wrap main=false same=true
call tag:spawn main=false same=true
error boom-uncaught main=false protected=true threadended=true
error boom-cfunction main=false protected=true threadended=true
connected late from main=false
late 1 main=false
late 2 main=true
disconnected late from main=false: true
call tag:defer main=false same=true
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "registrations across threads:\n--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
message(STATUS "debugger: one set of registrations, every thread")
