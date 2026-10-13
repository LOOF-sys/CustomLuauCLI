-- Setup for tests/symbolic_pcallmove_runtime.cmake (plumbing, move): R is
-- declared at rawlen(R); every event, then the listing.
local env = xdebug.getfenv()
xdebug.connect("monitor", function(c)
	if type(c.args[1]) == "table" then
		symbolic.vcontext(1, { "container", c.args[1], name = "R" })
		symbolic.accelerate(1, true)
	end
	c.resume()
end, "calls", env.rawlen)
xdebug.fend(function()
	for _, e in symbolic.symbolized(1, 1, 1, 1000) do
		local i = e[1]
		if i.event then
			print("event", i.kind, (string.gsub(tostring(i.vreg or i.label), "@%x+", "")))
		end
	end
	print(symbolic.decompile(1)[1])
end)
