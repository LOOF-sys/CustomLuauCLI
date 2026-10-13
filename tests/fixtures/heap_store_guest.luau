-- Guest for tests/heap_store_runtime.cmake: tables, strings and closures well
-- past an 8 MB heap budget, written, freed in part, and read back. What it
-- prints must not depend on where the heap lies.
local rows = {}
for i = 1, 60000 do
	rows[i] = { id = i, name = string.rep(string.char(65 + i % 26), 40) .. tostring(i), values = { i, i * 2, i * 3 } }
end
local sum = 0
for i = 1, #rows, 3 do
	sum += rows[i].values[3] + #rows[i].name
end
print("first", sum)
-- drop two of every three, and grow what is left
for i = 1, #rows do
	if i % 3 ~= 0 then
		rows[i] = nil
	else
		rows[i].more = table.create(64, i)
	end
end
local check = 0
for i = 3, 60000, 3 do
	local r = rows[i]
	check += r.id + r.more[64] + #r.name + r.values[2]
end
print("second", check)
local fns = {}
for i = 1, 20000 do
	local captured = i
	fns[i] = function() return captured * 7 end
end
local total = 0
for i = 1, #fns do
	total += fns[i]()
end
print("closures", total)
local big = table.create(400000, 1.5)
print("big", #big, big[400000])
