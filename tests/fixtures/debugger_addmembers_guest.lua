-- Guest for tests/debugger_addmembers_runtime.cmake: uses the members and the
-- class the setup added with xdebug.add_method / add_property / add_class, as
-- a script would use built-in ones.
local folder = Instance.new("Folder")
local part = Instance.new("Part")

-- methods: the most derived class's wins; a dot read is the method itself
print("greet", folder:Greet("bob"))
print("part greet", part:Greet("amy"))
print("twice", folder:Twice(3, 4))
print("dot", type(folder.Greet), folder.Greet == part.Greet, folder.Greet(folder, "dot"))
print("no receiver", pcall(folder.Greet))
-- as native as a built-in method: a C function under its own name
print("native", debug.info(folder.Greet, "s"), debug.info(folder.Greet, "n"), debug.info(folder.GetChildren, "s"))
print("raises", pcall(function()
	return folder:Fail()
end))
print("not on folder", pcall(function()
	return part.Twice
end))

-- properties: read-only, and writable with its signals
print("answer", folder.Answer, pcall(function()
	folder.Answer = 1
end))
local changed = {}
folder.Changed:Connect(function(name)
	table.insert(changed, "Changed:" .. tostring(name))
end)
folder:GetPropertyChangedSignal("Note"):Connect(function()
	table.insert(changed, "Note signal")
end)
print("note", folder.Note, part.Note)
folder.Note = "set"
folder.Note = "set" -- the value it holds: no signal
folder.Note = nil
print("note after", folder.Note, part.Note)
task.wait()
print("signals", table.concat(changed, ", "))

-- a class of the host's: an Instance with its own members
local widget = Instance.new("Widget")
print("widget", widget.ClassName, widget.Name, typeof(widget), widget:IsA("Widget"), widget:IsA("Instance"), widget:IsA("Part"))
print("widget props", widget.Size2, widget.Kind, pcall(function()
	widget.Kind = "other"
end))
widget.Size2 = 20
print("widget size", widget.Size2)
print("spin", widget:Spin(3))
print("inherited", widget:Greet("w"))
widget.Parent = workspace
print("parented", workspace:FindFirstChild("Widget") == widget, widget:GetFullName())
local child = Instance.new("Folder")
child.Note = "child note"
child.Parent = widget
local copy = widget:Clone()
-- what was assigned is the copy's too, its descendants' as well
print("clone", copy.ClassName, copy:Spin(1), copy.Size2, copy:FindFirstChild("Folder").Note)
copy.Size2 = 30
print("clone apart", copy.Size2, widget.Size2)
widget:Destroy()
print("destroyed", widget.Parent)
print("folder has no Spin", pcall(function()
	return folder.Spin
end))
print("unknown class", pcall(Instance.new, "Gizmo"))

-- the setup removes Twice here
STAGE = 2
print("removed", pcall(function()
	return folder:Twice(1, 2)
end))
