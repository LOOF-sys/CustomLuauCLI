--!nolint
-- Arms every breakpoint from Lua, on the first instruction of the debugged
-- thread, so the command line only has to name this file.

if context.event == "init" then
    xdebug.addbreak("table",  { name = "config", access = "both" })
    xdebug.addbreak("global", { name = "armedGlobal", access = "write" })
    xdebug.addbreak("line",   { line = 12 })

    -- Arm one and take it straight back off, to prove removebreak matches on
    -- the value it was created with.
    xdebug.addbreak("global", { name = "neverWatched", access = "write" })
    local removed = xdebug.removebreak("global", { name = "neverWatched" })
    print("INIT-ARMED removed=" .. tostring(removed) .. " count=" .. tostring(#xdebug.list()))
    resume()
    return
end

print(string.format("INIT-STOP kind=%s event=%s name=%s key=%s line=%d",
    context.kind, context.event, tostring(context.name), tostring(context.key), context.line))
resume()
