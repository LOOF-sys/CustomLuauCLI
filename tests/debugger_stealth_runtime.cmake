# *** AN EXECUTOR SCRIPT MUST NOT BE ABLE TO TELL THE DEBUGGER IS THERE. ***
#
# tests/fixtures/debugger_stealth_attacker.luau is an executor script that uses
# every non-timing route it has -- names in every environment table, getgc,
# debug.getregistry, debug.info/getinfo/getconstants/getupvalues/getprotos on
# hooked functions, getfenv/setfenv on them, frame walks from inside a hooked
# call, LogService, its own debug.sethook, the heap size, behaviour at the
# engine's call-depth limit, hook stacking -- and prints what it saw. It runs
# three ways and the observations must match:
#
#   no debugger    the baseline
#   --debugger     an EMPTY setup: merely attaching must change nothing
#   --debugger     debugger_stealth_setup.luau: every callback kind, concealed
#                  hooks on C functions and on a guest Lua function
#
# Every setup turns line spoofing off (xdebug.line_spoofing(false); on by
# default with a debugger): it makes a guest read every line as 1, which a
# one-line obfuscated script cannot tell from its own lines but this
# multi-line attacker can. tests/debugger_linespoof_runtime.cmake tests it.
#
# Every line of difference is a detection the attacker achieved. Measured on
# 2026-10-10 before the fixes: the registry exposed the xdebug table (callable)
# and the setup script's closures by source name, getgc listed 18 closures
# from debug_env.lua and 1800 extra objects, debug.getinfo/getfenv on a hooked
# Lua function answered "hooktrampoline" and the executor globals, a frame walk
# inside a hooked function found its clone, a guest hook over a debugger hook
# broke with "hook dispatch found no hook", buffer.readu8 reported 4 upvalues,
# collectgarbage("count") read 50 KB high, and the stealth getfenv overflowed
# one frame early at the depth limit -- which broke a Luraph build outright.
#
# What the attacker does NOT report is GC TIMING: how many dead objects getgc
# or getnilinstances still find, or where in the registry a ref lands once a
# collected object has released one. The debugger shares the guest's heap, so
# collection timing could only be equalised inside Luau's own pacing; its
# allocations are paced out and its memory is hidden from every heap reading,
# but marking its live objects still costs the collector work. Any count of
# getgc output moved with something as incidental as a file path's length, so
# the attacker compares membership instead. Timing is out of scope here, as it
# is for the debugger's design.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED ATTACKER OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, ATTACKER, SETUP and WORK_DIR are required")
endif()

foreach(_required ATTACKER SETUP)
    if(NOT EXISTS "${${_required}}")
        message(FATAL_ERROR "${_required} does not exist:\n  ${${_required}}\n"
            "This test's fixture is missing; it is referenced by CMakeLists.txt.")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(WRITE "${WORK_DIR}/empty_setup.luau" "-- registers nothing (line spoofing off: see above)\nxdebug.line_spoofing(false)\n")

# Runs the attacker and returns its observations, one per list element.
# Semicolons are escaped so CMake's list splitting cannot cut a value in two.
function(observe out_var out_stdout)
    execute_process(
        COMMAND "${EXECUTABLE}" ${ARGN} --executor "${ATTACKER}"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 300
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "attacker run (${ARGN}) failed (${result})\n${stdout}\n${stderr}")
    endif()
    string(REPLACE ";" "<semi>" escaped "${stdout}")
    string(REPLACE "\n" ";" lines "${escaped}")
    set(kept "")
    foreach(line IN LISTS lines)
        if(line MATCHES "^R\t")
            list(APPEND kept "${line}")
        endif()
    endforeach()
    list(FIND kept "R\tZ.END\tdone" end_index)
    if(end_index EQUAL -1)
        message(FATAL_ERROR "attacker run (${ARGN}) did not finish\n${stdout}\n${stderr}")
    endif()
    set(${out_var} "${kept}" PARENT_SCOPE)
    set(${out_stdout} "${stdout}" PARENT_SCOPE)
endfunction()

observe(baseline baseline_stdout)
observe(empty empty_stdout --debugger "${WORK_DIR}/empty_setup.luau")
observe(full full_stdout --debugger "${SETUP}")
# The same setup with the symbolic engine tracking every instruction, profiling,
# and exploring every symbolic branch: none of it may reach the guest either.
file(READ "${SETUP}" setup_text)
file(WRITE "${WORK_DIR}/symbolic_setup.luau"
    "symbolic.profile(true)
symbolic.options(1, { autojcc = 500 })
symbolic.accelerate(1, true)
${setup_text}")
observe(symbolic symbolic_stdout --debugger "${WORK_DIR}/symbolic_setup.luau")

# The full run must demonstrably have DONE things -- a debugger that silently
# registered nothing would pass the comparison below and prove nothing.
foreach(marker "[dbg] setup complete" "[dbg] hooked guest.target" "[dbg] error:")
    string(FIND "${full_stdout}" "${marker}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "the debugger never did '${marker}', so the comparison would prove nothing\n${full_stdout}")
    endif()
endforeach()

list(LENGTH baseline baseline_count)
if(baseline_count LESS 300)
    message(FATAL_ERROR "only ${baseline_count} observations; the attacker did not run its probes\n${baseline_stdout}")
endif()

function(compare label other)
    set(differences "")
    list(LENGTH baseline count)
    list(LENGTH other other_count)
    if(NOT count EQUAL other_count)
        string(APPEND differences "  observation count ${count} vs ${other_count}\n")
    endif()
    math(EXPR last "${count} - 1")
    foreach(i RANGE ${last})
        list(GET baseline ${i} a)
        if(i LESS other_count)
            list(GET other ${i} b)
        else()
            set(b "<missing>")
        endif()
        if(NOT a STREQUAL b)
            string(REPLACE "<semi>" ";" a "${a}")
            string(REPLACE "<semi>" ";" b "${b}")
            string(APPEND differences "  without: ${a}\n  with   : ${b}\n")
        endif()
    endforeach()
    if(NOT differences STREQUAL "")
        message(FATAL_ERROR "the executor script can tell the debugger is attached (${label}):\n${differences}")
    endif()
endfunction()

compare("empty --debugger setup" "${empty}")
compare("full --debugger setup" "${full}")
compare("full --debugger setup with the symbolic engine" "${symbolic}")
message(STATUS "debugger stealth: ${baseline_count} observations identical with and without the debugger")
