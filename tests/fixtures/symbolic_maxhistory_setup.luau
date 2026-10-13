-- Setup for tests/symbolic_maxhistory_runtime.cmake.
symbolic.vcontext(1, { "global", "OUT" })
symbolic.options(1, { maxhistory = 1000 })
symbolic.accelerate(1, true)
xdebug.fend(function()
	local s = symbolic.stats(1)
	print("[history]", s.symbolized, s.historycuts)
	print(symbolic.decompile(1)[1])
end)
