local holder = {
    bit = bit32,
}

local function selectLibrary()
    local selected = missing_runtime_library
    if not selected then
        selected = holder.bit
    end
    return 1, selected
end

local function forwardLibrary()
    local marker, selected = selectLibrary()
    return marker, selected
end

local _, selected = forwardLibrary()
print("nested-table-return", selected.bxor(1, 2))
