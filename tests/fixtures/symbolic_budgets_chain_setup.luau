-- Setup for tests/symbolic_budgets_runtime.cmake, history: a 16 MB budget,
-- and what history holds in memory (stats(1, true).memory.nodes) at most.
-- SPILLDIR is substituted by the test.
symbolic.options(1, { memory = 16777216, readin = 4194304, spillsegment = 1048576, maxhistory = 0, spilldir = "SPILLDIR" })
symbolic.accelerate(1, true)
local peak = 0
xdebug.connect("timer", function(c)
	local nodes = symbolic.stats(1, true).memory.nodes
	if nodes > peak then
		peak = nodes
	end
	c.resume()
end, "count", 20000)
xdebug.fend(function()
	local s = symbolic.stats(1, true)
	print(string.format("[history] peak=%d spilled=%d instructions=%d", math.max(peak, s.memory.nodes), s.spilled, s.instructions))
end)
