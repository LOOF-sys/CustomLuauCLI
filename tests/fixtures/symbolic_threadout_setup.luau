-- Setup for tests/symbolic_threadout_runtime.cmake: the VM's registers are the
-- context, on every thread; at the end, one program per thread.
symbolic.vcontext(1, { ["local"] = "R", proto = { name = "vm" }, name = "R" })
symbolic.accelerate(1, true)

xdebug.fend(function()
	-- every entry carries its thread's number, in the order the threads first
	-- C-symbolized something
	local counts = {}
	for _, entry in symbolic.symbolized(1) do
		local thread = entry[1].thread
		counts[thread] = (counts[thread] or 0) + 1
	end
	local sources, assemblies = symbolic.decompile(1)
	print("[sym] threads " .. #sources .. " " .. #assemblies)
	for thread, source in sources do
		print(string.format("[sym] thread %d entries=%d", thread, counts[thread] or 0))
		print("[sym] thread " .. thread .. " begin")
		print(source)
		print("[sym] thread " .. thread .. " end")
		print("[asm] thread " .. thread .. " header " .. string.match(assemblies[thread], "^[^\n]*"))
	end
end)
