--!nolint
-- The --debugger setup script. It runs ONCE, before the guest, and registers
-- handlers with xdebug.connect; it is never re-entered per stop. Each handler
-- is function(context, reason, ...) and drives control flow through context.

local function onStop(context, reason)
    print(string.format("STOP kind=%s reason=%s name=%s value=%s line=%d",
        context.kind, reason, tostring(context.name), tostring(context.value), context.line))
    context.resume()
end

xdebug.connect("watch", onStop, "armedGlobal", "access")

-- Register a handler, then disconnect it, to prove the handle round-trips and
-- that a disconnected registration never fires.
local gone = xdebug.connect("watch", function() end, "neverWatched", "write")
print("DISCONNECT ok=" .. tostring(xdebug.disconnect(gone)))

xdebug.connect("execution", function(context, reason)
    if reason == "breakpoint" then
        print("LINE reason=" .. reason)
    end
    context.resume()
end, "line")

print("SETUP-DONE")
