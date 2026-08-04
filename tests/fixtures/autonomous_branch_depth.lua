local function selectValue(base, selector)
    local computedKey = selector + 7
    local computedValue = base * 3
    local values = {
        [computedKey] = computedValue,
    }
    return values[computedKey]
end

local base = 5
local selector = 4
print("branch-depth", selectValue(base, selector))
