# *** xdebug.fire_event AND xdebug.set_readonly_property. *** (owner, 2026-10-12)
#
# tests/fixtures/debugger_fireevent_guest.lua connects handlers to a
# BindableEvent, a RemoteEvent, a BindableFunction's OnInvoke, a
# RemoteFunction's OnClientInvoke, a StringValue's Changed and a Part's
# Changed and GetPropertyChangedSignal("Name"), and fires none of them. Where it
# writes FIRE_HERE, the setup fires every one with xdebug.fire_event and sets
# game.PlaceId, the part's ClassName and Name, and a member the part does not
# have, with xdebug.set_readonly_property.
#
#   - fire_event answers the member it fires and queues it for the Roblox
#     scheduler (D3, 2026-10-12): nothing runs until the program's thread has
#     given the scheduler its turn -- here, at its end -- never between two of
#     its instructions; then each handler runs, in order, on a thread of its
#     own with nothing of what fired it on its stack (debug.info(2, "f") is
#     nil); a ValueBase's Changed passes its Value; a Part's Changed passes the
#     property named and fires that property's own signal; a signal can be
#     fired itself
#   - set_readonly_property: the script reads exactly what was set, whatever
#     the member; the script's own write takes over (and fires Changed, as a
#     write does); a write the client refuses leaves the set value
#   - a wrong target is an error naming what was given
#   - xdebug.fire_pending() counts the requests whose handlers have not
#     started: 7 once all are queued, 6 in the first handler, 0 in the last
if(NOT DEFINED EXECUTABLE OR NOT DEFINED GUEST OR NOT DEFINED SETUP OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, GUEST, SETUP and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --debugger "${SETUP}" --executor "${GUEST}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 120
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the run failed (${result})\n${stdout}\n${stderr}")
endif()
string(REPLACE "\r\n" "\n" stdout "${stdout}")

set(expected "[fire]\tEvent
[fire]\tOnClientEvent
[fire]\tOnInvoke
[fire]\tOnClientInvoke
[fire]\tChanged
[fire]\tChanged
[fire]\tChanged
[bad]\tfalse\txdebug.fire_event: expected an Instance or an RBXScriptSignal, got number
[bad]\tfalse\txdebug.set_readonly_property: expected an Instance, got table
[queued]
[pending]\t7
after fire
placeid\t4242\tnumber
classname\tFake
name\tForced
member\tanything
part changed\tName
name signal
name\tMine
write classname\tfalse\tUnable to assign property ClassName. Property is read only
classname\tFake
event\ta\t1\ttrue\ttrue
[pending first]\t6
client event\tr1\tr2
invoke\t21
client invoke\t5\ttrue
value changed\thello
part changed\tName
name signal
part changed\tSize
[pending last]\t0
")
if(NOT stdout STREQUAL expected)
    message(FATAL_ERROR "fire_event / set_readonly_property:\n--- expected\n${expected}--- got\n${stdout}\n${stderr}")
endif()
message(STATUS "debugger fire_event: every event kind fires at the scheduler's next step, each handler on its own thread; set_readonly_property sets any member")
