# *** TYPED DESCRIPTORS, GLOBALS, vcontext_update AND VOIDING. ***
#
# tests/fixtures/symbolic_globals_setup.luau declares `counter` and `string` as
# globals ({ "global", name }) and run's local `a` as a register
# ({ "register", "a" } -- the register itself, unlike the untyped
# {register = n} in vcontext, which is the container held there). The guest
# reads and writes `counter` four ways (GETGLOBAL/SETGLOBAL, the environment
# table, rawget/rawset) -- each must be a vread/vwrite; a same-named field of an
# ordinary table must not be. Halfway, vcontext_update moves the registration
# to `other` (`counter = 0` must then vanish, `other = V[1]` appear), and
# vregs_update(old, nil) voids it (`other = 2` must vanish).
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

function(run out_var)
    execute_process(
        COMMAND "${EXECUTABLE}" ${ARGN}
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 120
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "run (${ARGN}) failed (${result})\n${stdout}\n${stderr}")
    endif()
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(plain --executor "${GUEST}")
run(traced --debugger "${SETUP}" --executor "${GUEST}")

string(FIND "${traced}" "[sym] listing begin" at)
if(at EQUAL -1)
    message(FATAL_ERROR "no listing:\n${traced}")
endif()
string(SUBSTRING "${traced}" 0 ${at} before)
string(SUBSTRING "${traced}" ${at} -1 listing)
string(REGEX REPLACE "\\[(typed|switch|void)\\][^\n]*\n" "" guest_output "${before}")
if(NOT guest_output STREQUAL plain)
    message(FATAL_ERROR "the engine changed what the program did:\n${plain}\n---\n${guest_output}")
endif()

foreach(expected
        "[typed] container true "
        "[typed] tableslot true "
        "[typed] bufferslot true "
        "[typed] register true "
        "[typed] upvalue true "
        "[typed] held true "
        "[typed] badtype false symbolic: unknown location type 'bogus'"
        "[typed] badglobal false symbolic: a global descriptor takes the global's name"
        "[typed] badslot false symbolic: a tableslot descriptor takes"
        "[typed] update.container false symbolic.vcontext_update: the old location is not registered"
        "[typed] update.same true true"
        "[typed] update.slot true "
        "[typed] void.slot true "
        "[typed] void.again false symbolic.vcontext_update: the old location is not registered"
        "[typed] void.vregs true ")
    string(FIND "${before}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "missing '${expected}':\n${before}")
    endif()
endforeach()

foreach(expected
        "\nlocal A = counter\n"
        "\ncounter = A + V1\n"
        "\ncounter = counter * 2\n"
        "\ncounter = counter + 1\n"
        "\nother = V1\n"
        "string.format(\"%d\", V1)")
    string(FIND "${listing}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "the listing is missing '${expected}':\n${listing}")
    endif()
endforeach()
foreach(absent " = 0\n" " = 2\n" " = 5\n" "t.counter")
    string(FIND "${listing}" "${absent}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "the listing has '${absent}', which is not a declared global's write:\n${listing}")
    endif()
endforeach()
message(STATUS "symbolic globals: typed descriptors, four ways to a global, update and void all hold")
