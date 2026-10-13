-- Guest for tests/debugger_errorkinds_runtime.cmake: errors a pcall swallows,
-- raised four ways, and one raised by a hook body the debugger installed.
local function try(f) local ok, err = pcall(f) return ok, (string.gsub(tostring(err), "^.*:%d+: ", "")) end
HOOKED = function() return "original" end
rawlen({ HOOKED })
print(1, try(function() return nil .. "x" end))
print(2, try(function() error("plain error") end))
print(3, try(function() return game.NoSuchMember end))
print(4, try(function() workspace.ClassName = "x" end))
print(5, try(function() return HOOKED() end))
