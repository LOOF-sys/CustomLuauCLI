-- Guest for tests/symbolic_jccnest_runtime.cmake: a toy register VM whose
-- virtual program has branches only reachable down branches the run does not
-- take -- three levels of them.
local function vm(code, consts)
	local R = {}
	local ip = 1
	while true do
		local ins = code[ip]
		local op = ins[1]
		if op == 1 then
			R[ins[2]] = consts[ins[3]] -- LOADK
		elseif op == 2 then
			R[ins[2]] = R[ins[3]] + R[ins[4]] -- ADD
		elseif op == 5 then
			if R[ins[2]] < R[ins[3]] then -- JLT
				ip = ins[4] - 1
			end
		elseif op == 7 then
			return R[ins[2]] -- RETURN
		end
		ip = ip + 1
	end
end

print("result", vm({
	{ 1, 1, 1 }, -- 1: R1 = 10
	{ 1, 2, 2 }, -- 2: R2 = 20
	{ 5, 2, 1, 7 }, -- 3: if R2 < R1 goto 7    (not taken: the run falls through)
	{ 2, 3, 1, 2 }, -- 4: R3 = R1 + R2
	{ 7, 3 }, -- 5: return R3
	{ 7, 3 }, -- 6
	{ 5, 1, 2, 10 }, -- 7: if R1 < R2 goto 10   (level 1: only on the explored side of 3)
	{ 2, 4, 1, 1 }, -- 8: R4 = R1 + R1         (level 2: the side 7 does not take)
	{ 7, 4 }, -- 9: return R4
	{ 5, 2, 1, 13 }, -- 10: if R2 < R1 goto 13 (still level 1: falls through to 11)
	{ 2, 5, 2, 2 }, -- 11: R5 = R2 + R2
	{ 7, 5 }, -- 12: return R5
	{ 2, 6, 2, 1 }, -- 13: R6 = R2 + R1        (level 2: the side 10 does not take)
	{ 5, 1, 2, 17 }, -- 14: if R1 < R2 goto 17 (only reachable at level 2)
	{ 2, 7, 6, 6 }, -- 15: R7 = R6 + R6        (level 3)
	{ 7, 7 }, -- 16: return R7
	{ 2, 8, 6, 1 }, -- 17: R8 = R6 + R1
	{ 7, 8 }, -- 18: return R8
}, { 10, 20 }))
