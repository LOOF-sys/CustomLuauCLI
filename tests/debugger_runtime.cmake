if(NOT DEFINED EXECUTABLE OR NOT DEFINED CALLBACK OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, CALLBACK, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor --debugger "${CALLBACK}" "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)

if(NOT result EQUAL 0)
    message(FATAL_ERROR "debugger run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

function(require_output needle description)
    string(FIND "${stdout}" "${needle}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "debugger: ${description} (looked for '${needle}')\n${stdout}\n${stderr}")
    endif()
endfunction()

# The target asserts its own invariants and only reaches this if they all held.
require_output("debugger-target-ok" "target did not run to completion")

# Every watch kind must have produced a stop.
require_output("STOP kind=table event=write" "no table write stop")
require_output("STOP kind=table event=read" "no table read stop")
require_output("STOP kind=variable event=write" "no local write stop")
require_output("STOP kind=global event=write" "no global write stop")
require_output("STOP kind=buffer event=write" "no buffer write stop")
require_output("STOP kind=instance event=write" "no instance write stop")
require_output("STOP kind=line event=execute" "no execution breakpoint stop")

# Writes through `context` must reach the interrupted thread.
require_output("LOCAL-WRITTEN" "callback did not rewrite the local")
require_output("LOCAL-APPLIED" "the local rewrite did not reach the program")
require_output("VALUE-INTERCEPTED" "callback did not intercept the pending store")
require_output("VALUE-APPLIED" "the intercepted store did not reach the table")

# A function that has returned still answers for its declared locals through
# context.getlocals, which reports names; debug.getlocals reports values and so
# has none. The two are deliberately different shapes.
require_output("DECLARED-LOCALS-AGREE" "context.getlocals disagreed with debug.getlocals on a returned function")

# context.fn and context.stacklevel must agree for both stop shapes: an
# instance stop is raised from a C accessor and sits one level deeper than an
# instruction stop.
require_output("FN-MATCH table" "context.fn disagreed with stacklevel on an instruction stop")
require_output("FN-MATCH instance" "context.fn disagreed with stacklevel on an accessor stop")

# The context is numbered from the stopped Lua frame, including for accessor
# stops where level 0 is the C frame.
require_output("FRAME-ALIGNED table" "frames[1] did not match context.line on an instruction stop")
require_output("FRAME-ALIGNED instance" "frames[1] did not match context.line on an accessor stop")

# A coroutine has its own session, so the parent's watch must not have followed
# it. The inner table is named differently on purpose.
string(FIND "${stdout}" "key=value" leaked)
if(NOT leaked EQUAL -1)
    message(FATAL_ERROR "debugger: a parent thread's watch fired inside a coroutine\n${stdout}")
endif()

message(STATUS "debugger regression passed")
