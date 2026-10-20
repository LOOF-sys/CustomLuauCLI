-- Setup for tests/debugger_threads_runtime.cmake. Every registration here is
-- connected ONCE, on the main thread, before the guest runs -- and must fire on
-- every thread the guest runs (owner, 2026-10-18): coroutines, nested ones,
-- coroutine.wrap generators, scheduler tasks. A callback tells threads apart
-- with context.thread or coroutine.running().
local MAIN = coroutine.running()
local lines = {}
local function log(s)
	lines[#lines + 1] = s
end

local gtostring = xdebug.getfenv().tostring
xdebug.connect("monitor", function(c)
	local tag = c.args[1]
	if type(tag) == "string" and string.sub(tag, 1, 4) == "tag:" then
		log(string.format("call %s main=%s same=%s", tag, tostring(c.thread == MAIN), tostring(coroutine.running() == c.thread)))
		if tag == "tag:main" then
			-- The debugger's own code on a coroutine of its own is the operator's,
			-- never the guest's: this call must not be reported.
			coroutine.wrap(function()
				gtostring("tag:debugger-own")
			end)()
		end
	end
	c.resume()
end, "calls", tostring)

xdebug.connect("monitor", function(c)
	local which = string.match(tostring(c.error), "boom%-%a+")
	-- the run's own end (no message on success) is not part of this test
	if which then
		log(string.format("error %s main=%s protected=%s threadended=%s", which, tostring(c.thread == MAIN),
			tostring(c.protected), tostring(c.threadended)))
	end
	c.resume()
end, "error")

-- Connected from a callback running on a coroutine: live on every thread from
-- the next event on. Disconnected from another coroutine: gone everywhere.
local late
xdebug.connect("monitor", function(c)
	local what = c.args[1]
	if what == "connect-late" and not late then
		late = xdebug.connect("monitor", function(c2)
			log("late " .. tostring(c2.args[1]) .. " main=" .. tostring(c2.thread == MAIN))
			c2.resume()
		end, "calls", tonumber)
		log("connected late from main=" .. tostring(c.thread == MAIN))
	elseif what == "disconnect-late" and late then
		log("disconnected late from main=" .. tostring(c.thread == MAIN) .. ": " .. tostring(xdebug.disconnect(late)))
		late = nil
	end
	c.resume()
end, "calls", rawequal)

xdebug.fend(function()
	print(table.concat(lines, "\n"))
end)
