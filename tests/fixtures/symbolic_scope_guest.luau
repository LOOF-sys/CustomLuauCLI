-- Guest for tests/symbolic_scope_runtime.cmake. V is the virtual context.
--
-- Each level keeps its own scope: a callee starts inside the scope of the call
-- that reached it, its own symbolic jumps change only its own scope, and the
-- return gives the caller back exactly the scope it had before the call.
-- Functions live in a table so -O2 cannot inline them.
local Vm = {}

function Vm.inner(V)
	V[6] = V[1] -- before inner's own jump: still in run's scope
	if V[1] > 0 then -- a symbolic jump inside the callee
		V[3] = V[1] * 2 -- inner's scope
	else
		V[7] = V[1] - 1 -- only an exploration runs this side
	end
	return V[1] + 1
end

function Vm.run(V)
	if V[2] > 0 then -- a symbolic jump in run
		V[4] = V[2] + 1 -- run's scope
		local r = Vm.inner(V)
		V[5] = r -- after the return: run's scope again, not inner's
	end
end

Vm.run({ 5, 6 })
print("done")
