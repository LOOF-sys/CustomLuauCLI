# *** THE DOCUMENTED COMPILE DEFAULTS, ASSERTED. ***
#
# docs/COMPILATION.md publishes a table of defaults. Nothing checked it, and it
# drifted: the `-O` row read `1` while `CompileSettings` has set
# `optimizationLevel = 2` -- and the prose two sections further down in the SAME
# file said `-O2`. The table contradicted its own document and a reader trusting
# it would expect locals and call sites the default run has already folded away.
#
# That is the shape of every documentation defect found in this codebase: an
# interface described one way and implemented another, with no test holding the
# two together. This file holds the mechanically checkable half.
#
# The observations below are BEHAVIOURAL, not readings of a settings header, so
# they fail if the default changes for any reason -- including a mode default
# quietly overriding it.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# -O2 folds a call to a known local closure, so a hook installed on it is not
# observed at that site. -O1 and -O0 do not fold, so the hook IS observed. That
# makes the optimisation level readable from Lua without any introspection API.
file(WRITE "${WORK_DIR}/opt.lua"
[==[
local function f() return "FOLDED" end
hookfunction(f, function() return "HOOKED" end)
print(f())
]==])

function(run_level flag expected what)
    execute_process(
        COMMAND "${EXECUTABLE}" --executor ${flag} "${WORK_DIR}/opt.lua"
        WORKING_DIRECTORY "${WORK_DIR}"
        OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
    if(NOT res EQUAL 0)
        message(FATAL_ERROR "run failed (${flag}): ${out}${err}")
    endif()
    if(NOT out MATCHES "${expected}")
        message(FATAL_ERROR
            "compile default drifted: ${what}\n"
            "  ran: --executor ${flag}\n  wanted: ${expected}\n  got: ${out}")
    endif()
endfunction()

# *** THE DEFAULT IS -O2, NOT LUAU'S -O1. *** Roblox compiles at -O2 and
# matching it takes priority over introspection fidelity.
run_level("" "FOLDED" "the -O default is no longer 2")
run_level("-O2" "FOLDED" "-O2 no longer folds a known local call")
run_level("-O1" "HOOKED" "-O1 unexpectedly folds")
run_level("-O0" "HOOKED" "-O0 unexpectedly folds")

# -g: the default drops local NAMES; --executor and --debugger raise it to -g2
# because both advertise name-based introspection that -g1 cannot serve.
file(WRITE "${WORK_DIR}/dbg.lua"
[==[
local function f()
    local zz = 1
    return tostring(debug.getlocal(1, 1))
end
print("NAME=" .. f())
]==])

execute_process(
    COMMAND "${EXECUTABLE}" "${WORK_DIR}/dbg.lua"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE plain ERROR_VARIABLE perr)
if(plain MATCHES "NAME=zz")
    message(FATAL_ERROR
        "the -g default appears to be 2: plain mode kept the local NAME, but "
        "COMPILATION.md documents -g1 as the default and -g1 drops names\n${plain}${perr}")
endif()

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/dbg.lua"
    WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE exec ERROR_VARIABLE eerr)
if(NOT exec MATCHES "NAME=zz")
    message(FATAL_ERROR
        "--executor no longer raises the debug default to -g2: the local name "
        "is gone, so debug.getlocals and context.locals cannot work\n${exec}${eerr}")
endif()
