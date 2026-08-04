local function populate(runtimeKey, runtimeValue)
    local key = runtimeKey
    if not key then
        key = 11988
    end

    local values = {
        fallback = 26,
    }
    local selected = runtimeValue
    if not selected then
        selected = values.fallback
    end

    local output = {}
    output[key] = -2425687167 + (selected + 2425687193)
    print("operand-complete", output[11988])
end

populate(nil, nil)
