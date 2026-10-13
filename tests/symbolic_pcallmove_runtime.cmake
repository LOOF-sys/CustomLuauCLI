# *** pcall AND xpcall ARE CALLS; table.move INTO THE CONTEXT IS THE VWRITE. ***
# (owner, 2026-10-12; E4, E7, E6)
#
#   path      on the side of a jump the run does not take, pcall(inner, 21)
#             and xpcall(inner, print, 10) run inner as a direct call would
#             (42, 20), and pcall(print, ...) -- an impure C function -- has
#             print stubbed: it returns true and prints nothing (E4)
#   plumbing  a VM's own pcall of its interpreter (pcall and the function
#             concrete) is no call event and puts no jump on its status: the
#             listing is the interpreter's vwrites, and what the wrapper
#             returns is what the interpreter returned (E7)
#   move      table.move into the declared register file is a vwrite of each
#             slot it writes -- a concrete value, or the T-symbol the source
#             slot held -- as rawset and table.insert are (E6)
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURES OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, FIXTURES and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

function(run out_var setup guest)
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${FIXTURES}/${setup}" --executor "${FIXTURES}/${guest}"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 60
    )
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${out_var}: the run failed (${result}):\n${stdout}\n${stderr}")
    endif()
    set(${out_var} "${stdout}" PARENT_SCOPE)
endfunction()

run(path symbolic_pcallpath_setup.luau symbolic_pcallpath_guest.lua)
if(NOT path MATCHES "OUT :=\t\"42/20/true\"\n" OR path MATCHES "never printed")
    message(FATAL_ERROR "path: pcall/xpcall did not run as calls on the path:\n${path}")
endif()

run(plumbing symbolic_vwritecalls_setup.luau symbolic_pcallplumbing_guest.lua)
foreach(line "event\tvwrite\tR\\[3\\]\n" "event\tvwrite\tR\\[4\\]\n" "local R3 = R1\n" "local R4 = R2\n" "-- returns R1\n")
    if(NOT plumbing MATCHES "${line}")
        message(FATAL_ERROR "plumbing: expected ${line}:\n${plumbing}")
    endif()
endforeach()
if(plumbing MATCHES "pcall" OR plumbing MATCHES "jcc")
    message(FATAL_ERROR "plumbing: the VM's pcall is a call or a jump in the output:\n${plumbing}")
endif()

run(move symbolic_vwritecalls_setup.luau symbolic_tablemove_guest.lua)
foreach(line "event\tvwrite\tR\\[4\\]\n" "event\tvwrite\tR\\[5\\]\n" "event\tvwrite\tR\\[6\\]\n" "event\tvwrite\tR\\[7\\]\n"
        "local R4 = 10\n" "local R5 = 20\n" "local R6 = R2\n" "local R7 = R3\n")
    if(NOT move MATCHES "${line}")
        message(FATAL_ERROR "move: expected ${line}:\n${move}")
    endif()
endforeach()
message(STATUS "symbolic pcall/move: pcall runs on a path, the VM's pcall is plumbing, table.move into the context is the vwrite")
