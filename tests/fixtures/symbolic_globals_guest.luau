-- Guest for tests/symbolic_globals_runtime.cmake. V is the virtual context;
-- `counter` and `string` are declared globals, `a` a declared register.
counter = 10
local Vm = {}

function Vm.run(V)
	local a = counter -- GETGLOBAL: a vread; a is a vreg, so this is a vwrite of A
	counter = a + V[1] -- SETGLOBAL: a vwrite
	local env = getfenv()
	env.counter = env.counter * 2 -- through the environment table: the same vread and vwrite
	rawset(env, "counter", rawget(env, "counter") + 1) -- the raw forms: the same again
	local t = { counter = 1 }
	t.counter = 5 -- a table that is not an environment: not the global
	print("switch") -- the setup moves the registration from counter to other here
	counter = 0 -- no longer declared: never output
	other = V[1] -- declared now: a vwrite
	print("void") -- the setup voids the registration here
	other = 2 -- never output
	local s = string.format("%d", V[1]) -- GETIMPORT through a declared global
	return s
end

print("result", Vm.run({ 5 }), counter, other)
