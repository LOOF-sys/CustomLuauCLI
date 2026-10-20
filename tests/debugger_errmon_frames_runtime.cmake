# *** AN ERROR MONITOR'S HANDLER MAY GROW THE THREAD IT STOPPED. *** (owner,
# 2026-10-12; D7)
#
# An error a pcall catches on a thread run by lua_resume is handed to the
# monitor by Luau's resume_finish, which had already found the pcall's frame by
# its address. A handler that goes deep enough reallocates the thread's
# call-frame array, and the frame address pointed into the freed one: the
# thread's running frame became garbage. Without the fix this guest stopped
# silently after the first caught error (the program printed nothing more, and
# the run still ended 0); in Infinite Yield's chat/spam commands the next walk
# of that thread's frames crashed in strlen or lua_getinfo. Every pcall must
# return what it returns without the debugger, the coroutine too.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURES OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURES and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${FIXTURES}/debugger_errmon_frames_setup.luau" --executor "${FIXTURES}/debugger_errmon_frames_guest.lua"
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
# Six stops: the five top-level errors and the one inside the coroutine. The
# registrations are every thread's (owner, 2026-10-18); this used to say 5,
# because a coroutine was a blind spot for a monitor connected on the main
# thread -- and the deep handler now also runs on the coroutine's stack.
set(expected "caught\tfalse:boom 1,false:boom 2,false:boom 3,false:boom 4,false:boom 5
co\ttrue\tfalse\tinner
co\ttrue\tdone
traceback lines\t1
[stops]\t6
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "error monitor with a deep handler:\n--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
message(STATUS "debugger error monitor: a handler that grows the stopped thread leaves it whole")
