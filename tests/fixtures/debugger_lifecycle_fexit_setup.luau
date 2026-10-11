-- Setup for tests/debugger_lifecycle_runtime.cmake: the guest spins forever;
-- a timer ends the run with xdebug.fexit, which interrupts every thread, calls
-- the fend handlers with its reason, and only then unloads the script.
xdebug.fend(function(ok, reason)
	print("[fend]", ok, reason)
end)
xdebug.onend(function(ok, err)
	print("[end] main", ok, err)
end)
local fired = 0
xdebug.connect("timer", function(context)
	fired += 1
	if fired == 1 then
		xdebug.fexit("stopped by the setup")
	end
	context.resume()
end, "count", 1000)
