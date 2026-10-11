-- Guest for tests/symbolic_history_runtime.cmake. V is the virtual context;
-- everything else here is an ordinary register whose history C-sym must follow.
-- Functions live in a table so -O2 cannot inline them.
local Vm = {}

function Vm.run(V)
	local k = 3
	k = k * 5 -- k: load(3), then mul(k, 5)
	local j = k + 1 -- computed before any vread
	V[2] = V[1] + j -- its slice reaches back through j and k to the constant 3
	local q = tostring(7) -- a C call: its history is the call and its argument
	V[3] = V[1] .. q
	local a = 0
	local b = a -- b's history is a's FIRST state
	a = 123
	V[4] = V[1] + a -- uses a = 123 only: a's first state is left alone
	V[5] = V[1] + b -- b -> a's first state -> load(0): still there
	V[6] = V[1] + j -- j's history was emitted with V[2]: not again
	-- every index of a table has its own history: T[13]: load(R[i])[0]
	local t = {}
	t[13] = k + 27
	t.name = "slot"
	local got = t[13] -- load(T[13][0])
	-- every written bit of a buffer, per write: B[bit]: load(bitwidth, value)
	local buf = buffer.create(32)
	buffer.writeu8(buf, 0, 255) -- B[0]: load(8, R[i])
	local byte = buffer.readu8(buf, 0) -- call(buffer.readu8[B[0][0]], ...)
	buffer.writeu16(buf, 2, 4660) -- B[16]: bits 16..31
	local mid = buffer.readu8(buf, 3) -- bits 24..31: no write started there
	local bitcount, bitvalue = 16, 1
	buffer.writebits(buf, 96, bitcount, bitvalue) -- B[96]: load(R[count], R[value])
	local bits = buffer.readu8(buf, 13)
	buffer.writeu32(buf, 4, 7) -- B[32]
	buffer.writeu8(buf, 5, 9) -- B[40], inside B[32]
	local word = buffer.readu32(buf, 4) -- both writes
	-- the table library writes slots too
	local list = { 5, 3, 9, 1 }
	table.sort(list) -- each slot from where its value was: list[1] from list[4]
	local low = list[1]
	local removed = table.remove(list, 2) -- list[2..3] shift down, list[4] = nil
	local dest = {}
	table.move(list, 1, 3, 10, dest) -- dest[10..12] from list[1..3]
	local moved = dest[11]
	select("#", t, buf, list, dest) -- the handler prints these objects' histories
	print("objects", got, byte, mid, bits, word, low, removed, moved)
	V[7] = V[1] + got + byte + mid + bits + word
	V[8] = V[1] + low + removed + moved
	-- a store into a table that came out of a vreg is storage, not an event;
	-- what reads it back carries the store in its history
	local inner = V[9]
	inner.x = 1
	V[10] = V[1] + inner.x
	-- writes nothing reads: each replaced state has no reference left and is
	-- destroyed at once, with the history behind it
	local churn = 0
	for i = 1, 20000 do
		churn = i * 3
	end
	print("probe", j, b, q, got, byte, churn)
end

Vm.run({ 5, [9] = {} })
