-- Target for the debugger-environment regression. The callback rewrites this
-- program's environment before any of these lines run.
local sawPrint = pcall(function() print("unused") end)
print("TARGET print-callable=" .. tostring(sawPrint))
print("TARGET injected=" .. tostring(injectedByDebugger))
local touched = string.rep("x", 2)
print("TARGET rep=" .. touched)
print("debugger-env-target-ok")
