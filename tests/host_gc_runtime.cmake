# *** THE HOST'S GARBAGE IS COLLECTED APART FROM THE GUEST'S. ***
#
# The guest is the debugged script; the host is the debugger and its script.
# The host's garbage used to wait for the guest's collector, which runs at the
# pace of the GUEST's allocation: a csymcb callback per event left its context
# and data tables behind, and a guest that allocated nothing never finished a
# cycle -- 40,000 callbacks kept all 40,002 contexts and datas and ~750 MB of
# the host's heap, and one Luraph run reached 9.9 GB. Now the host's own
# collection (src/HostCollector.cpp) frees them before the guest is re-entered.
#
# tests/fixtures/host_gc_guest.luau allocates nothing in its loop and holds one
# unreferenced table weakly; tests/fixtures/host_gc_setup.luau does the same on
# the host's side and keys every callback's context and data weakly. Required:
#   - the host's sentinel is gone and almost none of the 40,002 contexts and
#     datas are left (what the last collection had not reached yet);
#   - the host's part of the heap is a few MB, not hundreds;
#   - the guest saw exactly what it sees with no debugger: its own garbage --
#     the sentinel -- was not touched by the host's collection.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${GUEST}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE plain_result
    OUTPUT_VARIABLE plain
    ERROR_VARIABLE plain_err
    TIMEOUT 120
)
string(REPLACE "\r\n" "\n" plain "${plain}")
if(NOT plain_result EQUAL 0 OR NOT plain MATCHES "guest\t40000\t([0-9]+)\n")
    message(FATAL_ERROR "the guest alone failed (${plain_result}):\n${plain}\n${plain_err}")
endif()
set(plain_left "${CMAKE_MATCH_1}")

execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${SETUP}" --executor "${GUEST}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
    TIMEOUT 300
)
string(REPLACE "\r\n" "\n" out "${out}")
if(NOT result EQUAL 0 OR NOT out MATCHES "guest\t40000\t([0-9]+)\n")
    message(FATAL_ERROR "the debugged run failed or changed what the program did (${result}):\n${out}\n${err}")
endif()
if(NOT CMAKE_MATCH_1 EQUAL plain_left)
    message(FATAL_ERROR "the guest's weak table held ${CMAKE_MATCH_1} entries under the debugger and ${plain_left} without: "
        "the host's collection touched the guest's garbage\n${out}")
endif()
if(NOT out MATCHES "\\[host\\] calls=([0-9]+) sentinel=([0-9]+) context=([0-9]+) data=([0-9]+) luahost=([0-9]+) collections=([0-9]+)")
    message(FATAL_ERROR "no host report:\n${out}\n${err}")
endif()
set(calls "${CMAKE_MATCH_1}")
set(sentinel "${CMAKE_MATCH_2}")
set(contexts "${CMAKE_MATCH_3}")
set(datas "${CMAKE_MATCH_4}")
set(luahost "${CMAKE_MATCH_5}")
set(collections "${CMAKE_MATCH_6}")
if(calls LESS 40000)
    message(FATAL_ERROR "expected a callback per vwrite (40,000+), got ${calls}\n${out}")
endif()
if(NOT sentinel EQUAL 0 OR contexts GREATER 4000 OR datas GREATER 4000)
    message(FATAL_ERROR "the host's garbage was not collected: sentinel=${sentinel}, ${contexts} contexts and "
        "${datas} datas of ${calls} callbacks still held\n${out}")
endif()
math(EXPR luahost_mb "${luahost} / 1048576")
if(luahost_mb GREATER 32 OR collections LESS 1)
    message(FATAL_ERROR "the host held ${luahost_mb} MB of the heap after ${collections} collections\n${out}")
endif()
message(STATUS "host collections=${collections}, host heap=${luahost_mb} MB, left ${contexts}/${calls}; guest weak=${plain_left}")
