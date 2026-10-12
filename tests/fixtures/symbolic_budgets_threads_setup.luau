-- Setup for tests/symbolic_budgets_runtime.cmake, the output: OPTIONS is
-- substituted by the test. What the output holds in memory but its read-in
-- region (stats(1, true).memory.output - outputreadinbytes), and its index's
-- part of it, at most; then each thread's program.
symbolic.vcontext(1, { "global", "OUT" })
symbolic.options(1, OPTIONS)
symbolic.accelerate(1, true)
local peakHeld, peakIndex = 0, 0
local function sample()
	local s = symbolic.stats(1, true)
	peakHeld = math.max(peakHeld, s.memory.output - s.outputreadinbytes)
	peakIndex = math.max(peakIndex, s.outputindexbytes)
end
xdebug.connect("timer", function(c)
	sample()
	c.resume()
end, "count", 25000)
xdebug.fend(function()
	sample()
	local sources = symbolic.decompile(1)
	for i, source in sources do
		writefile("t" .. i .. ".lua", source)
	end
	sample()
	local s = symbolic.stats(1, true)
	print(string.format("[output] threads=%d entries=%d peakheld=%d peakindex=%d stored=%d storedbytes=%d", #sources, s.symbolized, peakHeld,
		peakIndex, s.outputstored, s.outputstoredbytes))
end)
