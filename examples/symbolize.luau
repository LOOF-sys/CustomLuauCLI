-- Run with:
-- custom-luau.exe --symbolize "[true,false,true,false,100,1000,true,80,10000,false]" -O0 -g2 examples\symbolize.luau -- 21

local function transform(value)
    local doubled = value * 2
    return doubled + 1
end

local text = (...)
local parsed = tonumber(text) or 0
local result = transform(parsed)

-- This produces a SETGLOBAL event whose source retains the tonumber lineage.
analysisResult = result

print("analysisResult", result)
return result
