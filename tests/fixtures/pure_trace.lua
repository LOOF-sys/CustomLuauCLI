local function scale(value)
    return value * 3
end

local output = print
local runtime = { resume = coroutine.resume }
local total = 0
local fallback = tonumber("4") or 0
for index = 1, 4 do
    total += scale(index)
end

local yielded = {}
local worker = coroutine.create(function()
    for index = 1, 2 do
        yielded[index] = scale(index)
        coroutine.yield()
    end
end)
while coroutine.status(worker) ~= "dead" do
    assert(runtime.resume(worker))
end

assert(total == 30)
assert(fallback == 4)
assert(yielded[1] == 3 and yielded[2] == 6)
output("pure-trace-total", total)
