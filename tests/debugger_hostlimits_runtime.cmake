# *** THE HOST'S FRAMES ARE LEFT OUT OF LUAU'S CALL LIMITS. *** (owner,
# 2026-10-12; D5)
#
# tests/fixtures/debugger_hostlimits_guest.lua finds the depth at which Lua
# recursion overflows (N), then for k = -1..3 recurses to N - k and calls, at
# the bottom: a Lua function, math.floor, getfenv, debug.info, error and
# newproxy. Where each first overflows is what a loader probes to tell a
# debugger is there. It must be the same with no debugger, with the debugger's
# stealth wrappers (none), with the function, math.floor and newproxy hooked by
# the debugger (hook), with a calls monitor naming math.floor (watch), and with
# an error monitor whose handler goes 500 frames and 50 C calls deep at the
# bottom of every overflow (errmon) -- a handler that also must not overflow
# itself (the host's limit is 65,535).
#
# math.floor is a FASTCALL builtin: no frame without the debugger. A hook or a
# calls monitor on it makes that FASTCALL bail into a real call, whose frames
# must then be left out (hook and watch each failed "C floor 1=overflow"
# without it). newproxy is an ordinary C function: one frame, which a hook the
# debugger made must keep (it failed "1=ok" while the trampoline counted as the
# host's).
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURES OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURES and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${FIXTURES}/debugger_hostlimits_setup.luau" setup_text)

function(run out_var)
    execute_process(
        COMMAND "${EXECUTABLE}" ${ARGN}
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 300
    )
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${out_var}: the run failed (${result}):\n${stdout}\n${stderr}")
    endif()
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(plain --executor "${FIXTURES}/debugger_hostlimits_guest.lua")
if(NOT plain MATCHES "N\t[0-9]+\n" OR NOT plain MATCHES "lua g\t-1=overflow 0=overflow 1=overflow 2=ok 3=ok\n")
    message(FATAL_ERROR "the guest did not measure its limits:\n${plain}")
endif()
foreach(mode none hook watch errmon)
    string(REPLACE "HOSTLIMITS_MODE" "${mode}" text "${setup_text}")
    file(WRITE "${WORK_DIR}/setup_${mode}.luau" "${text}")
    run(out_${mode} --debugger "${WORK_DIR}/setup_${mode}.luau" --executor "${FIXTURES}/debugger_hostlimits_guest.lua")
    set(table "${out_${mode}}")
    string(REGEX REPLACE "\\[(errmon|hook|watch)\\][^\n]*\n" "" table "${table}")
    if(NOT table STREQUAL plain)
        message(FATAL_ERROR "${mode}: the guest's limits moved:\n--- without the debugger\n${plain}--- ${mode}\n${out_${mode}}")
    endif()
endforeach()
# A hook that never ran would pass the comparison above vacuously -- as it did
# while a calls monitor naming the setup's own rawlen (the debugger
# environment's copy, which the guest never calls) registered that copy.
if(NOT out_hook MATCHES "\\[hook\\]\ttrue\n")
    message(FATAL_ERROR "hook: the hooks on g, math.floor and newproxy did not all run:\n${out_hook}")
endif()
if(NOT out_watch MATCHES "\\[watch\\]\ttrue\n")
    message(FATAL_ERROR "watch: the calls monitor naming math.floor saw no call:\n${out_watch}")
endif()
if(NOT out_errmon MATCHES "\\[errmon\\]\ttrue\n")
    message(FATAL_ERROR "errmon: the handler at the bottom of the guest's overflow did not run 500 frames deep:\n${out_errmon}")
endif()
message(STATUS "debugger host limits: the guest overflows where it does without the debugger, hooks and handlers included")
