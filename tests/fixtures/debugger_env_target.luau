-- Target for the debugger-environment regression. The setup script rewrites
-- this program's environment before any of these lines run.
--
-- *** IT REPORTS THROUGH warn, NOT print. *** The callback REMOVES print, so a
-- target that reported through print could only pass while the removal
-- silently failed -- which is the defect this test exists to catch.
local sawPrint = pcall(function() print("unused") end)
warn("TARGET print-callable=" .. tostring(sawPrint))
warn("TARGET injected=" .. tostring(injectedByDebugger))
local touched = string.rep("x", 2)
warn("TARGET rep=" .. touched)
warn("debugger-env-target-ok")
