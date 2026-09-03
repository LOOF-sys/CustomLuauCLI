# *** A CAPTURE MUST CLOSE ON EVERY EXIT, NOT JUST THE CLEAN ONE. ***
#
# --capture-heap wrote nothing when the run ended on the SCHEDULER side. Three
# returns in LuauRuntime's scheduler block -- debuggerHardExit, escapeCancelled_
# and scriptThreadFailed -- popped the stack and returned without running the
# capture epilogue or VmCapture::finish, so heap.jsonl, the env summary, the
# final string and buffer sweeps and chunks.json were all silently skipped.
#
# --capture-frames LOOKED like it worked because dumpFramesWithPending had been
# patched for this exact path earlier; nothing else had. That is what made the
# two flags disagree, and it reads like a deliberate difference in contract:
#
#     trivial script that RETURNS      --capture-heap  ->  heap.jsonl    WORKS
#     a script stopped by a DEADLINE   --capture-heap  ->  nothing       BROKEN
#                                      --capture-frames -> frames-N.json WORKS
#
# *** THE RUNS THAT NEED A DEADLINE ARE THE ONES WORTH CAPTURING. *** A sample
# that ends cleanly needs no --run-seconds; the ones that do are exactly the
# ones whose capture was being dropped. Reported from the field with a control
# case attached, which is what made it quick to place.
#
# THE TRIVIAL DEADLINE CASE ALREADY PASSED and is asserted here anyway: a plain
# `while true do end` is stopped by the VM INTERRUPT, which always closed the
# capture correctly. Only a script that reaches the scheduler -- one that yields
# or leaves work behind -- takes the broken path. A regression test that used
# the obvious spin loop would have gone on passing through the whole bug.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

# (1) INTERRUPT path -- a hot loop the VM interrupt stops. This always worked.
file(WRITE "${WORK_DIR}/spin.lua" "local t = {} local x = 0 while true do x = x + 1 t[1] = x end")
execute_process(
    COMMAND "${EXECUTABLE}" --executor --capture-heap --run-seconds 2 "${WORK_DIR}/spin.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out1 ERROR_VARIABLE err1 RESULT_VARIABLE res1)
if(NOT EXISTS "${WORK_DIR}/heap.jsonl")
    message(FATAL_ERROR
        "--capture-heap wrote nothing on an INTERRUPT deadline stop:\n${out1}${err1}")
endif()
file(SIZE "${WORK_DIR}/heap.jsonl" size1)
if(size1 LESS 100)
    message(FATAL_ERROR "heap.jsonl is empty on the interrupt path (${size1} bytes)")
endif()

# (2) SCHEDULER path -- the script RETURNS and leaves work behind, so the
#     scheduler spins and notices the deadline. This is the one that was broken:
#     task.wait keeps the scheduler busy while almost no Lua executes, so the
#     interrupt-side check never gets to sample the clock.
file(REMOVE "${WORK_DIR}/heap.jsonl")
# The script must YIELD first, so the scheduler owns the thread when the
# deadline lands and the failure surfaces through scriptThreadFailed(). A
# script that merely leaves work behind exits through the CLEAN path and would
# have passed all along -- the first version of this test did exactly that,
# and the guard at the bottom is what caught it.
file(WRITE "${WORK_DIR}/sched.lua"
"local keep = {}
for i = 1, 200 do keep[i] = {i, tostring(i)} end
task.wait(0.05)
local x = 0
while true do x = x + 1 end
")
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService
            --capture-heap --run-seconds 3 "${WORK_DIR}/sched.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out2 ERROR_VARIABLE err2 RESULT_VARIABLE res2)
if(NOT EXISTS "${WORK_DIR}/heap.jsonl")
    message(FATAL_ERROR
        "--capture-heap wrote nothing on a SCHEDULER deadline stop -- the exact\n"
        "regression this test exists for:\n${out2}${err2}")
endif()
file(SIZE "${WORK_DIR}/heap.jsonl" size2)
if(size2 LESS 100)
    message(FATAL_ERROR "heap.jsonl is empty on the scheduler path (${size2} bytes)")
endif()

# ...and the run really did stop on the deadline rather than ending cleanly,
# so the assertion above is about the path it claims to be about.
set(all2 "${out2}${err2}")
if(NOT all2 MATCHES "__deadline__")
    message(FATAL_ERROR
        "the scheduler case did not stop on a deadline, so it no longer covers\n"
        "the path it was written for:\n${all2}")
endif()
