local values = {}

local function store(target, key, value)
    target[key] = value
end

local function load(target, key)
    return target[key]
end

store(values, "result", "stale-table-slot")
store(values, "result", "table-slot-survived")
print(load(values, "result"))
