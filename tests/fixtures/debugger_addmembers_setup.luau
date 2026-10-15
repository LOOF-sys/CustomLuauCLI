-- Setup for tests/debugger_addmembers_runtime.cmake: members and a class the
-- host adds, without hooking __index or __namecall.
print("[add]", xdebug.add_method("Greet", "Instance", function(self, who)
	return "hello " .. tostring(who) .. " from " .. self.ClassName
end))
-- a more derived class's method wins on its instances
print("[add]", xdebug.add_method("Greet", "BasePart", function(self, who)
	return "a part greets " .. tostring(who)
end))
print("[add]", xdebug.add_method("Twice", "Folder", function(self, a, b)
	return a * 2, b * 2
end))
print("[add]", xdebug.add_method("Fail", "Instance", function(self)
	error("no such thing", 0)
end))
print("[add]", xdebug.add_property("Folder", "Answer", 42, true))
print("[add]", xdebug.add_property("Instance", "Note", "start", false))
print("[add]", xdebug.add_class("Widget", {
	Size2 = { 10, false },
	Kind = { "gadget", true },
}, {
	Spin = function(self, n)
		return self.Name .. " spins " .. n
	end,
}))

-- what is refused
print("[bad]", pcall(xdebug.add_class, "Part", {}, {}))
print("[bad]", pcall(xdebug.add_class, "Widget"))
print("[bad]", pcall(xdebug.add_method, "X", "NoSuchClass", function() end))
print("[bad]", pcall(xdebug.add_method, "X", "Instance", 5))
print("[bad]", pcall(xdebug.add_property, "Instance", "Y", 1, "yes"))
print("[bad]", pcall(xdebug.add_class, "Gadget", { P = 5 }))
print("[bad]", pcall(xdebug.add_class, "Gadget", nil, { m = 5 }))
-- nothing of a refused class was added
print("[bad]", pcall(xdebug.add_property, "Gadget", "Z", 1))

-- removing a method: once, then there is none
xdebug.connect("watch", function(context)
	print("[remove]", xdebug.add_method("Twice", "Folder", nil), xdebug.add_method("Twice", "Folder", nil))
	context.resume()
end, "STAGE", "write")
