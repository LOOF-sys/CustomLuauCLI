-- Guest for tests/symbolic_calls_runtime.cmake. V is the virtual context.
--
-- Two rules are checked here. A call is a concrete event only when it reaches
-- a C closure with at least one T-symbolized register; a Lua call is
-- transparent. And the debug library is no way around the engine: reading a
-- symbolized register or upvalue through it is a T-sym, writing a symbolized
-- one through it is a concrete event.
--
-- Functions live in a table so -O2 cannot inline them.
local Vm = {}

function Vm.helper(v)
	return v + 10
end

function Vm.run(V)
	local a = V[1]
	local b = V[2]

	-- debug.getlocal of a symbolized register: x carries a's symbol
	local _, x = debug.getlocal(1, 2)
	V[3] = x * 2

	-- debug.setlocal into a symbolized register (b holds V[2]): concrete
	debug.setlocal(1, 3, x + 1)
	V[4] = b -- b now carries the value setlocal wrote

	-- an upvalue open on this frame, holding a T-sym
	local box = 0
	local function get()
		return box
	end
	box = V[2]
	local y = debug.getupvalue(get, 1)
	V[5] = y
	debug.setupvalue(get, 1, 7) -- box is symbolized: concrete

	print("constant only") -- a C call with nothing symbolic: never output
	print(x) -- a C call with a T-sym argument: a concrete event
	Vm.helper(x) -- a Lua call whose result goes nowhere: never output
	V[6] = Vm.helper(x) -- a Lua call whose result feeds a vwrite: in its history
	return get()
end

print("run", Vm.run({ 5, 6 }))
