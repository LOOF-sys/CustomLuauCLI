if(NOT DEFINED EXECUTABLE OR NOT DEFINED CALLBACK OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, CALLBACK, SOURCE, and WORK_DIR are required")
endif()


# A missing fixture otherwise fails with NO output at all -- ctest reports the test
# red and prints four blank lines, which is indistinguishable from a real
# regression. These files are referenced by CMakeLists.txt; if any are untracked
# and a clean checkout drops them, this message is what tells you so.
foreach(_required SOURCE  CALLBACK)
    if(DEFINED ${_required} AND NOT EXISTS "${${_required}}")
        message(FATAL_ERROR
            "${_required} does not exist:
  ${${_required}}
"
            "This test's fixture is missing. If this is a fresh checkout, the file "
            "is referenced by CMakeLists.txt but may not be tracked by git.")
    endif()
endforeach()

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

# The setup script ran once and registered its handlers.
require_output("SETUP-DONE" "setup script did not run")

# A global "access" watch stops on both write and read.
require_output("STOP kind=global reason=write name=smokeGlobal" "no global write stop")
require_output("STOP kind=global reason=read name=smokeGlobal" "no global read stop")

# The error monitor fires even for an error swallowed by pcall.
require_output("ERROR reason=error message=caught error" "error monitor did not fire under pcall")

# Writing through `context` reaches the interrupted thread.
require_output("VALUE-INTERCEPTED" "callback did not intercept the store")
require_output("VALUE-APPLIED" "the intercepted store did not reach the global")

# The context carries the stopped frame's constants and running env.
require_output("HAS-CONSTANTS write" "context did not carry constants")
require_output("HAS-ENV write" "context did not carry the running env")

# context.fn agrees with context.stacklevel, and frames are numbered from the
# stopped Lua frame.
require_output("FN-MATCH global" "context.fn disagreed with stacklevel")
require_output("FRAME-ALIGNED global" "frames[1] did not match context.line")

# A coroutine has its own session, so the parent's watch must not have followed
# it. The inner table is named differently on purpose.
string(FIND "${stdout}" "key=value" leaked)
if(NOT leaked EQUAL -1)
    message(FATAL_ERROR "debugger: a parent thread's watch fired inside a coroutine\n${stdout}")
endif()

message(STATUS "debugger regression passed")
