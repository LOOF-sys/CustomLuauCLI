-- Setup for tests/symbolic_pathmemory_runtime.cmake: the key check's other
-- side explored whole (a 50,000,000-instruction limit) under a 256 MB path
-- memory budget, with HISTORY_MEMORY bytes of history in memory (replaced by
-- the test: small, so the paths store history to disk; or large, so nothing
-- is stored).
symbolic.vcontext(1, { "container", ["local"] = "R", proto = { name = "run" }, name = "R" })
symbolic.options(1, { pathmemory = 256 * 1048576, memory = HISTORY_MEMORY })
symbolic.jcc(1, 50000000, -1, -1, function()
	return true
end)
symbolic.accelerate(1, true)
xdebug.fend(function()
	for _, x in symbolic.explored(1) do
		print("[path]", x.ended)
	end
	print("[pathmemory]", symbolic.options(1).pathmemory)
	local stats = symbolic.stats(1)
	print("[stored]", stats.spilled > 0, "[read back]", stats.segmentloads > 0)
	-- what was C-symbolized, entry by entry, for the two runs to compare
	local out = {}
	for _, e in symbolic.symbolized(1, 1) do
		table.insert(out, e[1].seq .. " " .. e[2])
	end
	writefile("symbolized.txt", table.concat(out, "\n"))
	print("[entries]", #out)
end)
