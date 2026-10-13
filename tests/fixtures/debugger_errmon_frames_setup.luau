-- Setup for tests/debugger_errmon_frames_runtime.cmake: an error monitor whose
-- handler goes 200 frames deep, growing the thread's call-frame array.
local n = 0
xdebug.connect("monitor", function(c)
	n += 1
	local function rec(d) if d > 0 then return rec(d - 1) + 1 end return 0 end
	rec(200)
	c.resume()
end, "error")
xdebug.fend(function() print("[stops]", n) end)
