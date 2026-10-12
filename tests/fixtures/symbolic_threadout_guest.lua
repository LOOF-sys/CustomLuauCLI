-- Guest for tests/symbolic_threadout_runtime.cmake: three runs of one toy VM,
-- two of them on coroutines resumed in turn, one virtual instruction at a time,
-- so their work interleaves instruction by instruction; then one on the main
-- thread. Each program has a constant of its own.
local function vm(code, consts, yield)
	local R = {}
	local ip = 1
	while true do
		local ins = code[ip]
		local op = ins[1]
		if op == 1 then
			R[ins[2]] = consts[ins[3]] -- LOADK
		elseif op == 2 then
			R[ins[2]] = R[ins[3]] .. R[ins[4]] -- CONCAT
		elseif op == 7 then
			return R[ins[2]] -- RETURN
		end
		ip = ip + 1
		if yield then
			coroutine.yield()
		end
	end
end

local function program(name)
	return {
		{ 1, 1, 1 }, -- R1 = name
		{ 1, 2, 2 }, -- R2 = "!"
		{ 2, 3, 1, 2 }, -- R3 = R1 .. R2
		{ 2, 4, 3, 3 }, -- R4 = R3 .. R3
		{ 7, 4 },
	}, { name, "!" }
end

local results = {}
local a = coroutine.create(function()
	local code, consts = program("alpha")
	results.a = vm(code, consts, true)
end)
local b = coroutine.create(function()
	local code, consts = program("beta")
	results.b = vm(code, consts, true)
end)
-- in turn: a's and b's virtual instructions alternate
while coroutine.status(a) ~= "dead" or coroutine.status(b) ~= "dead" do
	if coroutine.status(a) ~= "dead" then
		coroutine.resume(a)
	end
	if coroutine.status(b) ~= "dead" then
		coroutine.resume(b)
	end
end
local code, consts = program("gamma")
print(results.a, results.b, vm(code, consts, false))
