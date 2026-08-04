local function protectedCallback()
    local values = {}
    local key = "missing"
    local ignored = values[key] + 1
    return ignored
end

local ok = pcall(protectedCallback)
assert(not ok, "native callback error path was removed")
print("native-callback-error-survived")
