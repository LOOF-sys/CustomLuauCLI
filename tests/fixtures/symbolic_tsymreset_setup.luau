-- Setup for tests/symbolic_tsymreset_runtime.cmake. DO_RESET is substituted
-- by the test: false is the control, with the T-symbols left alone.
local reset = DO_RESET
symbolic.vcontext(1, { ["local"] = "R", proto = { name = "run" }, name = "R" })
symbolic.accelerate(1, true)

xdebug.connect("watch", function(context)
	-- this thread's T-symbols at level 1 go; the context stays declared, and
	-- the coroutine keeps its own
	if reset then
		print("[reset]", symbolic.tsym_reset(1) > 0)
	end
	context.resume()
end, "RESET_HERE", "write")

xdebug.fend(function()
	local sources = symbolic.decompile(1)
	print("[sym] listing begin")
	print(sources[1])
	print("[sym] listing end")
	-- the coroutine's program
	print("[sym] other begin")
	print(sources[2])
	print("[sym] other end")
end)
