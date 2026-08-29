if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()


# A missing fixture otherwise fails with NO output at all -- ctest reports the test
# red and prints four blank lines, which is indistinguishable from a real
# regression. These files are referenced by CMakeLists.txt; if any are untracked
# and a clean checkout drops them, this message is what tells you so.
foreach(_required SOURCE )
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
    COMMAND "${EXECUTABLE}" --executor --envdump --capture-dir "${WORK_DIR}" "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "env-log run failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()
if(NOT EXISTS "${WORK_DIR}/log.txt")
    message(FATAL_ERROR "env-log produced no log.txt\n${stdout}\n${stderr}")
endif()
file(READ "${WORK_DIR}/log.txt" log)

function(require_log needle description)
    string(FIND "${log}" "${needle}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "env-log: ${description} (looked for '${needle}')\n${log}")
    endif()
endfunction()

# Arguments and results are recorded, not just the fact of a call.
require_log("print(\"traced\", 42)" "arguments were not recorded")
require_log("Instance.new(\"Part\")" "Instance.new was not traced")

# Names are qualified by where the function was found, not the closure's own
# debug name, and the sandbox metatable must not appear in the path.
require_log("table.create(2, 0)" "library name was not qualified")
if(log MATCHES "__index")
    message(FATAL_ERROR "env-log: the sandbox metatable leaked into a name\n${log}")
endif()

# newcclosure is environment surface, so calling it is logged...
require_log("newcclosure(" "newcclosure was not traced")
# ...but the closure it returns is the script's own code and must not be.
if(log MATCHES "USER_CLOSURE_ARGUMENT")
    message(FATAL_ERROR "env-log: a script-defined C closure was traced\n${log}")
endif()

# Errors under pcall/xpcall are recorded even though the script swallows them.
require_log("ERROR under protected call" "no protected-call error was recorded")
require_log("swallowed-by-pcall" "the pcall error text was not recorded")
require_log("attempt to index nil" "the xpcall error was not recorded")

# Raised inside a C function, with the results thrown away. Neither the VM's
# protected-error hook nor the returned values can see this one, so it is the
# case that proves errors are reported where they are raised.
require_log("not_a_real_member is not a valid member" "an error raised in a C function under pcall was missed")
require_log("nor_is_this is not a valid member" "the same under xpcall was missed")
require_log("ERROR raised by the environment" "environment-raised errors are not labelled")

# A call that raises is reported as such rather than being dropped, which is
# what a single pending slot used to do when one logged call nested in another.
require_log("<did not return>" "a call that raised was not reported")

# The trailing tally.
require_log("environment call totals" "no summary was written")
require_log("protected-call errors logged: 4" "the error count is wrong")

# Sites and error text carry the file name only. An absolute path repeated on
# every one of hundreds of thousands of lines buries the part that varies, and
# it appears twice per error -- once as the site, once inside Luau's message.
if(log MATCHES "env_log_target.luau" AND log MATCHES "[A-Za-z]:/")
    message(FATAL_ERROR "env-log: a full path was written instead of a file name
${log}")
endif()
if(log MATCHES "tests/fixtures")
    message(FATAL_ERROR "env-log: a directory component leaked into the log
${log}")
endif()
require_log("env_log_target.luau:" "the file name is missing from a site")

# Distinct buffer functions keep distinct names. The executor wraps all of its
# readers and writers in one shared watcher closure, so keying the tracer on the
# lua_CFunction collapsed every buffer call onto a single name.
require_log("buffer.writeu8" "the buffer writer lost its own name")
require_log("buffer.readu8" "the buffer reader lost its own name")
require_log("buffer.readu16" "the 16-bit reader lost its own name")

message(STATUS "env-log regression passed")
