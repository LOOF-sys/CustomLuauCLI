-- Guest for tests/symbolic_tsymreset_runtime.cmake: values read out of a
-- declared context are T-sym, so handing them to print is a C-symbolic event;
-- the setup clears every T-symbol halfway through.
local function run(R)
	local x = R[1] -- a read of the context: x is T-sym
	local t = { x } -- a table slot holding it is T-sym too
	print("first", x, t[1]) -- a C call with T-sym arguments: an event
	RESET_HERE = true -- the setup calls symbolic.tsym_reset(1) here
	print("second", x, t[1]) -- nothing T-sym any more: no event
	local y = R[2] -- the context, read again: T-sym again
	print("third", y) -- an event again
end
run({ 10, 20 })
