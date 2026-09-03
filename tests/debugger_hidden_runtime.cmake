# The debugger must be INVISIBLE to the program it is debugging.
#
# `xdebug` used to be installed with lua_setglobal, which put the whole debugger
# API into the guest's environment. Two problems, both measured before the fix:
#
#   * a guest could SEE it (`typeof(xdebug)` was "table") and therefore call it
#     -- read the debugger's surface, hook functions, unlock what the host
#     locked. The thing being observed could disarm the observer.
#   * no real Roblox client has a global named `xdebug`, so its presence was a
#     one-index tamper tell for any sample that bothers to look.
#
# The table now lives in the registry, which Lua code cannot reach, and is put
# into the debugger's callback environment explicitly. This test pins BOTH
# directions: the guest must not find it, and the debugger must still have it --
# a "fix" that hid it from everyone would break the debugger and still pass a
# one-sided check.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

# The debugger's setup script: it must have the full API, and it must still see
# the REAL host functions after the guest shadows them.
file(WRITE "${WORK_DIR}/setup.lua"
"local fired = 0
print(\"DBG-XDEBUG \" .. tostring(xdebug ~= nil))
print(\"DBG-CONNECT \" .. type(xdebug and xdebug.connect))
xdebug.connect(\"monitor\", function(context, reason)
    fired = fired + 1
    if fired == 1 then
        print(\"DBG-FIRED true\")
        print(\"DBG-REAL-REP \" .. tostring(string.rep(\"z\", 3) == \"zzz\"))
    end
end, \"calls\")
")

# The guest: hunts for the debugger every way it reasonably can.
file(WRITE "${WORK_DIR}/guest.lua"
"local env = getfenv()
print(\"GUEST-XDEBUG \" .. tostring(xdebug ~= nil))
print(\"GUEST-RAWGET \" .. tostring(rawget(env, \"xdebug\") ~= nil))
local hits = {}
for k, v in pairs(env) do
    if tostring(k):lower():find(\"debug\") and tostring(k) ~= \"debug\" then
        hits[#hits + 1] = tostring(k)
    end
    if type(v) == \"table\" then
        for k2 in pairs(v) do
            local s = tostring(k2)
            if s == \"connect\" or s == \"hookfunc\" or s == \"secure_call\" then
                hits[#hits + 1] = tostring(k) .. \".\" .. s
            end
        end
    end
end
print(\"GUEST-REACHABLE \" .. tostring(#hits))
print(\"GUEST-DONE true\")
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor --debugger "${WORK_DIR}/setup.lua" "${WORK_DIR}/guest.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE run_output
    ERROR_VARIABLE run_error
    RESULT_VARIABLE run_result)

if(NOT run_result EQUAL 0)
    message(FATAL_ERROR "custom-luau failed (${run_result}):\n${run_output}\n${run_error}")
endif()

set(combined "${run_output}${run_error}")

foreach(expected
        # the debugger keeps its API and its uncorrupted view ...
        "DBG-XDEBUG true"
        "DBG-CONNECT function"
        "DBG-FIRED true"
        "DBG-REAL-REP true"
        # ... and the guest finds nothing, by any route
        "GUEST-XDEBUG false"
        "GUEST-RAWGET false"
        "GUEST-REACHABLE 0"
        # the guest actually ran to completion, so the checks above are not
        # passing because the script died early
        "GUEST-DONE true")
    string(FIND "${combined}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "expected line not found: ${expected}\n--- output ---\n${combined}")
    endif()
endforeach()

# *** AND THE ENV LOG MUST NOT ATTRIBUTE THE DEBUGGER'S WORK TO THE GUEST. ***
#
# This is a SECOND way the debugger becomes visible, and it was broken while the
# first was fixed. Every exclusion asked `debuggerInCallback()` -- "is an xdebug
# callback firing right now" -- which is false for the most common way debugger
# code runs: a HOOK it installed, executing during guest execution. A one-line
# hook body produced seven entries attributed to the guest, and the call totals
# counted them.
#
# The earlier version of this test missed it by only exercising the callback and
# setup paths, which were both already guarded. The hook path is the one that
# matters, so it is exercised explicitly here.
# NOTE the xdebug.getfenv(): the debugger's environment holds its OWN function
# objects now, so hooking the setup script's `string.rep` hooks the debugger's
# copy and the guest never sees it. Reaching the program under inspection goes
# through its environment explicitly. That separation is the point -- see
# pushIsolatedValue in RobloxDebugger.cpp -- and this test hooks the guest's
# function so the leak check below still has something to be vacuous about.
file(WRITE "${WORK_DIR}/hook_setup.lua"
"xdebug.hookfunc(xdebug.getfenv().string.rep, function(s, n)
    local marker = string.upper(\"HOOKMARKER\")
    local j = table.concat({marker, tostring(n)}, \"|\")
    local t = tonumber(\"7\")
    return \"HOOKED\"
end)
")
file(WRITE "${WORK_DIR}/hook_guest.lua"
"local a = string.rep(\"ab\", 2)
print(\"guest got:\", a)
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor --debugger "${WORK_DIR}/hook_setup.lua"
            --envdump 0 true nested true --capture-dir "${WORK_DIR}"
            "${WORK_DIR}/hook_guest.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE hook_out
    ERROR_VARIABLE hook_err
    RESULT_VARIABLE hook_res)
if(NOT hook_res EQUAL 0)
    message(FATAL_ERROR "hook run failed (${hook_res}):
${hook_out}
${hook_err}")
endif()
if(NOT EXISTS "${WORK_DIR}/log.txt")
    message(FATAL_ERROR "hook run wrote no log.txt")
endif()
file(READ "${WORK_DIR}/log.txt" hook_log)

# The hook must actually have RUN, or this proves nothing.
string(FIND "${hook_out}${hook_err}" "guest got:	HOOKED" hook_ran)
if(hook_ran EQUAL -1)
    string(FIND "${hook_out}${hook_err}" "HOOKED" hook_ran)
endif()
if(hook_ran EQUAL -1)
    message(FATAL_ERROR
        "the debugger's hook did not fire, so the leak check is vacuous:
"
        "${hook_out}${hook_err}")
endif()

# Nothing the hook body touched may appear.
foreach(leak "string.upper" "HOOKMARKER" "tonumber" "hook_setup.lua")
    string(FIND "${hook_log}" "${leak}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR
            "the env log attributed the DEBUGGER's own work to the guest "
            "(found \"${leak}\"). A debugger-installed hook runs during guest "
            "execution, so debuggerInCallback() is false and the exclusion must "
            "also ask debuggerEnvIsCalling().
--- log ---
${hook_log}")
    endif()
endforeach()

# The GUEST's own call to the hooked function must still be there -- an
# exclusion that swallowed it would pass every check above and be useless.
string(FIND "${hook_log}" "string.rep(" kept)
if(kept EQUAL -1)
    message(FATAL_ERROR
        "the guest's own call to string.rep was dropped -- the exclusion is too "
        "wide.
--- log ---
${hook_log}")
endif()


# *** A CONCEALED HOOK MUST SURVIVE clonefunction AND STAY INVISIBLE. ***
#
# xdebug.hookfunc conceals the debugger's hook: every debug query about the
# function answers for the ORIGINAL, so the guest cannot see it has been hooked.
# clonefunction interacts with that in two ways, and both were wrong:
#
#   * the clone carries the trampoline but was never a key in the hook table, so
#     calling it raised "hook dispatch found no hook". That error is itself a
#     TAMPER TELL -- no real executor emits it -- so a sample that clones a
#     function and calls it under pcall had a one-branch debugger detector.
#   * a clone that did dispatch still had to keep the concealment, or
#     debug.info on it would report "hooktrampoline" and give the guest the
#     same tell by another route.
#
# This pins both, and it is deliberately anti-vacuous: it asserts the hook
# actually FIRED on the original AND on the clone, because a hook that silently
# stopped being installed would otherwise satisfy every invisibility check
# trivially.
file(WRITE "${WORK_DIR}/conceal_guest.lua"
"function victim(a) return a * 2 end
local before = debug.info(victim, \"s\")
loadstring(\"return 1\")
local after = debug.info(victim, \"s\")
local c = clonefunction(victim)
local csrc = debug.info(c, \"s\")
print(\"SRC-STABLE \" .. tostring(after == before))
print(\"CLONE-SRC-STABLE \" .. tostring(csrc == before))
print(\"NO-TRAMPOLINE \" .. tostring(not (tostring(after):find(\"hooktrampoline\") or tostring(csrc):find(\"hooktrampoline\"))))
local ok1, r1 = pcall(victim, 5)
local ok2, r2 = pcall(c, 5)
print(\"ORIG-CALL \" .. tostring(ok1) .. \" \" .. tostring(r1))
print(\"CLONE-CALL \" .. tostring(ok2) .. \" \" .. tostring(r2))
")

file(WRITE "${WORK_DIR}/conceal_setup.lua"
"local genv = xdebug.getfenv()
local done = false
local old
old = xdebug.hookfunc(genv.loadstring, function(...)
    if not done and type(genv.victim) == \"function\" then
        done = true
        local prev
        prev = xdebug.hookfunc(genv.victim, function(a)
            print(\"DBG-FIRED\")
            return prev(a)
        end)
    end
    return old(...)
end)
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor -O0 --debugger "${WORK_DIR}/conceal_setup.lua"
            "${WORK_DIR}/conceal_guest.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE c_out
    ERROR_VARIABLE c_err
    RESULT_VARIABLE c_res)
if(NOT c_res EQUAL 0)
    message(FATAL_ERROR "concealed-clone run failed (${c_res}):\n${c_out}${c_err}")
endif()
set(c_all "${c_out}${c_err}")

# Anti-vacuous FIRST: the hook has to be live on both objects, or every
# invisibility assertion below is satisfied by a hook that never installed.
string(REGEX MATCHALL "DBG-FIRED" c_fired "${c_all}")
list(LENGTH c_fired c_fired_count)
if(c_fired_count LESS 2)
    message(FATAL_ERROR
        "the concealed hook fired ${c_fired_count} time(s), expected 2 -- once for "
        "the original and once for the clone. The invisibility checks below "
        "cannot discriminate unless the hook is actually installed on both.\n"
        "--- output ---\n${c_all}")
endif()

foreach(expected
        # the hook is invisible to the guest, before and after, original and clone
        "SRC-STABLE true"
        "CLONE-SRC-STABLE true"
        "NO-TRAMPOLINE true"
        # and calling either one works -- this is the regression that raised
        # "hook dispatch found no hook", which was a detection channel of its own
        "ORIG-CALL true 10"
        "CLONE-CALL true 10")
    string(FIND "${c_all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "a concealed debugger hook became visible to the guest, or the clone "
            "of a hooked function stopped working: expected\n  ${expected}\n"
            "--- output ---\n${c_all}")
    endif()
endforeach()

# The two strings that must never reach a guest at all.
foreach(tell "hooktrampoline" "hook dispatch found no hook")
    string(FIND "${c_out}" "${tell}" leaked)
    if(NOT leaked EQUAL -1)
        message(FATAL_ERROR
            "the guest saw \"${tell}\" -- the debugger is detectable.\n${c_all}")
    endif()
endforeach()

# *** A GUEST TRACEBACK TAKEN UNDER A CONCEALED HOOK MUST NOT SHOW IT. ***
#
# The debug.info checks above ask about a function. This asks the other question:
# while guest code is RUNNING underneath the debugger's hook, what does its own
# debug.traceback show? Samples take tracebacks for anti-tamper, so this is a
# realistic channel, and it is a different code path from the per-function
# queries -- the stealth stack walker rather than resolveConcealed.
#
# Two things must hold, and the second is the one that regresses quietly:
#   * no "hooktrampoline" frame and no debugger chunk name in the text, and
#   * the same NUMBER of frames as an unhooked run, so a sample that merely
#     counts stack depth cannot see the hook either.
file(WRITE "${WORK_DIR}/tb_guest.lua"
"function victim(a)
  local tb = debug.traceback(\"\", 1)
  print(\"TB-HAS-TRAMPOLINE \" .. tostring(tb:find(\"hooktrampoline\") ~= nil))
  print(\"TB-HAS-DBG \" .. tostring(tb:find(\"tb_setup\") ~= nil))
  print(\"TB-LINES \" .. tostring(select(2, tb:gsub(\"\\n\", \"\\n\"))))
  return a
end
loadstring(\"return 1\")
victim(1)
")

file(WRITE "${WORK_DIR}/tb_setup.lua"
"local genv = xdebug.getfenv()
local done = false
local oldLS
oldLS = xdebug.hookfunc(genv.loadstring, function(...)
    if not done and type(genv.victim) == \"function\" then
        done = true
        local prev
        prev = xdebug.hookfunc(genv.victim, function(a)
            print(\"TB-HOOK-FIRED\")
            return prev(a)
        end)
    end
    return oldLS(...)
end)
")
file(WRITE "${WORK_DIR}/tb_noop.lua" "local _ = xdebug.getfenv()\n")

execute_process(
    COMMAND "${EXECUTABLE}" --executor -O0 --debugger "${WORK_DIR}/tb_setup.lua"
            "${WORK_DIR}/tb_guest.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE tb_hooked OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_VARIABLE tb_hooked_err
    RESULT_VARIABLE tb_res1)
execute_process(
    COMMAND "${EXECUTABLE}" --executor -O0 --debugger "${WORK_DIR}/tb_noop.lua"
            "${WORK_DIR}/tb_guest.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE tb_plain OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_VARIABLE tb_plain_err
    RESULT_VARIABLE tb_res2)
if(NOT tb_res1 EQUAL 0 OR NOT tb_res2 EQUAL 0)
    message(FATAL_ERROR
        "traceback stealth run failed (${tb_res1}/${tb_res2}):\n"
        "${tb_hooked}${tb_hooked_err}\n---\n${tb_plain}${tb_plain_err}")
endif()

# Anti-vacuous: without a hook actually firing, every assertion below is trivially
# satisfied -- an unhooked run passes them all.
string(FIND "${tb_hooked}" "TB-HOOK-FIRED" tb_fired)
if(tb_fired EQUAL -1)
    message(FATAL_ERROR
        "the concealed hook never fired, so this test cannot discriminate: an "
        "unhooked run satisfies every check below.\n${tb_hooked}")
endif()

foreach(expected "TB-HAS-TRAMPOLINE false" "TB-HAS-DBG false")
    string(FIND "${tb_hooked}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "a guest traceback taken under a concealed hook exposed the debugger: "
            "expected ${expected}\n--- hooked ---\n${tb_hooked}")
    endif()
endforeach()

# The frame COUNT must match the unhooked run exactly.
string(REGEX MATCH "TB-LINES ([0-9]+)" _m "${tb_hooked}")
set(tb_n_hooked "${CMAKE_MATCH_1}")
string(REGEX MATCH "TB-LINES ([0-9]+)" _m2 "${tb_plain}")
set(tb_n_plain "${CMAKE_MATCH_1}")
if(NOT tb_n_hooked STREQUAL tb_n_plain OR tb_n_hooked STREQUAL "")
    message(FATAL_ERROR
        "guest stack DEPTH differs under a concealed hook (${tb_n_hooked} frames vs "
        "${tb_n_plain} unhooked) -- a sample that counts frames can detect the "
        "debugger even though the frame text is clean.\n"
        "--- hooked ---\n${tb_hooked}\n--- plain ---\n${tb_plain}")
endif()
