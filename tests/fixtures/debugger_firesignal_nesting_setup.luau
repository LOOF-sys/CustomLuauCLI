-- Setup for tests/debugger_firesignal_nesting_runtime.cmake: fire the guest's
-- BindableEvent from a clock timer every 5 ms, on whatever thread is running
-- (often inside the previous fire's handler), until the guest is DONE.
local env = xdebug.getfenv()
local fired = 0
xdebug.connect("timer", function(c)
	local e = c.env or env
	local be = e.BE
	if be and not e.DONE then
		fired += 1
		xdebug.fire_signal(be.Event)
	end
	c.resume()
end, "clock", 5)
xdebug.fend(function()
	print("[fired]", fired > 100)
end)
