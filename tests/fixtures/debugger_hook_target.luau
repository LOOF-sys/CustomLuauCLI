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

-- A plain script must not be able to undo a hook the debugger installed, and
-- must not be able to tell that it failed from the return value.
local restoreResult = restorefunction(probe)
print("SCRIPT-RESTORE-RETURN", tostring(restoreResult))
print("AFTER-SCRIPT-RESTORE", probe())

-- The debugger hooked this one and put it back from debugger level, so the
-- original body must be what runs.
print("AFTER-DEBUGGER-RESTORE", restorable())

print("hook-target-ok")
