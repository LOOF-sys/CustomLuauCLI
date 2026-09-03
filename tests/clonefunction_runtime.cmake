# clonefunction, for BOTH C and Lua functions.
#
# The C half used to hand back the SAME object (`lua_pushvalue`), so
# `clonefunction(print) == print` was true. That failed the distinctness
# property executors are tested on, and -- worse -- meant there was no hook
# isolation for C functions at all, because there was only ever one object.
#
# The clone deliberately SHARES the underlying lua_CFunction pointer. That makes
# it behave like the original, and it keeps a cloned call attributable in the
# environment log, which names an unrecognised C closure by falling back to that
# pointer. Both directions matter, so the fixture checks behaviour AND isolation.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

if(NOT EXISTS "${SOURCE}")
    message(FATAL_ERROR "SOURCE does not exist:\n  ${SOURCE}")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor -O0 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE run_output
    ERROR_VARIABLE run_error
    RESULT_VARIABLE run_result)

if(NOT run_result EQUAL 0)
    message(FATAL_ERROR "custom-luau failed (${run_result}):\n${run_output}\n${run_error}")
endif()

set(combined "${run_output}${run_error}")

if(combined MATCHES "\nFAIL ")
    message(FATAL_ERROR "clonefunction assertions failed:\n${combined}")
endif()

foreach(expected
        # distinctness -- the C line was FALSE before the fix
        "ok   C clone is a new object = true"
        "ok   Lua clone is a new object = true"
        # behaviour is unchanged by cloning
        "ok   cloned string.rep agrees = qqq"
        "ok   cloned tostring agrees = 42"
        "ok   cloned table.concat agrees = a+b"
        # hook isolation, which did not exist for C functions at all
        "ok   hooked C clone is hooked = HOOKED"
        "ok   C original is untouched = ABC"
        # and both directions for Lua functions
        "ok   hooked Lua clone is hooked = HOOKED:1"
        "ok   Lua original is untouched = ORIG:1"
        "ok   clone does not follow original = O2:1"
        "CLONEFUNCTION OK")
    string(FIND "${combined}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "expected line not found: ${expected}\n--- output ---\n${combined}")
    endif()
endforeach()

# *** The log must still NAME a cloned call. *** This is the half that a
# "make the clone distinct" change breaks if the lua_CFunction pointer is not
# shared, and it would break silently -- the clone still works, it just stops
# being attributable, which is invisible until someone reads a log and finds "?"
# where a name belongs.
file(WRITE "${WORK_DIR}/attrib.lua"
"local cp = clonefunction(print)
local crep = clonefunction(string.rep)
cp(crep(\"q\", 3))
")
execute_process(
    COMMAND "${EXECUTABLE}" --executor --envdump 0 true --capture-dir "${WORK_DIR}" "${WORK_DIR}/attrib.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE a_out
    ERROR_VARIABLE a_err
    RESULT_VARIABLE a_res)
if(NOT a_res EQUAL 0)
    message(FATAL_ERROR "attribution run failed (${a_res}):\n${a_out}\n${a_err}")
endif()
if(NOT EXISTS "${WORK_DIR}/log.txt")
    message(FATAL_ERROR "attribution run wrote no log.txt")
endif()
file(READ "${WORK_DIR}/log.txt" attrib_log)
foreach(expected "string.rep(" "print(")
    string(FIND "${attrib_log}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "a call made through a CLONE was not attributed to ${expected} -- the "
            "clone is no longer sharing its lua_CFunction pointer.\n${attrib_log}")
    endif()
endforeach()

# *** A CLONE OF A HOOKED FUNCTION MUST STILL DISPATCH TO THAT HOOK. ***
#
# Cloning copies the closure's innards, and for a hooked function those innards
# ARE the trampoline. But the hook is found by looking the RUNNING CLOSURE up in
# the hook table, and the clone was never a key there, so calling it raised
# "hook dispatch found no hook" -- for C and Lua targets alike. Obfuscators clone
# their library set after hooking it, so this fired on real samples, where it
# looked like the hooked function itself (loadstring) was broken.
#
# Restoring one must not disturb the other: the clone holds its OWN ref to the
# same original, so restorefunction cannot leave the other dangling.
file(WRITE "${WORK_DIR}/hooked_clone.lua"
"local out = clonefunction(print)
local n = 0
hookfunction(print, function(...) n = n + 1 end)
local cC = clonefunction(print)
local okC, eC = pcall(cC, \"x\")
out(\"C clone-of-hooked ok = \" .. tostring(okC) .. \" err = \" .. tostring(eC))
out(\"C hook saw = \" .. tostring(n))
out(\"C clone is distinct = \" .. tostring(cC ~= print))
restorefunction(print)
local ok2 = pcall(cC, \"y\")
out(\"C clone survives restore = \" .. tostring(ok2) .. \" hook saw = \" .. tostring(n))
local function tgt(a) return \"ORIG:\" .. tostring(a) end
hookfunction(tgt, function(a) return \"HOOKED:\" .. tostring(a) end)
local cL = clonefunction(tgt)
local okL, rL = pcall(cL, 2)
out(\"L clone-of-hooked ok = \" .. tostring(okL) .. \" r = \" .. tostring(rL))
restorefunction(tgt)
local ok3, r3 = pcall(cL, 3)
out(\"L clone survives restore = \" .. tostring(ok3) .. \" r = \" .. tostring(r3))
out(\"L original restored = \" .. tostring(tgt(4)))
")
execute_process(
    COMMAND "${EXECUTABLE}" --executor -O0 "${WORK_DIR}/hooked_clone.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE h_out
    ERROR_VARIABLE h_err
    RESULT_VARIABLE h_res)
if(NOT h_res EQUAL 0)
    message(FATAL_ERROR "hooked-clone run failed (${h_res}):
${h_out}${h_err}")
endif()
set(h_combined "${h_out}${h_err}")
foreach(expected
        # the regression itself -- both were "hook dispatch found no hook"
        "C clone-of-hooked ok = true err = nil"
        "L clone-of-hooked ok = true r = HOOKED:2"
        # the clone really reaches the hook, rather than silently doing nothing
        "C hook saw = 1"
        # cloning still yields a distinct object
        "C clone is distinct = true"
        # and restoring the original leaves the clone's hook intact, not dangling
        "C clone survives restore = true hook saw = 2"
        "L clone survives restore = true r = HOOKED:3"
        "L original restored = ORIG:4")
    string(FIND "${h_combined}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "clone-of-a-hooked-function regression: expected
  ${expected}
"
            "--- output ---
${h_combined}")
    endif()
endforeach()
