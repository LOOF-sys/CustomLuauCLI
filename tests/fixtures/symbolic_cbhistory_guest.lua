-- Guest for tests/symbolic_cbhistory_runtime.cmake: two functions handed to
-- an instance in game (a BindableEvent's Connect), and two symbolic jumps on a register file R
-- the setup declares as virtual context. (Called through a table: a local
-- function this small is inlined at -O2, and the rule naming it would match
-- nothing.)
local Vm = {}
function Vm.run(key)
	local R = { key, 0 }
	if R[1] == "secret" then
		R[2] = 1
	end
	if R[1] == "other" then
		R[2] = 2
	end
	return R[2]
end
-- in game: its Connect is a C-symbolic registration (instance tracing), so
-- the callbacks callback is asked for each function at once
local event = Instance.new("BindableEvent", workspace)
local function handler(tag)
	return function(x)
		R_SEEN = tag .. tostring(x)
	end
end
local first = handler("first")
event.Event:Connect(first)
local second = handler("second")
event.Event:Connect(second)
print("run", Vm.run("wrong"))
