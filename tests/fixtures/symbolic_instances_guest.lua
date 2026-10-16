-- Guest for tests/symbolic_instances_runtime.cmake: instance tracing and
-- SC-symbolic events (owner, 2026-10-16). Each numbered block is one rule; R is
-- declared virtual context by the setup.
R = { 0, 0 }
-- 1: made in game: C-symbolic
local a = Instance.new("Part", workspace)
a.Name = "InGame"
-- 2: made out of game and never parented: SC, left out
local b = Instance.new("Part")
b.Name = "Orphan"
-- 3: made out of game, changed, then parented: all C-symbolized
local c = Instance.new("Folder")
c.Name = "Later"
c.Parent = workspace
-- 4: a subtree: d under e, then e under game
local e = Instance.new("Model")
local d = Instance.new("Part")
d.Name = "Child"
d.Parent = e
e.Parent = workspace
-- 5: a callback handed to an instance out of game, never parented: never simulated
local f = Instance.new("BindableEvent")
f.Event:Connect(function(x) print("never", x) end)
-- 6: a callback handed over, then the instance parented: simulated then, registration resurfaced
local g = Instance.new("BindableEvent")
g.Event:Connect(function(x) R[2] = x end)
g.Parent = workspace
-- 7: an instance in game: its Connect is C-symbolic and its callback simulated at once
workspace.ChildAdded:Connect(function(child) R[1] = child end)
-- 8: a C-symbolic event depends on an SC creation: the vwrite reaches it
local h = Instance.new("StringValue")
h.Value = "kept"
R[1] = h
-- 9: queries are not events; effects in game are
local q = workspace:FindFirstChild("InGame")
local w = workspace:WaitForChild("InGame")
-- 10: a remote out of game: FireServer is nothing
local remote = Instance.new("RemoteEvent")
remote:FireServer("x")
-- 11: hookfunction of an exported function
hookfunction(print, function(...) R[2] = select("#", ...) end)
-- 12: the instance reaches game on another thread: its callback is still
-- simulated, under its own registration on this thread
local k = Instance.new("BindableEvent")
k.Event:Connect(function(x) R[2] = "crossthread" end)
task.spawn(function() k.Parent = workspace end)
print("guest done")
