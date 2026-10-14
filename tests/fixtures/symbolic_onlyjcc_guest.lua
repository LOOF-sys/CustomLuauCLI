-- Guest for tests/symbolic_onlyjcc_runtime.cmake: a toy register VM running
-- two virtual functions, main and helper, each with a symbolic jump (a JLT
-- reading the register file). main calls helper through a CLOSURE.
local function vm(code, consts, env)
	local R = {}
	local ip = 1
	while true do
		local ins = code[ip]
		local op = ins[1]
		if op == 1 then
			R[ins[2]] = consts[ins[3]] -- LOADK
		elseif op == 5 then
			if R[ins[2]] < R[ins[3]] then -- JLT
				ip = ins[4] - 1
			end
		elseif op == 7 then
			return R[ins[2]] -- RETURN
		elseif op == 8 then
			local sub = consts[ins[3]] -- CLOSURE: a virtual function, run by re-entering the VM
			R[ins[2]] = function(...)
				return vm(sub, consts, env)
			end
		elseif op == 9 then
			R[ins[2]] = R[ins[3]](R[ins[4]]) -- CALL, 1 argument, 1 result
		end
		ip = ip + 1
	end
end
local helper = {
	{ 1, 1, 1 }, -- R1 = 10
	{ 1, 2, 2 }, -- R2 = 20
	{ 5, 2, 1, 5 }, -- if R2 < R1 goto 5 (falls through)
	{ 1, 1, 3 }, -- R1 = "helper"
	{ 7, 1 },
}
local main = {
	{ 1, 1, 1 }, -- R1 = 10
	{ 1, 2, 2 }, -- R2 = 20
	{ 5, 1, 2, 5 }, -- if R1 < R2 goto 5 (jumps)
	{ 1, 1, 4 }, -- R1 = "skipped"
	{ 8, 3, 5 }, -- R3 = closure(helper)
	{ 9, 4, 3, 1 }, -- R4 = R3(R1)
	{ 7, 4 },
}
MAIN = main -- the setup's `only`
print("result", vm(main, { 10, 20, "helper", "skipped", helper }, getfenv()))
