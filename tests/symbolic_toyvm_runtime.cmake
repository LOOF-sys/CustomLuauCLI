# *** A CONTEXT BOUND FROM A HANDLER, IN EVERY MODE. ***
#
# tests/fixtures/symbolic_toyvm_setup.luau registers nothing until a handler
# stopped inside the toy VM binds its register file, globals and pc by local
# name. While nothing is registered the engine is idle and records no
# instruction, so the handler's "stopped frame" has to be derived from the
# stack; this once failed with "needs proto = fn outside a handler". The listing
# must recover the toy program -- including the branch only exploration reaches
# -- under --executor and under --roblox alike.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
foreach(mode "--executor" "--roblox;ReplicatedFirst")
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${SETUP}" ${mode} "${GUEST}"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 120
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "run (${mode}) failed (${result})\n${stdout}\n${stderr}")
    endif()
    string(FIND "${stderr}" "callback error" callback_error)
    if(NOT callback_error EQUAL -1)
        message(FATAL_ERROR "a handler raised under ${mode}:\n${stderr}")
    endif()
    # symbolic.decompile(1): the virtual registers are locals, and the side of
    # the jump only exploration ran is `if not (<what the jcc evaluated to>)`.
    foreach(expected
            "result	30-end"
            "local R3 = R1 + R2"
            "local R4 = Env.print"
            "R4(R3)"
            "jcc evaluation, up to the limit: the side not taken; ended: return"
            "if R2 < R1 then"
            "R7 = R3 .. R6"
            "\treturn R7\nend\n")
        string(FIND "${stdout}" "${expected}" at)
        if(at EQUAL -1)
            message(FATAL_ERROR "under ${mode} the listing is missing '${expected}':\n${stdout}")
        endif()
    endforeach()
endforeach()
message(STATUS "symbolic toy VM: bound from a handler and devirtualized under --executor and --roblox")
