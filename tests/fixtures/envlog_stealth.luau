--!nolint
-- *** ENV LOGGING MUST BE INVISIBLE TO THE GUEST. ***
--
-- --envdump instruments what the script does to its host. If enabling it changed
-- anything the guest can observe, a sample could branch on it -- and one in the
-- corpus literally taunts "what we tryna do here?? env logging?" on its
-- anti-analysis path. A logger that can be detected is worse than no logger: the
-- run then measures the sample's evasion branch instead of its real behaviour.
--
-- Every line below is printed under --executor, which hands a guest the FULL
-- introspection surface -- gethook, iscclosure, isexecutorclosure, ishooked,
-- getproto, getinfo, getrawmetatable, getconstants. The test runs this twice,
-- with and without logging, and requires the output to be byte-identical.
local function show(key, value) print(key .. " " .. tostring(value)) end

show("GETHOOK", debug.gethook and (debug.gethook() or "nil") or "absent")
show("PRINT-CCL", iscclosure(print))
show("PRINT-EXEC", isexecutorclosure and isexecutorclosure(print))
show("PRINT-HOOKED", ishooked and ishooked(print))

-- Counts, because instrumenting by INSERTING a wrapper would change them.
show("GENV-COUNT", (function()
    local n = 0 for _ in pairs(getgenv()) do n = n + 1 end return n
end)())
show("RENV-COUNT", (function()
    local n = 0 for _ in pairs(getrenv()) do n = n + 1 end return n
end)())

-- Proto/constant shape, because instrumenting by REWRITING bytecode would show.
show("PRINT-PROTO", (function()
    local ok, p = pcall(debug.getproto, print, 1) return ok and tostring(p) or "n/a"
end)())
show("PRINT-INFO", (function()
    local ok, i = pcall(debug.getinfo, print) return ok and tostring(i and i.what) or "n/a"
end)())
show("CONST-COUNT", (function()
    local f = function() return 1 end
    local ok, c = pcall(debug.getconstants, f) return ok and #c or "n/a"
end)())

-- Metatables, because instrumenting through __index would show here.
show("STRMT-TYPE", type(getrawmetatable("")))
show("GAME-MT", getrawmetatable(game) ~= nil)

print("STEALTH-DONE")
