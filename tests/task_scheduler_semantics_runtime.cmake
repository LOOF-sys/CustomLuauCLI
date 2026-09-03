# Scheduler semantics, captured from a real Roblox client 2026-08-30 (Studio
# harness, probe TASK1). ALL TEN ROWS ALREADY MATCHED -- this test exists to keep
# it that way, not to fix anything.
#
# It is worth having precisely because it found nothing: ordering is the kind of
# thing a scheduler change breaks silently and no functional test notices, and
# samples depend on it (the Obscura payload uses task.wait, and its outer stage
# parks on timers). The rows that matter:
#
#   task.spawn runs its function SYNCHRONOUSLY -- "B-spawn" lands before
#   "D-after", i.e. before the calling code continues.
#   task.defer does NOT -- "C-defer" lands after the caller yields.
#   task.wait() returns ONE value; wait() returns TWO.
#   an error inside a spawned task does not propagate to the caller.
#
# The spawn/defer distinction is the load-bearing one: making both immediate, or
# both deferred, is an easy "simplification" that would still pass every other
# test in this suite.
#
# RELATED KNOWN GAP, deliberately not asserted here: a client DEFERS signal
# handlers (after parenting a child, a ChildAdded handler has not yet run) while
# this host fires them synchronously -- see signal_surface. That is a
# scheduler-wide change and has not been made.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/task.lua"
"local order = {}
local function mark(s) order[#order + 1] = s end
mark(\"A-before\")
task.spawn(function() mark(\"B-spawn\") end)
task.defer(function() mark(\"C-defer\") end)
mark(\"D-after\")
task.wait()
mark(\"E-afterwait\")
print(\"TK order = \" .. table.concat(order, \" \"))
print(\"TK waitcount = \" .. tostring(select(\"#\", task.wait())))
print(\"TK oldwaitcount = \" .. tostring(select(\"#\", wait())))
local got = nil
task.spawn(function(a, b) got = tostring(a) .. \",\" .. tostring(b) end, 1, \"x\")
print(\"TK spawnargs = \" .. tostring(got))
local deferred = nil
task.defer(function() deferred = \"ran\" end)
print(\"TK deferimmediate = \" .. tostring(deferred))
task.wait()
print(\"TK deferlater = \" .. tostring(deferred))
print(\"TK delaytype = \" .. typeof(task.delay(5, function() end)))
local alive = false
task.spawn(function() error(\"boom\") end)
alive = true
print(\"TK alive = \" .. tostring(alive))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/task.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # *** the ordering: spawn is synchronous, defer is not ***
        "TK order = A-before B-spawn D-after C-defer E-afterwait"
        # task.wait() gives one value, the deprecated wait() gives two
        "TK waitcount = 1"
        "TK oldwaitcount = 2"
        # spawn forwards its extra arguments, and does so immediately
        "TK spawnargs = 1,x"
        "TK deferimmediate = nil"
        "TK deferlater = ran"
        "TK delaytype = thread"
        # an error inside a spawned task is isolated from the caller
        "TK alive = true")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "scheduler semantics no longer match the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
