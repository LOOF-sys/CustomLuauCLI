# *** xdebug.add_method, add_property AND add_class. *** (owner, 2026-10-14)
#
# tests/fixtures/debugger_addmembers_setup.luau adds, with no __index or
# __namecall hook from Lua:
#   - Greet to every Instance and a different Greet to BasePart (a part gets
#     the more derived one), Twice to Folder, and Fail, which raises;
#   - Answer = 42 (read-only) to Folder, Note = "start" (writable) to every
#     Instance;
#   - a class of its own, Widget, with a writable Size2, a read-only Kind and a
#     Spin method;
# refuses an existing class, an unknown class, a non-function callback, a bad
# readonly, and a class whose members are malformed (adding nothing of it); and
# once the guest sets STAGE, removes Twice (true, then false: nothing left).
#
# tests/fixtures/debugger_addmembers_guest.lua uses them as built-in members:
# a method is a C function under its own name, read with a dot is the method,
# without a receiver raises the client's message, and raises what its callback
# raises; Twice is not a member of Part; a read-only property refuses with the
# client's message; a writable one fires Changed and its own signal, not for
# the value it holds; a Widget is an Instance with every Instance member, its
# own, and the ones added to Instance; Clone carries what was assigned, to the
# copy and its descendants. The output is the same under --executor and
# --roblox. The control: without the setup the guest's first added method is
# not a valid member.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED EXPECTED OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP, EXPECTED and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(READ "${EXPECTED}" expected)
string(REPLACE "\r\n" "\n" expected "${expected}")

function(addmembers_run name)
    execute_process(
        COMMAND "${EXECUTABLE}" --debugger "${SETUP}" ${ARGN} "${GUEST}"
        WORKING_DIRECTORY "${WORK_DIR}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE stdout
        ERROR_VARIABLE stderr
        TIMEOUT 120
    )
    string(REPLACE "\r\n" "\n" stdout "${stdout}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${name}: the run failed (${result})\n${stdout}\n${stderr}")
    endif()
    if(NOT stdout STREQUAL expected)
        message(FATAL_ERROR "${name}:\n--- expected\n${expected}--- got\n${stdout}\n${stderr}")
    endif()
endfunction()

addmembers_run(executor --executor)
addmembers_run(roblox --roblox local "StarterPlayer.StarterPlayerScripts")

# the control: no setup, no such member
execute_process(
    COMMAND "${EXECUTABLE}" --executor "${GUEST}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 120
)
if(result EQUAL 0 OR NOT stderr MATCHES "Greet is not a valid member of Folder")
    message(FATAL_ERROR "the control: without the setup Greet must not exist (${result})\n${stdout}\n${stderr}")
endif()
message(STATUS "debugger addmembers: methods, properties and a class the host adds behave as built-in ones")
