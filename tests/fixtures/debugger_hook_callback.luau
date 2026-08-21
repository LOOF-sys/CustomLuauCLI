-- Runs at every stop. Stepping starts on the target's first instruction,
-- before it has defined anything, so the checks wait for `probe` to exist and
-- then run once.
if checksDone then
    resume({})
    return
end

local env = xdebug.getfenv()
assert(type(env) == "table", "xdebug.getfenv must return a table")
if type(env.probe) ~= "function" or type(env.restorable) ~= "function" then
    -- step, not resume: resuming leaves stepping off, and this callback would
    -- never see the frame where probe exists.
    step({})
    return
end
checksDone = true

for _, name in ipairs({
    "hookfunc", "restorefunc", "ishooked", "isdbghooked",
    "lock", "unlock", "islocked", "getfenv", "addbreak", "removebreak",
}) do
    assert(type(xdebug[name]) == "function", "missing xdebug." .. name)
end

-- islocked() reports a lock held by *another* debugging thread, so the holder
-- never sees its own lock reported back at it.
assert(xdebug.islocked() == false, "a fresh mutex must not read as locked")
assert(xdebug.lock() == true, "lock did not report success")
assert(xdebug.islocked() == false, "own lock must not read as locked")
assert(xdebug.unlock() == true, "unlock did not report success")
assert(xdebug.unlock() == false, "a second unlock must report no release")
print("LOCK-OK")

local target = env.probe
assert(xdebug.ishooked(target) == false, "probe is hooked before anything hooked it")
assert(xdebug.isdbghooked(target) == false, "probe reads as debugger-hooked too early")

xdebug.hookfunc(target, function()
    return "HOOKED-RESULT"
end)

assert(xdebug.ishooked(target) == true, "ishooked is false after hookfunc")
assert(xdebug.isdbghooked(target) == true, "isdbghooked is false after a debugger hookfunc")
print("HOOK-OK")

-- xdebug.hookfunc conceals the hook: the debug queries still answer for the
-- original proto, so the hook cannot be found by reading constants.
local constants = debug.getconstants(target)
local sawOriginal, sawHook = false, false
for _, value in pairs(constants) do
    if value == "ORIGINAL-RESULT" then sawOriginal = true end
    if value == "HOOKED-RESULT" then sawHook = true end
end
assert(sawOriginal, "getconstants did not answer for the original proto")
assert(not sawHook, "getconstants leaked the hook's constants")
print("CONCEAL-OK")

-- restorefunction from debugger level does undo a debugger hook. `probe` is
-- deliberately left hooked so the target can prove a plain script cannot.
local restorable = env.restorable
assert(type(restorable) == "function", "restorable not reachable through the script env")
xdebug.hookfunc(restorable, function()
    return "SECOND-HOOKED"
end)
assert(xdebug.ishooked(restorable) == true, "restorable did not take the hook")
assert(restorefunction(restorable) == nil, "restorefunction must always return nil")
assert(xdebug.ishooked(restorable) == false, "restorefunction left the hook in place")
print("RESTORE-OK")

resume({})
