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
    message(FATAL_ERROR "debugger init run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

function(require_output needle description)
    string(FIND "${stdout}" "${needle}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "debugger init: ${description} (looked for '${needle}')\n${stdout}\n${stderr}")
    endif()
endfunction()

require_output("init-target-ok" "target did not run to completion")

# The setup call ran on the thread's first instruction, and removebreak took
# back exactly the one breakpoint it named.
require_output("INIT-ARMED removed=1 count=3" "init call did not arm and prune as expected")

# Breakpoints armed purely from Lua must fire, with no command line beyond the
# script name.
require_output("INIT-STOP kind=table event=write name=config" "addbreak table watch did not fire")
require_output("INIT-STOP kind=table event=read name=config" "addbreak read access did not fire")
require_output("INIT-STOP kind=global event=write name=armedGlobal" "addbreak global watch did not fire")
require_output("INIT-STOP kind=line event=execute" "addbreak line breakpoint did not fire")

# The removed breakpoint must be genuinely gone.
string(FIND "${stdout}" "neverWatched" leaked)
if(NOT leaked EQUAL -1)
    message(FATAL_ERROR "debugger init: removebreak left the breakpoint armed\n${stdout}")
endif()

message(STATUS "debugger init/addbreak regression passed")
