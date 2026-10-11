# *** A DECOMPILED PROGRAM DOES WHAT THE ORIGINAL DID. ***
#
# Each script in tests/fixtures/decompile is compiled at -O1 and at -O2,
# decompiled with --decompile, and the decompiled program is run: it must print
# exactly what the original prints. Every case here was miscompiled by
# expression recovery (inherited from Medal): it folded a definition into the
# one read it found in the rest of its block, and dropped the write that a read
# after the block -- past an if, round a loop, through a break -- still needed.
# Found by bisecting example-obfuscated_intense.lua's decompiled output.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURES OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURES and WORK_DIR are required")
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
        TIMEOUT 60
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "run (${ARGN}) failed (${result})\n${stdout}\n${stderr}")
    endif()
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

file(GLOB cases "${FIXTURES}/*.luau")
list(LENGTH cases case_count)
if(case_count LESS 9)
    message(FATAL_ERROR "only ${case_count} cases in ${FIXTURES}")
endif()
set(checked 0)
foreach(case IN LISTS cases)
    get_filename_component(name "${case}" NAME_WE)
    run(original "${case}")
    foreach(level 1 2)
        run(decompiled -O${level} --decompile "${case}")
        if(decompiled MATCHES "decompilation failed")
            message(FATAL_ERROR "${name} at -O${level} did not decompile:\n${decompiled}")
        endif()
        set(out "${WORK_DIR}/${name}.O${level}.luau")
        file(WRITE "${out}" "${decompiled}")
        run(rerun "${out}")
        if(NOT rerun STREQUAL original)
            message(FATAL_ERROR "${name} decompiled at -O${level} does something else:\n${original}\n--- decompiled prints ---\n${rerun}\n--- decompiled ---\n${decompiled}")
        endif()
        math(EXPR checked "${checked} + 1")
    endforeach()
endforeach()
message(STATUS "decompile semantics: ${checked} decompiled programs behave like their originals")
