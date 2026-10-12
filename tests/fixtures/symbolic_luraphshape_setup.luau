-- Setup for tests/symbolic_luraphshape_runtime.cmake. DECLARE_CODE and
-- ONLY_MAIN are substituted by the test: DECLARE_CODE true declares the toy
-- VM's instruction and operand arrays as `code` (false is the control run that
-- shows what that changes); ONLY_MAIN true keeps every virtual function but
-- main out of the events.
local declareCode = DECLARE_CODE
-- ONLY_MAIN: symbolic.options(1, { only = { main's opcode array } }) -- events
-- only from the main virtual function; double is tracked but says nothing.
local onlyMain = ONLY_MAIN
local env = xdebug.getfenv()
local started = false

-- The engine is enabled from the first activation's pcall(interpreter): its
-- wrapper F is suspended in that pcall for the whole of its virtual run.
local monitor
monitor = xdebug.connect("monitor", function(context)
	local interp = context.args[1]
	if not started and type(interp) == "function" and select(2, debug.info(context.fn, "a")) then
		started = true
		xdebug.disconnect(monitor)
		local F = context.fn
		local inside
		inside = xdebug.connect("operation", function(c)
			xdebug.disconnect(inside)
			local up = {}
			for _, u in c.upvalues do
				up[u.name] = u.index
			end
			symbolic.vcontext(1,
				{ "container", upvalue = up.stk, proto = interp, name = "Stk", shared = false },
				{ "container", upvalue = up.env, proto = interp, name = "Env" }
			)
			if declareCode then
				for _, name in { "ops", "A", "B", "C" } do
					symbolic.vcontext(1, { "code", upvalue = up[name], proto = interp, name = "Code_" .. name })
				end
			end
			-- the vpc rule is on the wrapper F: an interpreter frame resolves
			-- to its F, and F's return is the virtual return
			local ops = debug.getupvalues(interp)[up.ops]
			local opsInF
			local fups = debug.getupvalues(F)
			for i = 1, fups.n do
				if rawequal(fups[i], ops) then
					opsInF = i
				end
			end
			symbolic.vpc(1, { ["local"] = "pc", proto = F }, { "upvalue", opsInF, proto = F })
			if onlyMain then
				symbolic.options(1, { only = { ops } })
			end
			c.resume()
		end, "index", interp)
		symbolic.accelerate(1, true)
	end
	context.resume()
end, "calls", env.pcall)

xdebug.fend(function(ok, reason)
	print("[fend]", ok, reason)
	local listing = symbolic.decompile(1)[1] -- thread 1's program
	writefile("decompiled.lua", listing)
	print("[sym] listing begin")
	print(listing)
	print("[sym] listing end")
end)
