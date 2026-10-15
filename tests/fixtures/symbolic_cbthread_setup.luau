-- Setup for tests/symbolic_cbthread_runtime.cmake. CB_NEST and JCC_IN_CB are
-- substituted by the test (-1 none, 1 one level):
--   symbolic.jcc(1, 300, CB_NEST, -1, cb): the run's jumps, 300 instructions a
--     path; a callback handed to C on such a path is probed CB_NEST levels deep
--   symbolic.callbacks(1, 2000, -1, JCC_IN_CB, cb): a callback handed to C is
--     run on a thread of its own, with what cb returns as its arguments; its
--     own jumps are explored JCC_IN_CB levels deep
local mainThread = coroutine.running()
symbolic.vcontext(1, { ["local"] = "R", proto = { name = "vm" }, name = "R" },
	{ ["local"] = "env", proto = { name = "vm" }, name = "Env" })
symbolic.accelerate(1, true)

symbolic.jcc(1, 300, CB_NEST, -1, function(context)
	-- the thread the jump runs on, and the outermost frame of its stack: on a
	-- callback probe's own thread, the virtual function's closure
	local outermost = context.frames[#context.frames]
	print(string.format("[jcc] pc=%d main=%s outermost=%s cb_nested_max=%d jcc_nested_max=%d", context.jcc.pc,
		tostring(context.thread == mainThread), outermost and tostring(outermost.line) or "?", context.jcc.cb_nested_max,
		context.jcc.jcc_nested_max))
	return true
end)

symbolic.callbacks(1, 2000, -1, JCC_IN_CB, function(context, instructions, history, func)
	local c = context.callback
	print(string.format("[callback] argument=%d level=%d limit=%d cb_nested_max=%d jcc_nested_max=%d main=%s func=%s",
		c.argument, c.level, c.limit, c.cb_nested_max, c.jcc_nested_max, tostring(context.thread == mainThread), type(func)))
	-- For the probe only: the constants table the function closes over, with
	-- one constant changed. The real call later must not see it.
	for index, value in debug.getupvalues(func) do
		if type(value) == "table" and value[1] == "CONST" then
			local copy = table.clone(value)
			copy[4] = 1000
			debug.setupvalue(func, index, copy)
		end
	end
	return true, 40, 2 -- run it, called with 40, 2
end)

xdebug.fend(function()
	for _, x in symbolic.explored(1) do
		print(string.format("[explored] id=%d kind=%s level=%d parent=%d ended=%s thread=%d", x.id, x.kind, x.level,
			x.parent or 0, x.ended, x.thread))
	end
	-- thread 1: the run, with the probes inline; thread 2: the coroutine
	-- coroutine.wrap made, where the real call ran
	local sources = symbolic.decompile(1)
	print("[sym] threads " .. #sources)
	print("[sym] listing begin")
	print(sources[1])
	print("[sym] listing end")
	print("[sym] thread 2 begin")
	print(sources[2])
	print("[sym] thread 2 end")
end)
