-- Reports through warn: the handler removes print, so a target that reported
-- through print could only pass while the removal silently failed.
trigger = 1
local sawPrint = pcall(function() print("should-not-appear") end)
warn("TARGET print-callable=" .. tostring(sawPrint))
warn("TARGET injected=" .. tostring(injectedByHandler))
warn("TARGET-OK")
