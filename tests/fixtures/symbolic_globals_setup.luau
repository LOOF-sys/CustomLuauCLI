-- Setup for tests/symbolic_globals_runtime.cmake: typed descriptors, globals,
-- vcontext_update and voiding.
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "run" }, name = "V" })
symbolic.vcontext(1, { "global", "counter" }, { "global", "string" })
-- A typed register is the register itself (the untyped {register = n} in
-- vcontext means the container held there).
symbolic.vcontext(1, { "register", "a", proto = { name = "run" }, name = "A" })
symbolic.options(1, { returns = false })

-- Every type parses, and a bad one says what is accepted.
local function typed(label, ...)
	local ok, result = pcall(...)
	print(string.format("[typed] %s %s %s", label, tostring(ok), tostring(result)))
end
local box = { k = 1 }
local mem = buffer.create(8)
typed("container", symbolic.vcontext, 1, { "container", {} })
typed("tableslot", symbolic.vcontext, 1, { "tableslot", { box, "k" } })
typed("bufferslot", symbolic.vcontext, 1, { "tableslot", { mem, 0, 4 } })
typed("register", symbolic.vcontext, 1, { "register", 3, proto = { name = "nothing" } })
typed("upvalue", symbolic.vcontext, 1, { "upvalue", 1, proto = { name = "nothing" } })
typed("held", symbolic.vcontext, 1, { "container", register = 2, proto = { name = "nothing" } })
typed("badtype", symbolic.vcontext, 1, { "bogus", 1 })
typed("badglobal", symbolic.vcontext, 1, { "global", 5 })
typed("badslot", symbolic.vcontext, 1, { "tableslot", box })
local moved = {}
typed("update.container", symbolic.vcontext_update, 1, "container", {}, moved)
local container = symbolic.vcontext(1, { "container", {} })
local again = {}
typed("update.same", function()
	local first = symbolic.vcontext(1, { "container", again })
	return first == symbolic.vcontext_update(1, "container", again, moved)
end)
typed("update.slot", symbolic.vcontext_update, 1, "tableslot", { box, "k" }, { box, "j" })
typed("void.slot", symbolic.vcontext_update, 1, "tableslot", { box, "j" }, nil)
typed("void.again", symbolic.vcontext_update, 1, "tableslot", { box, "j" }, nil)
typed("void.vregs", symbolic.vregs_update, 1, { "tableslot", { mem, 0, 4 } }, nil)
local _ = container

symbolic.accelerate(1, true)

xdebug.connect("monitor", function(context)
	if context.calleename == "print" and context.args[1] == "switch" then
		print("[switch] " .. tostring(symbolic.vcontext_update(1, "global", "counter", "other")))
	elseif context.calleename == "print" and context.args[1] == "void" then
		print("[void] " .. tostring(symbolic.vregs_update(1, { "global", "other" }, nil)))
	end
	context.resume()
end, "calls")

xdebug.connect("monitor", function(context)
	if context.protected == false then
		print("[sym] listing begin")
		print(symbolic.decompile(1)[1]) -- thread 1's source; the assemblies are the second result
		print("[sym] listing end")
	end
	context.resume()
end, "error")
