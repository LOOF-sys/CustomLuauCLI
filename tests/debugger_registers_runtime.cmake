# *** EVERY CONTEXT SAYS WHICH REGISTER EACH LOCAL IS IN. ***
# (owner, 2026-10-12: xdebug events and symbolic callbacks are all given a
# context; code works in locals, not registers, so each register has to be
# associated with its local for the host to see and modify the right one)
#
# What a context had: context.locals numbered as lua_getlocal numbers them --
# the order the compiler listed them, which is the order their scopes END, so
# inside a `do` block its local is local 1 and the first parameter local 2 --
# with no register; and context.registers with no name, plus the slots past
# the frame's own up to the top a step hook sets (LUA_MINSTACK past the
# stack's: 29 for a function of 7 registers), holding whatever was last there
# (the handler's own strings from earlier stops).
#
# tests/fixtures/debugger_registers_setup.luau stops on every instruction of
# f and checks each local names its register and that register names it back
# with the same value, that no register is past the frame's, and that a
# callbacks probe's context (the frame that handed the function over) is the
# same. Then it writes: a local through its record (its register reads the new
# value), a register through its record (its local does), a local from a
# coroutine of the handler's own, a write stop's `value` (its source register,
# local y), and a local record kept past its stop (which must change nothing:
# the frame is not its any more). The guest prints what it ended up with.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR OR NOT DEFINED FIXTURES)
    message(FATAL_ERROR "EXECUTABLE, WORK_DIR and FIXTURES are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${FIXTURES}/debugger_registers_setup.luau" --executor "${FIXTURES}/debugger_registers_guest.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
    TIMEOUT 120
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the run failed (${result}):\n${out}\n${err}")
endif()
if(err MATCHES "debugger callback error")
    message(FATAL_ERROR "a handler raised:\n${err}")
endif()
if(out MATCHES "\\[registers\\] FAIL")
    message(FATAL_ERROR "a check failed:\n${out}")
endif()

# x = 100 through its local, a = 50 through its register, b = 77 from a
# coroutine, y = 42 through the MARK_Y write stop's value; the kept x record's
# 999 reached nothing, so the return is 100 + 42
string(FIND "${out}" "RESULT s=142 k=14 z=13 x=100 a=50 b=77 y=42 n=100" found)
if(found EQUAL -1)
    message(FATAL_ERROR "the guest did not end with the values written:\n${out}")
endif()

string(REGEX MATCH "\\[registers\\] stops=([0-9]+) checked=([0-9]+)" report "${out}")
if(report STREQUAL "" OR CMAKE_MATCH_1 LESS 15 OR NOT CMAKE_MATCH_1 EQUAL CMAKE_MATCH_2)
    message(FATAL_ERROR "every stop in f must pass the pairing check (${report}):\n${out}")
endif()

foreach(check scoped local-to-register register-to-local stale-record-writes-nothing write-from-coroutine
        value-is-the-register callback-context)
    if(NOT out MATCHES "\\[registers\\] OK ${check}")
        message(FATAL_ERROR "${check} did not run:\n${out}")
    endif()
endforeach()
message(STATUS "${report}")
