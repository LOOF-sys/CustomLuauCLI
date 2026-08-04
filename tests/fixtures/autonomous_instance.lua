local discarded = "instance-noise"
local constructor = Instance.new
local part = constructor("Part")
part.Name = "AutonomousPart"

local workspace = game:GetService("Workspace")
part.Parent = workspace

local observedName = part.Name
local observedParent = part.Parent
print(observedName, observedParent.Name)
