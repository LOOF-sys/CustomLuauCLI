local prefix = "aggregate-" .. "frame:"

local function worker(value)
    print(prefix .. value)
end

for index = 1, 70 do
    worker(index)
end
