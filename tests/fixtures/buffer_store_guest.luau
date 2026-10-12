-- tests/buffer_store_runtime.cmake: buffers past the in-memory budget live in
-- a file; what the guest reads back must be what it wrote, however they move.
local MB = 1024 * 1024

local function fill(b, seed)
	for offset = 0, buffer.len(b) - 4, 4096 do
		buffer.writeu32(b, offset, (offset // 4096 * 2654435761 + seed) % 4294967296)
	end
	buffer.writeu32(b, buffer.len(b) - 4, seed)
end

local function sum(b)
	local total = 0
	for offset = 0, buffer.len(b) - 4, 4096 do
		total = (total + buffer.readu32(b, offset)) % 4294967296
	end
	return (total + buffer.readu32(b, buffer.len(b) - 4)) % 4294967296
end

-- 8 buffers of 3 MB: past a 4 MB budget most are in the file
local held = {}
for i = 1, 8 do
	held[i] = buffer.create(3 * MB)
	fill(held[i], i)
end
for i = 1, 8 do
	print("first", i, sum(held[i]))
end

-- let half go -- and enough throwaway ones that the collector frees them --
-- and make new ones in their place in the file
for i = 1, 8, 2 do
	held[i] = nil
end
for i = 1, 20 do
	local throwaway = buffer.create(3 * MB)
	buffer.writeu32(throwaway, 0, i)
end
for i = 1, 8, 2 do
	held[i] = buffer.create(3 * MB + 12345)
	fill(held[i], 100 + i)
end

-- copies between buffers, wherever each one lives, and a string round trip
local small = buffer.create(2000)
fill(small, 7)
buffer.copy(held[2], 1000, small, 0, 2000)
buffer.copy(held[8], 5 * 4096, held[3], 0, 64 * 1024)
local text = buffer.tostring(held[6])
local again = buffer.fromstring(text)
print("string", #text, sum(again) == sum(held[6]))

-- long enough for the read-in region to let pages go, then read everything
local started = os.clock()
while os.clock() - started < 0.5 do
end
for i = 1, 8 do
	print("second", i, buffer.len(held[i]), sum(held[i]))
end
print("small", sum(small))
