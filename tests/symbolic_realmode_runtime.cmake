# *** REAL MODE: symbolic.vmexit(1) AND symbolic.vmenter(1). ***
#
# A VM that leaves virtual operation runs code that is not virtualized. After
# symbolic.vmexit(1), every guest instruction is a concrete event as it runs;
# what it writes moves on to its next history index (so the indices stay
# continuous) but is linked to nothing, so a walk that reaches it ends there.
# symbolic.vmenter(1) returns to symbolic operation. The guest
# (tests/fixtures/symbolic_realmode_guest.lua) enters real mode for a whole
# call (Native.mix, hooked) and between two marks inside a function
# (Native.steps): there a local is written as a[0] before, a[1] and a[2] in
# real mode, and a[3] after, which reads a[2] -- with no history behind it.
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
string(SUBSTRING "${traced}" 0 ${at} before)
string(REGEX REPLACE "\\[(mark|real|reach|check|stats)\\][^\n]*\n" "" guest_output "${before}")
if(NOT guest_output STREQUAL plain)
    message(FATAL_ERROR "real mode changed what the program did:\n${plain}\n---\n${guest_output}")
endif()

foreach(expected
        "[mark] vmexit was false"
        "[mark] vmenter was true"
        # Native.mix, every instruction of it, each as it ran
        "[real] MULK R1 R0 K0 ; mul 10, 3"
        "[real] SETTABLEN R1 R3 2 ; settablen"
        "[real] RETURN R4 1 ; return 67"
        # Native.steps: a is written at indices 1 and 2 in real mode
        "; add R3[0], 1 dest=R3 version=1"
        "dest=R3 version=2"
        # ...and read at index 2 after vmenter, leading nowhere
        "[check] sub reads R3[2], history nil"
        "[check] nothing reaches into real mode: true"
        "[stats] realmode=false realinstructions=15 realentries=15"
        # the listing has the real-mode instructions where they ran
        "-- [real] ADD R4 R5 R6 ; add 37, 30"
        "-- [real] MULK R3 R3 K4 ; mul 16, 2")
    string(FIND "${traced}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "missing '${expected}':\n${traced}")
    endif()
endforeach()
# Before vmexit and after vmenter, nothing is real: the multiply that made a[0]
# and the subtraction that read a[2] are not.
if(traced MATCHES "\\[real\\] [^\n]*mul R2\\[|\\[real\\] SUBK")
    message(FATAL_ERROR "an instruction outside real mode was emitted as real:\n${traced}")
endif()
run(parsed --decompile "${WORK_DIR}/workspace/decompiled.lua")
message(STATUS "symbolic realmode: every real-mode instruction is an event, its writes are indexed and lead nowhere")
