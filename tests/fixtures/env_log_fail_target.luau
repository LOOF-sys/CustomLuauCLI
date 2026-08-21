--!nolint
-- Ends with an unprotected error. debugprotectederror never fires for one, so
-- without the run-outcome line the log would end with no sign of what stopped it.
print("before the failure")
pcall(function() error("caught-and-swallowed") end)
local nothing = nil
return nothing.boom
