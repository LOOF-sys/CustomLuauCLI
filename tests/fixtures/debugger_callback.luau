--!nolint
-- Callback for the debugger regression test. Every stop prints one line the
-- cmake driver asserts on, and the run exercises the parts of `context` that
-- reach back into the interrupted program.

-- The setup call. This target arms its own breakpoints, so there is nothing to
-- do here except let it start.
if context.event == "init" then
    print("INIT-CALLED")
    resume()
    return
end

local n = (report and report.count or 0) + 1

print(string.format("STOP kind=%s event=%s name=%s key=%s value=%s line=%d",
    context.kind, context.event, tostring(context.name), tostring(context.key),
    tostring(context.value), context.line))

-- The stopped function is reachable without level arithmetic, and the level
-- that raw debug.info needs must agree with it.
if context.fn ~= nil and context.fn == debug.info(context.stacklevel, "f") then
    print("FN-MATCH " .. context.kind)
end

-- Frames and locals are numbered from the stopped frame.
if context.frames[1] ~= nil and context.frames[1].line == context.line then
    print("FRAME-ALIGNED " .. context.kind)
end

-- A function that already returned has no frame, so `context.getlocals` falls
-- back to the locals its prototype declares -- and must agree with the answer
-- `debug.getlocals` gives for the same function.
-- A function that already returned has no frame. context.getlocals still
-- reports the locals its prototype declares -- names, with no values -- while
-- debug.getlocals reports the values themselves and so has none to give.
local returned = context.globals.returnedFunction
if returned ~= nil then
    local viaContext = context.getlocals(returned)
    local viaDebug = debug.getlocals(returned)
    if #viaContext == 1 and viaContext[1].name == "ghost"
        and viaContext[1].live == false and viaContext[1].value == nil
        and viaDebug.n == 0 then
        print("DECLARED-LOCALS-AGREE")
    end
end

-- Writing through context reaches the interrupted thread.
if context.kind == "variable" and context.value == 3 then
    for _, record in context.locals do
        if record.name == "counter" then
            record.value = 999
            print("LOCAL-WRITTEN")
        end
    end
end

if context.kind == "table" and context.key == "danger" then
    context.value = "SAFE"
    print("VALUE-INTERCEPTED")
end

resume({ count = n })
