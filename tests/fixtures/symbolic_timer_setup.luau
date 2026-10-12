-- Setup for tests/symbolic_timer_runtime.cmake. The timer's mode and amount
-- come from the test (TIMER_MODE/TIMER_AMOUNT are substituted into a copy).
symbolic.vcontext(1, { ["local"] = "R", proto = { name = "spin" }, name = "R" })
symbolic.accelerate(1, true)

local fired = 0
xdebug.connect("timer", function(context)
	fired += 1
	print(string.format("[timer] %s fired=%d hits=%d instructions=%d line=%d",
		context.mode, fired, context.hits, context.instructions, context.line))
	if fired == 3 then
		context.fexit("stopped by timer")
	end
	context.resume()
end, "TIMER_MODE", TIMER_AMOUNT)

xdebug.connect("monitor", function(context)
	if context.protected == false then
		print("[end] " .. tostring(context.error):match("^[^\n]*"))
		print(symbolic.decompile(1)[1]) -- thread 1's source; the assemblies are the second result
	end
	context.resume()
end, "error")
