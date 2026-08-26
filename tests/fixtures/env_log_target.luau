--!nolint
-- Target for the --envdump regression test. Every line here is chosen to pin
-- one property of the tracer.

print("traced", 42)                    -- plain environment call with arguments
local part = Instance.new("Part")      -- a call whose result is a reference
local packed = table.create(2, 0)      -- a qualified library name

-- A C closure the script builds itself. Calling newcclosure is an environment
-- interaction; calling what it returns is not, and must not be logged.
local mine = newcclosure(function(x) return x end)
mine("USER_CLOSURE_ARGUMENT")

-- Errors the script swallows.
pcall(function() error("swallowed-by-pcall") end)
xpcall(function() local t = nil return t.field end, function(e) return e end)

-- An error raised inside a C function. The VM's protected-error hook is gated
-- on the thread being yieldable and a C call is not, so this one never reaches
-- it -- and with the results discarded there is nothing on the stack afterwards
-- to infer it from either.
pcall(function() game["not_a_real_member"] = 1 end)
xpcall(function() game["nor_is_this"] = 1 end, function(e) return e end)

print("env-log-target-ok", #packed, part.ClassName)

-- Distinct buffer functions must keep distinct names. Under --executor every
-- reader and writer is replaced by one shared watcher closure, so a tracer that
-- keys names on the lua_CFunction reports all of them under whichever name it
-- saw first. Indirect calls, so the compiler cannot fold them into fastcalls
-- that never reach the call decoder.
local writeByte, readByte, readWord = buffer.writeu8, buffer.readu8, buffer.readu16
local scratch = buffer.create(4)
writeByte(scratch, 0, 65)
writeByte(scratch, 1, 66)
readByte(scratch, 0)
readWord(scratch, 0)
