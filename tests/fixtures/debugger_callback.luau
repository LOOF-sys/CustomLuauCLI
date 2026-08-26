--!nolint
-- Setup for the debugger regression: register handlers that exercise
-- (context, reason), the writable context, control flow, and the introspection
-- the context carries back into the interrupted program.

xdebug.connect("watch", function(context, reason)
    print(string.format("STOP kind=%s reason=%s name=%s value=%s line=%d",
        context.kind, reason, tostring(context.name), tostring(context.value), context.line))

    -- The context carries the stopped frame's constants and its running env.
    if type(context.constants) == "table" then print("HAS-CONSTANTS " .. reason) end
    if type(context.env) == "table" then print("HAS-ENV " .. reason) end

    -- The stopped function is reachable without level arithmetic, and the level
    -- raw debug.info needs agrees with it.
    if context.fn ~= nil and context.fn == debug.info(context.stacklevel, "f") then
        print("FN-MATCH " .. context.kind)
    end

    -- Frames and locals are numbered from the stopped frame.
    if context.frames[1] ~= nil and context.frames[1].line == context.line then
        print("FRAME-ALIGNED " .. context.kind)
    end

    -- Writing through the context reaches the interrupted thread.
    if reason == "write" and context.value == 42 then
        context.value = 999
        print("VALUE-INTERCEPTED")
    end

    context.resume()
end, "smokeGlobal", "access")

xdebug.connect("monitor", function(context, reason)
    print("ERROR reason=" .. reason .. " message=" .. tostring(context.error):gsub("^.-:%d+: ", ""))
    context.resume()
end, "error")

print("SETUP-DONE")
