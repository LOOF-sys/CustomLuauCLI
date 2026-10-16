-- Guest for tests/symbolic_hoststate_runtime.cmake: two queries the setup stops
-- at, and nothing else.
R = { 0 }
local found = workspace:FindFirstChild("Nothing")
local again = workspace:FindFirstChild("Nothing")
print("guest done")
