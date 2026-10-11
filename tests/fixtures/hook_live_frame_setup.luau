-- Setup for tests/hook_live_frame_runtime.cmake: the devirtualization pattern
-- -- hook a library function, and from inside that hook take the Lua routine
-- that called it by reference and hook it with xdebug.hookfunc, while it runs.
local calls = 0
local done = false
local concat
concat = hookfunction(xdebug.getfenv().table.concat, function(...)
	if not done then
		done = true
		local caller = debug.info(2, "f")
		local inner
		inner = xdebug.hookfunc(caller, function(...)
			calls += 1
			return inner(...)
		end)
	end
	return concat(...)
end)
xdebug.fend(function()
	print("[setup] hooked calls " .. calls)
end)
