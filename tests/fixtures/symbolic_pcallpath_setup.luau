-- Setup for tests/symbolic_pcallmove_runtime.cmake (path).
symbolic.vcontext(1, { "global", "FLAG" }, { "global", "OUT" })
symbolic.jcc(1, 2000, -1, -1)
symbolic.accelerate(1, true)
xdebug.fend(function()
	for _, e in symbolic.symbolized(1, 1, 1, 200) do
		if e[1].kind == "vwrite" and e[1].vreg == "OUT" then
			print("OUT :=", e[1].value)
		end
	end
end)
