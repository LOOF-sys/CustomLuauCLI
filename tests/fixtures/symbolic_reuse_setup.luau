-- Setup for tests/symbolic_reuse_runtime.cmake: every table slot write the
-- vwrites' walks surfaced, with its index in its slot's history.
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "run" }, name = "V" })
symbolic.options(1, { returns = false })
symbolic.accelerate(1, true)

xdebug.fend(function()
	local writes, tables, highest = 0, {}, 0
	for _, entry in symbolic.symbolized(1) do
		local info = entry[1]
		if info.slot and info.slotversion then
			writes += 1
			tables[info.object] = true
			highest = math.max(highest, info.slotversion)
		end
	end
	local count = 0
	for _ in tables do
		count += 1
	end
	print(string.format("[reuse] writes=%d tables=%d highest=%d", writes, count, highest))
end)
