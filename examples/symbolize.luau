-- *** THE FLAG THIS EXAMPLE WAS WRITTEN FOR NO LONGER EXISTS. ***
--
-- It used to say:
--   custom-luau.exe --symbolize "[true,false,...]" -O0 -g2 examples/symbolize.luau -- 21
--
-- `--symbolize` is gone: it appears nowhere in the parser, in --help, or in the
-- documentation. Running that line answers
--   error: unknown option: --symbolize
--
-- The Lua below still runs as an ordinary script:
--   custom-luau.exe examples/symbolize.luau
--
-- Four scripts still invoke the removed flag and cannot work either:
--   scripts/test_symbolizer.ps1, test_symbolizer_lineage.ps1,
--   test_symbolizer_timeout.ps1, test_advanced_decompiler.ps1
-- Left in place rather than deleted -- whether the feature is coming back is
-- not mine to decide -- but they are dead as written.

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
