-- Guest for tests/symbolic_tsymreset_runtime.cmake: values read out of a
-- declared context are T-sym, so handing them to print is a C-symbolic event;
-- the setup clears the main thread's T-symbols halfway through, while a
-- coroutine holds T-symbols of its own.
local function run(R)
	local x = R[1] -- a read of the context: x is T-sym
	local t = { x } -- a table slot holding it is T-sym too
	print("first", x, t[1]) -- a C call with T-sym arguments: an event
	-- another thread, with a T-sym register and table slot of its own
	local other = coroutine.wrap(function()
		local z = R[3]
		local u = { z }
		coroutine.yield()
		print("other", z, u[1]) -- after the main thread's reset: still an event
	end)
	other()
	RESET_HERE = true -- the setup calls symbolic.tsym_reset(1) here, on this thread
	print("second", x, t[1]) -- nothing of this thread is T-sym any more: no event
	other()
	local y = R[2] -- the context, read again: T-sym again
	print("third", y) -- an event again
end
run({ 10, 20, 30 })
