-- Setup for tests/debugger_firesignal_runtime.cmake: from a calls monitor on
-- task.wait (a debugger callback), fire the guest's signals with
-- xdebug.fire_signal.
local env = xdebug.getfenv()
symbolic.accelerate(1, true)
local waits = 0
xdebug.connect("monitor", function(c)
	waits += 1
	if waits == 2 then
		symbolic.vcontext(1, { "container", env.R, name = "R" })
		print("[bad]", pcall(xdebug.fire_signal, env.EVENT))
		print("[bad]", pcall(xdebug.fire_signal))
		xdebug.fire_signal(env.EVENT.Event, 1, "fired")
		xdebug.fire_signal(env.PART:GetPropertyChangedSignal("Name"))
		print("[queued]", env.R[1])
	end
	c.resume()
end, "calls", env.task.wait)
xdebug.fend(function()
	local seen = 0
	for _, listing in symbolic.decompile(1) or {} do
		-- the handler's own statements, R[1] named R1 and R[2] R2
		if type(listing) == "string" and string.find(listing, "local R1 = R2 + 1", 1, true)
			and string.find(listing, 'print("handler", R1, "fired", true)', 1, true) then
			seen += 1
		end
	end
	print("[engine saw the handler]", seen > 0)
end)
