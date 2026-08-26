-- Target for the xdebug hook/lock regression. The debugger callback hooks
-- `probe` from debugger level while this script is stopped; everything after
-- the stop observes what that hook did.
local function original()
    return "ORIGINAL-RESULT"
end

local function secondOriginal()
    return "SECOND-ORIGINAL"
end

probe = original
restorable = secondOriginal

local marker = 0
marker = marker + 1

print("TARGET-CALL", probe())

-- The guest, unlike the debugger, gets the concealed view: reading the hooked
-- function's constants answers for the original proto, so a script cannot detect
-- the hook this way even though calling it runs the hook.
local guestConstants = debug.getconstants(probe)
local guestSawOriginal = false
for _, value in pairs(guestConstants) do
    if value == "ORIGINAL-RESULT" then guestSawOriginal = true end
end
assert(guestSawOriginal, "guest getconstants must be concealed to the original proto")
print("GUEST-CONCEAL-OK")

-- A plain script must not be able to undo a hook the debugger installed, and
-- must not be able to tell that it failed from the return value.
local restoreResult = restorefunction(probe)
print("SCRIPT-RESTORE-RETURN", tostring(restoreResult))
print("AFTER-SCRIPT-RESTORE", probe())

-- The debugger hooked this one and put it back from debugger level, so the
-- original body must be what runs.
print("AFTER-DEBUGGER-RESTORE", restorable())

print("hook-target-ok")
