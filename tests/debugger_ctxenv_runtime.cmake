# *** A WRITE THROUGH context.env MUST ACTUALLY TAKE EFFECT. ***
#
# A stop handler that does `context.env.print = nil` used to report success and
# change nothing: the guest went on calling print, and no error was raised
# anywhere. That is the worst shape of defect this host can have -- the write
# succeeds, reads back plausibly, and does nothing.
#
# TWO separate causes, and fixing either alone leaves it broken:
#
#   1. context.env was the RAW stopped->env table. This host keeps the globals
#      table EMPTY and puts the names in the genv/renv tables behind __index, so
#      assigning nil set it on a table that never held print while the read
#      still resolved through the metatable to the owner. Measured:
#      rawget(env,"print") is nil, env.print is a function, and the assignment
#      changed neither. It now hands out the same full-access proxy
#      xdebug.getfenv() uses, whose __newindex walks the chain to the owner.
#
#   2. Luau resolves a global into a constant slot once and LOP_GETIMPORT keeps
#      serving it while the environment is safeenv, so even a successful removal
#      stayed invisible to already-compiled call sites.
#
# *** THE SAME DEFECT EXISTED IN FOUR PLACES: *** getgenv(), getrenv(),
# xdebug.getfenv() and context.env. Every one hands a caller a live environment
# table, and every one has to do what Luau's own luaB_getfenv does.
#
# The target reports through warn, because print is what the handler removes; a
# target reporting through print could only pass while the removal failed.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED CALLBACK OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, CALLBACK, SOURCE and WORK_DIR are required")
endif()

foreach(_required SOURCE CALLBACK)
    if(NOT EXISTS "${${_required}}")
        message(FATAL_ERROR "${_required} does not exist:\n  ${${_required}}")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor --debugger "${CALLBACK}" "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr)

if(NOT result EQUAL 0)
    message(FATAL_ERROR "context.env run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

# An assert inside a handler is reported and the run still exits 0, so the
# markers have to be checked rather than the exit code.
if(stderr MATCHES "debugger callback error" OR stderr MATCHES "debugger setup error")
    message(FATAL_ERROR "context.env: the handler raised\n${stderr}")
endif()

# warn goes to stderr, print to stdout; search both.
set(both "${stdout}${stderr}")
function(require_output needle description)
    string(FIND "${both}" "${needle}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "context.env: ${description} (looked for '${needle}')\n${both}")
    endif()
endfunction()

require_output("HANDLER-DONE" "the handler did not run to completion")
require_output("TARGET-OK" "the target did not run to completion")

# The removal reached the table that owns the name AND the import cache was
# retired, so an already-compiled call site sees it.
require_output("TARGET print-callable=false" "removing print through context.env did nothing")

# ...and a name defined through it reaches the guest.
require_output("TARGET injected=yes" "a global defined through context.env did not reach the guest")

# The removed function must not have run. This is the assertion that fails
# loudest if only half the fix is present.
if(both MATCHES "should%-not%-appear")
    message(FATAL_ERROR
        "context.env: print still executed after being removed\n${both}")
endif()
