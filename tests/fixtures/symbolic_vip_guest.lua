-- Guest for tests/symbolic_vip_runtime.cmake: a toy VM with two branches.
-- JLT is computed rather than taken: it compares two registers with a
-- subtraction and a shift and reads its destination from a two-entry jump
-- table, so no Luau conditional jump looks at the registers -- a virtual jump
-- only symbolic.vip sees. JEQ is an ordinary `if`, a jump symbolic.jcc sees
-- once R is virtual context. Every other instruction moves the VIP on by one.
-- The program counts R1 from 0 to 10 (ten JLTs, nine of them back to 4),
-- then JEQ skips the LOADK of 99, and it is run twice.
local function vm(code, consts)
	local R = {}
	local vip = 1
	while true do
		local ins = code[vip]
		local op = ins[1]
		if op == 1 then -- LOADK
			R[ins[2]] = consts[ins[3]]
			vip = vip + 1
		elseif op == 2 then -- ADD
			R[ins[2]] = R[ins[3]] + R[ins[4]]
			vip = vip + 1
		elseif op == 3 then -- JLT a b target: R[a] < R[b] goes to target
			local below = bit32.rshift(R[ins[2]] - R[ins[3]], 31)
			local targets = { vip + 1, ins[4] }
			vip = targets[below + 1]
		elseif op == 5 then -- JEQ a b target: R[a] == R[b] goes to target
			if R[ins[2]] == R[ins[3]] then
				vip = ins[4]
			else
				vip = vip + 1
			end
		elseif op == 4 then -- RETURN
			return R[ins[2]]
		end
	end
end
local program = {
	{ 1, 1, 1 }, -- 1: R1 = 0
	{ 1, 2, 2 }, -- 2: R2 = 1
	{ 1, 3, 3 }, -- 3: R3 = 10
	{ 2, 1, 1, 2 }, -- 4: R1 = R1 + R2
	{ 3, 1, 3, 4 }, -- 5: R1 < R3 goes to 4
	{ 5, 1, 3, 8 }, -- 6: R1 == R3 goes to 8
	{ 1, 1, 4 }, -- 7: R1 = 99 (only where R1 ~= R3)
	{ 4, 1 }, -- 8: return R1
}
print("first", vm(program, { 0, 1, 10, 99 }))
SECOND = true
print("second", vm(program, { 0, 1, 10, 99 }))
