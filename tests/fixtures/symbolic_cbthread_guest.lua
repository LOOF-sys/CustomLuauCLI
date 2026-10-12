-- Guest for tests/symbolic_cbthread_runtime.cmake: a toy register VM whose
-- virtual functions take arguments (they become R1, R2, ...). The run hands a
-- virtual function to coroutine.wrap and then calls the wrapper itself, so its
-- real call can be compared with the probe of it; and a second one is handed
-- over only on the side of a jump the run does not take.
local function vm(code, consts, env, ...)
	local R = { ... }
	local ip = 1
	while true do
		local ins = code[ip]
		local op = ins[1]
		if op == 1 then
			R[ins[2]] = consts[ins[3]] -- LOADK
		elseif op == 2 then
			R[ins[2]] = R[ins[3]] + R[ins[4]] -- ADD
		elseif op == 3 then
			R[ins[2]] = env[consts[ins[3]]] -- GETGLOBAL
		elseif op == 4 then
			R[ins[2]](R[ins[3]]) -- CALL, 1 argument
		elseif op == 5 then
			if R[ins[2]] < R[ins[3]] then -- JLT
				ip = ins[4] - 1
			end
		elseif op == 7 then
			return R[ins[2]] -- RETURN
		elseif op == 8 then
			local sub = consts[ins[3]] -- CLOSURE: a virtual function, run by re-entering the VM
			R[ins[2]] = function(...)
				return vm(sub, consts, env, ...)
			end
		elseif op == 9 then
			R[ins[2]] = R[ins[3]](R[ins[4]]) -- CALL, 1 argument, 1 result
		elseif op == 10 then
			R[ins[2]] = R[ins[3]](R[ins[4]], R[ins[5]]) -- CALL, 2 arguments, 1 result
		end
		ip = ip + 1
	end
end

-- Takes two arguments; has a branch of its own.
local handler = {
	{ 2, 3, 1, 2 }, -- 1: R3 = R1 + R2
	{ 1, 4, 4 }, -- 2: R4 = 7 (the setup's callback makes it 1000, for the probe only)
	{ 2, 5, 3, 4 }, -- 3: R5 = R3 + R4
	{ 3, 6, 5 }, -- 4: R6 = print
	{ 4, 6, 5 }, -- 5: print(R5)
	{ 5, 5, 4, 8 }, -- 6: if R5 < R4 goto 8
	{ 7, 5 }, -- 7: return R5
	{ 1, 7, 8 }, -- 8: R7 = 100
	{ 7, 7 }, -- 9: return R7
}
-- Handed to C only on the side of the run's jump that is not taken.
local hidden = {
	{ 1, 1, 10 }, -- R1 = 3
	{ 2, 2, 1, 1 }, -- R2 = R1 + R1
	{ 7, 2 },
}
local consts = { "CONST", 40, 2, 7, "print", handler, "wrap", 100, hidden, 3 }
local result = vm({
	{ 1, 1, 2 }, -- 1: R1 = 40
	{ 1, 2, 3 }, -- 2: R2 = 2
	{ 8, 3, 6 }, -- 3: R3 = closure(handler)
	{ 3, 4, 7 }, -- 4: R4 = wrap
	{ 9, 5, 4, 3 }, -- 5: R5 = wrap(R3): probed here, on a thread of its own
	{ 10, 6, 5, 1, 2 }, -- 6: R6 = R5(R1, R2): the real call, 40 + 2 + 7
	{ 5, 6, 1, 9 }, -- 7: if R6 < R1 goto 9 (never, on the run)
	{ 7, 6 }, -- 8: return R6
	{ 8, 7, 9 }, -- 9: R7 = closure(hidden)
	{ 9, 8, 4, 7 }, -- 10: R8 = wrap(R7)
	{ 7, 6 }, -- 11: return R6
}, consts, setmetatable({ wrap = coroutine.wrap }, { __index = getfenv() }))
print("result", result)
