-- tests/debugger_registers_runtime.cmake: the setup stops in f, finds each
-- local by name, and writes it through its record, its register, a coroutine
-- and a write stop's value; the guest prints what it ended up with.
local M = {}
function M.f(a, b)
	local x = a + b
	local y = x * 2
	do
		local z = y - 1
		RESULT_Z = z
	end
	local w = {}
	w.k = y
	MARK_X = x
	MARK_A = a
	MARK_B = b
	MARK_Y = y
	coroutine.wrap(function(n)
		CB_N = n
	end)(x)
	return x + y, w
end
local s, w = M.f(3, 4)
print(string.format("RESULT s=%s k=%s z=%s x=%s a=%s b=%s y=%s n=%s", tostring(s), tostring(w.k), tostring(RESULT_Z),
	tostring(MARK_X), tostring(MARK_A), tostring(MARK_B), tostring(MARK_Y), tostring(CB_N)))
