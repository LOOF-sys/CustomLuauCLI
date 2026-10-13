-- Setup for tests/debugger_selfdisconnect_runtime.cmake: registrations
-- disconnected and connected from inside a callback, while the debugger is
-- walking the thread's registrations (D2: xdebug.disconnect of a `calls`
-- monitor inside its own callback crashed when another registration came after
-- it).
local env = xdebug.getfenv()
local hits = { selfA = 0, afterA = 0, keepB = 0, cutB = 0, newB = 0, selfErr = 0, afterErr = 0 }

local selfA, cutB, selfErr
local function arm()
-- 1. disconnects itself on its first call; the one after it sees every call
selfA = xdebug.connect("monitor", function(c)
	hits.selfA += 1
	xdebug.disconnect(selfA)
	c.resume()
end, "calls", env.A)
xdebug.connect("monitor", function(c)
	hits.afterA += 1
	c.resume()
end, "calls", env.A)

-- 2. on its first call, disconnects the registration after it (which then
-- never fires) and connects a new one (which fires from the next call on)
local cut = false
xdebug.connect("monitor", function(c)
	hits.keepB += 1
	if not cut then
		cut = true
		print("[disconnect later]", xdebug.disconnect(cutB))
		xdebug.connect("monitor", function(c2)
			hits.newB += 1
			c2.resume()
		end, "calls", env.B)
	end
	c.resume()
end, "calls", env.B)
cutB = xdebug.connect("monitor", function(c)
	hits.cutB += 1
	c.resume()
end, "calls", env.B)

-- 3. the same for error monitors
selfErr = xdebug.connect("monitor", function(c)
	hits.selfErr += 1
	xdebug.disconnect(selfErr)
	c.resume()
end, "error")
xdebug.connect("monitor", function(c)
	hits.afterErr += 1
	c.resume()
end, "error")
end
xdebug.connect("watch", function(c)
	arm()
	c.resume()
end, "READY", "write")

xdebug.fend(function(ok)
	print(string.format("[hits] selfA=%d afterA=%d keepB=%d cutB=%d newB=%d selfErr=%d afterErr=%d", hits.selfA, hits.afterA,
		hits.keepB, hits.cutB, hits.newB, hits.selfErr, hits.afterErr))
	print("[again]", xdebug.disconnect(selfA))
	print("[end]", ok)
end)
