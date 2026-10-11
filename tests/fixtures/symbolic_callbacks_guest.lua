-- Guest for tests/symbolic_callbacks_runtime.cmake: a toy register VM whose
-- virtual program hands virtual functions to a C function that stores them
-- (coroutine.wrap) and never calls them -- the shape of a VM registering an
-- event handler. Only callback inspection can show what they would do.
local function vm(code, consts, env)
	local R = {}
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
				return vm(sub, consts, env)
			end
		elseif op == 9 then
			R[ins[2]] = R[ins[3]](R[ins[4]]) -- CALL, 1 argument, 1 result
		end
		ip = ip + 1
	end
end

-- Level 3: registered by handlerB inside its own probe; past nesting_max 2,
-- never examined.
local handlerC = {
	{ 1, 1, 9 }, -- R1 = 99
	{ 2, 2, 1, 1 }, -- R2 = R1 + R1
	{ 7, 2 },
}
-- Level 2: registered by handlerA.
local handlerB = {
	{ 1, 1, 8 }, -- R1 = 30
	{ 2, 2, 1, 1 }, -- R2 = R1 + R1
	{ 8, 3, 13 }, -- R3 = closure(handlerC)
	{ 3, 4, 7 }, -- R4 = wrap
	{ 9, 5, 4, 3 }, -- R5 = wrap(R3)
	{ 7, 2 },
}
-- Level 1, with a branch of its own: the probe explores both sides.
local handlerA = {
	{ 1, 1, 1 }, -- R1 = 10
	{ 1, 2, 2 }, -- R2 = 20
	{ 5, 2, 1, 6 }, -- if R2 < R1 goto 6
	{ 3, 3, 3 }, -- R3 = print
	{ 4, 3, 4 }, -- print(R4): nil, a simulated event passes nothing
	{ 1, 5, 4 }, -- R5 = "in handler"
	{ 8, 6, 12 }, -- R6 = closure(handlerB)
	{ 3, 7, 7 }, -- R7 = wrap
	{ 9, 8, 7, 6 }, -- R8 = wrap(R6)
	{ 7, 5 },
}
-- Level 1: fails part-way; the probe ends there and the run goes on.
local handlerErr = {
	{ 1, 1, 10 }, -- R1 = 5
	{ 2, 2, 1, 9 }, -- R2 = R1 + R9: R9 is nil
	{ 7, 2 },
}
local consts = {
	10, 20, "print", "in handler", "x", handlerA, "wrap", 30, 99, 5,
	function() end, -- 11: a plain function, with nothing symbolic in it
	handlerB, handlerC, handlerErr,
}
local result = vm({
	{ 1, 1, 1 }, -- R1 = 10
	{ 8, 2, 6 }, -- R2 = closure(handlerA)
	{ 3, 3, 7 }, -- R3 = wrap
	{ 9, 4, 3, 2 }, -- R4 = wrap(R2): never called for real
	{ 8, 5, 14 }, -- R5 = closure(handlerErr)
	{ 9, 6, 3, 5 }, -- R6 = wrap(R5)
	{ 1, 7, 11 }, -- R7 = the plain function
	{ 9, 8, 3, 7 }, -- R8 = wrap(R7)
	{ 1, 9, 2 }, -- R9 = 20
	{ 7, 9 },
}, consts, setmetatable({ wrap = coroutine.wrap }, { __index = getfenv() }))
print("result", result)
