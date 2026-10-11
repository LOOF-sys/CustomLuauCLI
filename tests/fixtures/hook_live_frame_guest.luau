-- Guest for tests/hook_live_frame_runtime.cmake: a Lua function hooked WHILE
-- IT RUNS -- from a callee that found it with debug.info(2, "f"), and while a
-- coroutine is suspended inside it. The live frames must carry on as the
-- original body; only later calls reach the hook.
local log = {}
local upv = 10
local hooked = false

-- In a table: at -O2 a local function this small is inlined into its caller,
-- so debug.info(2, "f") would find the wrong function and a call to it would
-- never reach the hook.
local M = {}

function M.helper()
	if hooked then
		return
	end
	hooked = true
	local caller = debug.info(2, "f")
	local old
	old = hookfunction(caller, function(...)
		table.insert(log, "hook")
		return old(...)
	end)
end

function M.work(n)
	local a = n + upv
	M.helper() -- work is hooked here, in the middle of this call
	local b = a * 2
	upv += 1 -- the upvalue is still the one work closes over
	return b + upv, string.format("%d", a)
end

print("first", M.work(1))
print("second", M.work(2))

function M.suspended()
	local x = 5
	coroutine.yield(x)
	return x + upv
end
local co = coroutine.create(M.suspended)
print("yield", coroutine.resume(co))
local old2
old2 = hookfunction(M.suspended, function(...)
	table.insert(log, "hook2")
	return old2(...)
end)
print("resume", coroutine.resume(co))
print("log", table.concat(log, ","), "upv", upv)
