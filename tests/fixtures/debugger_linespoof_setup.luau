-- Setup for tests/debugger_linespoof_runtime.cmake. LINESPOOF_MODE is replaced
-- with "default" (line spoofing left on) or "off" (xdebug.line_spoofing(false)).
local mode = "LINESPOOF_MODE"
if mode == "off" then
	print("[setup] was on", xdebug.line_spoofing(false))
end
-- the debugger reads the real line whatever the guest reads
xdebug.connect("watch", function(c)
	print("[watch] line", c.line)
	c.resume()
end, "MARK", "write")
xdebug.fend(function()
	print("[setup] spoofing", xdebug.line_spoofing())
end)
