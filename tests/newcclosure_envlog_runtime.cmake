# newcclosure(f) must not ERASE f from the environment log.
#
# The call log excludes newcclosure's forwarding trampoline on purpose: the
# guest manufactured that wrapper, so it is not environment surface. But the
# exclusion was applied to the wrapper WITHOUT looking at what it forwards to,
# so when the wrapped function was itself an environment C function the real
# call vanished with it:
#
#     local p = newcclosure(print)
#     p("hi")     -- printed, and logged NOTHING, under any name
#
# That is exactly how obfuscators wrap their library set, so a dump of such a
# sample showed no print/warn/tostring at all -- reading as "the host never saw
# it" rather than "the log dropped it". The wrapper is now unwrapped to its
# target before the exclusion is applied.
#
# The OTHER direction matters just as much: wrapping a LUA function must stay
# excluded, because that function's body runs bytecode and its calls are already
# logged at their own sites. Logging the wrapper too would double-count. This
# test pins both, which is why it counts occurrences rather than just finding
# one.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/nc.lua"
"local direct = newcclosure(print)
direct(\"A-wrap-C\")
local viaLua = newcclosure(function(...) print(...) end)
viaLua(\"B-wrap-Lua\")
print(\"C-plain\")
local nested = newcclosure(newcclosure(print))
nested(\"D-nested\")
pcall(newcclosure(print), \"E-pcall-wrapped\")
local w = newcclosure(warn)
w(\"F-warn\")
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor --envdump 0 true nested true
            --capture-dir "${WORK_DIR}" "${WORK_DIR}/nc.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE run_output
    ERROR_VARIABLE run_error
    RESULT_VARIABLE run_result)

if(NOT run_result EQUAL 0)
    message(FATAL_ERROR "custom-luau failed (${run_result}):
${run_output}${run_error}")
endif()

if(NOT EXISTS "${WORK_DIR}/log.txt")
    message(FATAL_ERROR "the run wrote no log.txt")
endif()
file(READ "${WORK_DIR}/log.txt" env_log)

# Anti-vacuous: if the program did not actually run every branch, the log
# assertions below prove nothing. Check the OUTPUT first. warn() writes to
# stderr, so both streams have to be searched.
set(printed_output "${run_output}${run_error}")
foreach(printed "A-wrap-C" "B-wrap-Lua" "C-plain" "D-nested" "E-pcall-wrapped" "F-warn")
    string(FIND "${printed_output}" "${printed}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "${printed} was never printed, so this test cannot discriminate.
"
            "--- output ---
${run_output}${run_error}")
    endif()
endforeach()

# Each call must appear in the log, named for what was WRAPPED, not the wrapper.
foreach(expected
        "print(\"A-wrap-C\")"
        "print(\"B-wrap-Lua\")"
        "print(\"C-plain\")"
        "print(\"D-nested\")"
        "print(\"E-pcall-wrapped\")"
        "warn(\"F-warn\")")
    string(FIND "${env_log}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "a call through a newcclosure wrapper was dropped from the log: "
            "${expected}
--- log ---
${env_log}")
    endif()
endforeach()

# A call must never be logged under the WRAPPER's name.
string(FIND "${env_log}" "newcclosure(\"" wrapper_named)
if(NOT wrapper_named EQUAL -1)
    message(FATAL_ERROR
        "a call was logged under the wrapper rather than its target.
${env_log}")
endif()

# ...and the wrapped-Lua case must be logged ONCE, not twice. Five print calls
# were made; the totals line is the cheapest place to catch a double-count.
if(NOT env_log MATCHES "print x5")
    message(FATAL_ERROR
        "expected exactly 5 logged print calls (A,B,C,D,E). A different count "
        "means a wrapped Lua function is being double-counted, or a wrapped C "
        "function is still being dropped.
--- log ---
${env_log}")
endif()
if(NOT env_log MATCHES "warn x1")
    message(FATAL_ERROR "expected exactly 1 logged warn call.
${env_log}")
endif()

message(STATUS "newcclosure env-log unwrap OK")
