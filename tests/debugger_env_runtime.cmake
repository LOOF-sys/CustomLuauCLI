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
    message(FATAL_ERROR "debugger environment run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

# A failed assert inside a callback is reported and the run still exits 0, so
# the markers have to be checked rather than the exit code.
if(stderr MATCHES "debugger callback error")
    message(FATAL_ERROR "debugger environment: the callback raised\n${stderr}")
endif()

function(require_output needle description)
    string(FIND "${stdout}" "${needle}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "debugger environment: ${description} (looked for '${needle}')\n${stdout}\n${stderr}")
    endif()
endfunction()

require_output("debugger-env-target-ok" "target did not run to completion")
require_output("ENV-ITERATED" "the full environment did not iterate")
require_output("ENV-WRITTEN" "the environment writes did not apply")
require_output("WORKSPACE-OK" "workspace file access or its confinement failed")
require_output("ENVLOG-ON" "xdebug.envlog could not be enabled without --env-log")

# Removing a name through xdebug.getfenv() really removes it: assigning nil
# through a plain table would be a silent no-op and the target would still be
# able to call print.
require_output("TARGET print-callable=false" "removing print through the full environment did nothing")

# ...and a name defined there reaches the program.
require_output("TARGET injected=yes" "a global defined through the full environment did not reach the script")

# Files a callback wrote are real, and live under workspace/ and nowhere else.
if(NOT EXISTS "${WORK_DIR}/workspace/probe/a.txt")
    message(FATAL_ERROR "debugger environment: the callback's file is not in the workspace folder")
endif()
if(EXISTS "${WORK_DIR}/probe" OR EXISTS "${WORK_DIR}/escape.txt")
    message(FATAL_ERROR "debugger environment: a callback file escaped the workspace folder")
endif()

# The channel switched on from the callback wrote entries, with no --env-log.
if(NOT EXISTS "${WORK_DIR}/log.txt")
    message(FATAL_ERROR "debugger environment: xdebug.envlog did not open log.txt")
endif()
file(READ "${WORK_DIR}/log.txt" log)
string(FIND "${log}" "TABLE ACCESS" logged)
if(logged EQUAL -1)
    message(FATAL_ERROR "debugger environment: no table accesses were recorded\n${log}")
endif()

message(STATUS "debugger environment regression passed")
