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
    message(FATAL_ERROR "debugger init run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

function(require_output needle description)
    string(FIND "${stdout}" "${needle}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "debugger init: ${description} (looked for '${needle}')\n${stdout}\n${stderr}")
    endif()
endfunction()

require_output("init-target-ok" "target did not run to completion")

# The setup script ran once, registered handlers, and disconnect() round-tripped.
require_output("SETUP-DONE" "setup script did not run")
require_output("DISCONNECT ok=true" "disconnect did not report success")

# Handlers registered purely from Lua fire, with no command line beyond the
# script name. A global "access" watch stops on both write and read.
require_output("STOP kind=global reason=write name=armedGlobal" "global write watch did not fire")
require_output("STOP kind=global reason=read name=armedGlobal" "global read watch did not fire")
# The per-line execution handler fires.
require_output("LINE reason=breakpoint" "execution line handler did not fire")

# The disconnected watch must be genuinely gone: neverWatched never stops.
string(FIND "${stdout}" "name=neverWatched" leaked)
if(NOT leaked EQUAL -1)
    message(FATAL_ERROR "debugger init: a disconnected watch still fired\n${stdout}")
endif()

message(STATUS "debugger connect/disconnect init regression passed")
