local operations = {}

function operations:build(target, firstKey, secondKey)
    target[firstKey] = nil
    target[secondKey] = nil
    return {}, 27
end

local target = {}
local built, answer = operations:build(target, 51, 51)
print("autonomous-namecall", answer, built ~= nil)
