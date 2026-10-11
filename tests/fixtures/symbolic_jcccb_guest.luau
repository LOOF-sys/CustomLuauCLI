-- Guest for tests/symbolic_jcccb_runtime.cmake. V is the virtual context. The
-- run fails a key check and stops there; the program is on the side the run
-- does not take: a loop, longer than the configured 40 instructions, then a
-- branch of its own on what the loop computed.
-- Functions live in a table so -O2 cannot inline them.
local Vm = {}

function Vm.run(V)
	local key = V.key
	if key ~= "letmein" then
		print("invalid key")
		return
	end
	local acc = 0
	for i = 1, 25 do
		acc = acc + V.step * i
	end
	if acc > V.limit then
		print("big", acc)
	else
		print("small", acc)
	end
	print("done", acc)
end

Vm.run({ key = "wrong", step = 3, limit = 100 })
