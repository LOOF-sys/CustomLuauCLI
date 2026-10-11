# *** EACH LEVEL HAS ITS OWN SCOPE, AND A RETURN GIVES THE CALLER ITS OWN BACK. ***
#
# tests/fixtures/symbolic_scope_guest.luau: run() takes a symbolic jump (J1),
# then calls inner(), which takes its own (J2). Every instruction is attributed
# to the level that ran it (depth, frame) and to the scope it was reached from
# (jcc, branch, first, jccpc, scopepc, jccdepth, jccframe):
#
#   V[4]  run, after J1                     scope J1, at run's level
#   V[6]  inner, before its own jump        scope J1 still -- inherited from the call
#   V[3]  inner, after J2                   scope J2, at inner's level
#   V[7]  inner, J2's other side, explored  scope J2, the other branch, speculative
#   V[5]  run, after inner returned         scope J1 again, exactly as before the call
#
# V[5] is the case that was wrong: the scope was one per thread, so inner's
# jump was still the scope of everything run did after the return.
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

string(FIND "${traced}" "[jcc] " at)
if(at EQUAL -1)
    message(FATAL_ERROR "no report:\n${traced}")
endif()
string(SUBSTRING "${traced}" 0 ${at} guest_output)
if(NOT guest_output STREQUAL plain)
    message(FATAL_ERROR "the engine changed what the program did:\n${plain}\n---\n${guest_output}")
endif()

# field(<line> <key> <out>): the value of key=value on a report line
function(field line key out)
    if(NOT line MATCHES " ${key}=([^ \n]+)")
        message(FATAL_ERROR "no ${key} in: ${line}")
    endif()
    set(${out} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()
function(write_line vreg out)
    string(REGEX MATCH "\\[w\\] ${vreg} [^\n]*" line "${traced}")
    if(line STREQUAL "")
        message(FATAL_ERROR "no vwrite of ${vreg}:\n${traced}")
    endif()
    set(${out} "${line}" PARENT_SCOPE)
endfunction()
macro(expect what actual expected)
    if(NOT "${actual}" STREQUAL "${expected}")
        message(FATAL_ERROR "${what}: expected '${expected}', got '${actual}'\n${traced}")
    endif()
endmacro()

string(REGEX MATCHALL "\\[jcc\\] [^\n]*" jumps "${traced}")
list(LENGTH jumps jump_count)
expect("symbolic jumps" "${jump_count}" "2")
list(GET jumps 0 j1)
list(GET jumps 1 j2)
field("${j1}" seq J1)
field("${j1}" depth D1)
field("${j2}" seq J2)
field("${j2}" depth D2)
math(EXPR inner_depth "${D1} + 1")
expect("inner's jump runs one level down" "${D2}" "${inner_depth}")

write_line("V\\[4\\]" w4)
write_line("V\\[6\\]" w6)
write_line("V\\[3\\]" w3)
write_line("V\\[7\\]" w7)
write_line("V\\[5\\]" w5)

foreach(key depth frame jcc first scopepc jccdepth spec)
    field("${w4}" ${key} v4_${key})
    field("${w6}" ${key} v6_${key})
    field("${w3}" ${key} v3_${key})
    field("${w7}" ${key} v7_${key})
    field("${w5}" ${key} v5_${key})
endforeach()
field("${w3}" branch v3_branch)
field("${w7}" branch v7_branch)

expect("V[4] scope" "${v4_jcc}" "${J1}")
expect("V[4] level" "${v4_depth}" "${D1}")
expect("V[4] scope level" "${v4_jccdepth}" "${D1}")

expect("V[6] level" "${v6_depth}" "${inner_depth}")
expect("V[6] inherits run's scope" "${v6_jcc}" "${J1}")
expect("V[6] scope level" "${v6_jccdepth}" "${D1}")
expect("V[6] shares the scope's first entry" "${v6_first}" "${v4_first}")

expect("V[3] scope" "${v3_jcc}" "${J2}")
expect("V[3] scope level" "${v3_jccdepth}" "${inner_depth}")
expect("V[3] is real" "${v3_spec}" "false")

expect("V[7] scope" "${v7_jcc}" "${J2}")
expect("V[7] is explored" "${v7_spec}" "true")
if(v7_branch STREQUAL v3_branch OR v7_scopepc STREQUAL v3_scopepc)
    message(FATAL_ERROR "the explored side should be J2's other branch:\n${w3}\n${w7}")
endif()

expect("V[5] level" "${v5_depth}" "${D1}")
expect("V[5] activation" "${v5_frame}" "${v4_frame}")
expect("V[5] scope after the return" "${v5_jcc}" "${J1}")
expect("V[5] scope's first entry" "${v5_first}" "${v4_first}")
expect("V[5] scope's first instruction" "${v5_scopepc}" "${v4_scopepc}")
message(STATUS "symbolic scope: per-level scopes, inherited on call, restored on return, kept apart on explorations")
