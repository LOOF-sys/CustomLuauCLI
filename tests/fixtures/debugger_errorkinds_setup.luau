-- Setup for tests/debugger_errorkinds_runtime.cmake.
local env = xdebug.getfenv()
local hooked = false
xdebug.connect("monitor", function(c)
	if not hooked and type(c.args[1]) == "table" and type(c.args[1][1]) == "function" then
		hooked = true
		xdebug.hookfunc(c.args[1][1], function() error("raised by the hook body") end)
	end
	c.resume()
end, "calls", env.rawlen)
xdebug.connect("monitor", function(c)
	if c.protected then
		print("[stop]", c.operation, (string.gsub(tostring(c.error), "^.*:%d+: ", "")))
	end
	c.resume()
end, "error")
