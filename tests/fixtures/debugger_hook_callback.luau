--!nolint
-- The setup runs once, before the guest defines `probe`. A per-line execution
-- handler waits until `probe` exists, hooks it from debugger level, checks the
-- concealment split, then disconnects itself so it fires only once.

local reg
local done = false
reg = xdebug.connect("execution", function(context, reason)
    if done then context.resume() return end
    local env = xdebug.getfenv()
    if type(env.probe) ~= "function" or type(env.restorable) ~= "function" then
        context.resume()
        return
    end
    done = true

    for _, name in ipairs({ "hookfunc", "restorefunc", "ishooked", "isdbghooked", "getfenv" }) do
        assert(type(xdebug[name]) == "function", "missing xdebug." .. name)
    end

    local target = env.probe
    assert(xdebug.ishooked(target) == false, "probe is hooked before anything hooked it")
    xdebug.hookfunc(target, function()
        return "HOOKED-RESULT"
    end)
    assert(xdebug.ishooked(target) == true, "ishooked is false after hookfunc")
    assert(xdebug.isdbghooked(target) == true, "isdbghooked is false after a debugger hookfunc")
    print("HOOK-OK")

    -- xdebug.hookfunc conceals the hook FROM THE GUEST, never from the debugger.
    -- At debugger level the debug functions are stock: getconstants reports the
    -- real (dispatch) proto, not the concealed original. The guest-side
    -- concealment is asserted from the target script itself.
    local constants = debug.getconstants(target)
    local sawOriginal = false
    for _, value in pairs(constants) do
        if value == "ORIGINAL-RESULT" then sawOriginal = true end
    end
    assert(not sawOriginal, "the debugger must see the real hooked proto, not the concealed original")
    print("CONCEAL-OK")

    -- A debugger hook is the debugger's to undo, from debugger level.
    local restorable = env.restorable
    xdebug.hookfunc(restorable, function()
        return "SECOND-HOOKED"
    end)
    assert(xdebug.ishooked(restorable) == true, "restorable did not take the hook")
    assert(xdebug.restorefunc(restorable) == nil, "restorefunc must always return nil")
    assert(xdebug.ishooked(restorable) == false, "restorefunc left the hook in place")
    print("RESTORE-OK")

    xdebug.disconnect(reg)
    context.resume()
end, "line")
print("HOOK-SETUP-DONE")
