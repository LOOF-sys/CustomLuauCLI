# --envdump-members and --envdump-exact (2026-10-16), and a closed thread the
# scheduler must not resume.
#
#   --envdump-members  a property READ on a host object was invisible to the
#                      log: not a call, and a Luraph VM indexes with the key
#                      in a register (GETTABLE), so it reached no channel. Each
#                      read is now "[index] <object> .Key -> value", a write
#                      "[newindex] <object> .Key = value", and a read that
#                      raised "<did not return>".
#   --envdump-exact    numbers in %.17g, so a logged call replays bit-exactly.
#   closed thread      coroutine.create(task.wait), resume(co, 0), close(co):
#                      the wake pushed the elapsed time onto the closed thread,
#                      its status then read "suspended", and Luau printed
#                      "Roblox scheduler: cannot resume dead coroutine", which
#                      a client never does. Found on Luraph v15.1.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
file(WRITE "${WORK_DIR}/members.lua"
"local f = Instance.new(\"Folder\")
local k = \"Na\" .. \"me\"
local a, b = f[k], f.ClassName
f.Name = \"x\"
local v = Vector3.new(1, 2, 3)
local x = v.X
pcall(function() return f.Nope end)
local n = math.sqrt(2) + 0.1
print(n)
local co = coroutine.create(task.wait)
coroutine.resume(co, 0)
coroutine.close(co)
task.wait(0.1)
print(\"done\")
")
execute_process(
    COMMAND "${EXECUTABLE}" --executor --envdump-members --envdump-exact --capture-dir "${WORK_DIR}" "${WORK_DIR}/members.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr TIMEOUT 120)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "the run failed (${result}):\n${stdout}\n${stderr}")
endif()
string(FIND "${stderr}" "cannot resume dead coroutine" dead)
if(NOT dead EQUAL -1)
    message(FATAL_ERROR "the scheduler resumed a closed thread:\n${stderr}")
endif()
string(FIND "${stdout}" "done" finished)
if(finished EQUAL -1)
    message(FATAL_ERROR "the script did not finish:\n${stdout}\n${stderr}")
endif()
file(READ "${WORK_DIR}/log.txt" log)
foreach(expected
        "[index] (userdata: "
        "class: Folder, path: Folder) .Name  -> \"Folder\""
        "class: Folder, path: Folder) .ClassName  -> \"Folder\""
        "[newindex] (userdata: "
        ".Name = \"x\""
        "[index] (Vector3: 1, 2, 3) .X  -> 1"
        ".Nope  -> <did not return>"
        "print(1.5142135623730952)")
    string(FIND "${log}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "the member log lacks: ${expected}\n--- log ---\n${log}")
    endif()
endforeach()
message(STATUS "envdump members: property reads/writes logged with values; exact numbers; a closed thread is not resumed")
