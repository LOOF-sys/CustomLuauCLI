# *** A TIMER STOPS A RUN THAT WOULD NEVER STOP, AND THE OUTPUT SURVIVES. ***
#
# xdebug.connect("timer", cb, "count", n) fires after every n guest
# instructions, ("timer", cb, "clock", ms) after every ms milliseconds, each on
# the instruction running at that moment, after every other event for it. The
# guest spins forever; the handler ends the run with fexit on its third firing,
# and the end-of-run handler must still get the symbolic listing.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${SETUP}" setup_text)

foreach(case "count;50000" "clock;150")
    list(GET case 0 mode)
    list(GET case 1 amount)
    string(REPLACE "TIMER_MODE" "${mode}" text "${setup_text}")
    string(REPLACE "TIMER_AMOUNT" "${amount}" text "${text}")
    file(WRITE "${WORK_DIR}/setup_${mode}.luau" "${text}")
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${WORK_DIR}/setup_${mode}.luau" --executor "${GUEST}"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 60
    )
    if(result MATCHES "timeout|Process terminated")
        message(FATAL_ERROR "the ${mode} timer never stopped the run")
    endif()
    if(result EQUAL 0)
        message(FATAL_ERROR "the ${mode} run ended cleanly, but the guest never returns:\n${stdout}\n${stderr}")
    endif()
    foreach(expected
            "[timer] ${mode} fired=1 hits=1"
            "[timer] ${mode} fired=3 hits=3"
            "[end] stopped by timer"
            "R1 += 1")
        string(FIND "${stdout}" "${expected}" at)
        if(at EQUAL -1)
            message(FATAL_ERROR "the ${mode} run is missing '${expected}':\n${stdout}\n${stderr}")
        endif()
    endforeach()
    if(mode STREQUAL "count" AND NOT stdout MATCHES "fired=1 hits=1 instructions=50000 ")
        message(FATAL_ERROR "the count timer did not fire after exactly 50000 instructions:\n${stdout}")
    endif()
endforeach()
message(STATUS "symbolic timer: count and clock timers stopped an endless run; the listing survived")
