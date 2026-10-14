-- Guest for tests/symbolic_cbsinks_runtime.cmake: a toy register VM hands one
-- virtual function each to setfenv, table.insert and debug.info -- which read
-- or store it and never call it -- and to coroutine.wrap, which keeps it to
-- be called later (it never is).
local function vm(code, consts, env)
	local R = {}
	local ip = 1
	while true do
		local ins = code[ip]
		local op = ins[1]
		if op == 1 then
			R[ins[2]] = consts[ins[3]] -- LOADK
		elseif op == 7 then
			return R[ins[2]] -- RETURN
		elseif op == 8 then
			local sub = consts[ins[3]] -- CLOSURE: a virtual function, run by re-entering the VM
			R[ins[2]] = function(...)
				return vm(sub, consts, env)
			end
		elseif op == 10 then
			R[ins[2]](R[ins[3]], R[ins[4]]) -- CALL, 2 arguments
		end
		ip = ip + 1
	end
end
local sub = {
	{ 1, 1, 8 }, -- R1 = 42
	{ 7, 1 },
}
local consts = { sub, setfenv, {}, table.insert, debug.info, "s", coroutine.wrap, 42 }
local main = {
	{ 8, 1, 1 }, -- R1 = closure(sub)
	{ 1, 2, 2 }, -- R2 = setfenv
	{ 1, 3, 3 }, -- R3 = {}
	{ 10, 2, 1, 3 }, -- setfenv(R1, R3)
	{ 8, 4, 1 }, -- R4 = closure(sub)
	{ 1, 5, 4 }, -- R5 = table.insert
	{ 10, 5, 3, 4 }, -- table.insert(R3, R4)
	{ 8, 7, 1 }, -- R7 = closure(sub)
	{ 1, 8, 5 }, -- R8 = debug.info
	{ 1, 9, 6 }, -- R9 = "s"
	{ 10, 8, 7, 9 }, -- debug.info(R7, "s")
	{ 8, 10, 1 }, -- R10 = closure(sub)
	{ 1, 11, 7 }, -- R11 = coroutine.wrap
	{ 10, 11, 10, 12 }, -- coroutine.wrap(R10, nil)
	{ 7, 1 },
}
vm(main, consts, getfenv())
print("guest done")
