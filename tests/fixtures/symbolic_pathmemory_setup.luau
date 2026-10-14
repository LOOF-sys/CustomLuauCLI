-- Setup for tests/symbolic_pathmemory_runtime.cmake: the key check's other
-- side explored whole (a 50,000,000-instruction limit) under a 256 MB path
-- memory budget.
symbolic.vcontext(1, { "container", ["local"] = "R", proto = { name = "run" }, name = "R" })
symbolic.options(1, { pathmemory = 256 * 1048576 })
symbolic.jcc(1, 50000000, 0, 0, function()
	return true
end)
symbolic.accelerate(1, true)
xdebug.fend(function()
	for _, x in symbolic.explored(1) do
		print("[path]", x.ended)
	end
	print("[pathmemory]", symbolic.options(1).pathmemory)
end)
