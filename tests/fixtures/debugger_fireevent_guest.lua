-- Guest for tests/debugger_fireevent_runtime.cmake: handlers on every kind of
-- event xdebug.fire_event fires, never fired by the guest itself; and the
-- members the setup sets with xdebug.set_readonly_property, read back.
local main = coroutine.running()
local be = Instance.new("BindableEvent")
be.Event:Connect(function(a, b)
	-- the engine starts a handler on a thread of its own, with nothing of what
	-- fired it on the stack
	print("event", a, b, debug.info(2, "f") == nil, coroutine.running() ~= main)
	FIRST_HANDLER = true -- the setup reads xdebug.fire_pending() here
end)
local re = Instance.new("RemoteEvent")
re.OnClientEvent:Connect(function(...)
	print("client event", ...)
end)
local bf = Instance.new("BindableFunction")
bf.OnInvoke = function(x)
	print("invoke", x)
	return x * 2
end
local rf = Instance.new("RemoteFunction")
rf.OnClientInvoke = function(x)
	print("client invoke", x, debug.info(2, "f") == nil)
end
local sv = Instance.new("StringValue")
sv.Value = "hello"
sv.Changed:Connect(function(v)
	print("value changed", v)
end)
local part = Instance.new("Part")
part.Changed:Connect(function(p)
	print("part changed", p)
	if p == "Size" then
		LAST_HANDLER = true -- the last fire's: nothing is pending
	end
end)
part:GetPropertyChangedSignal("Name"):Connect(function()
	print("name signal")
end)
EVENTS = { be = be, re = re, bf = bf, rf = rf, sv = sv, part = part }
FIRE_HERE = true -- the setup fires them all here
print("after fire")
print("placeid", game.PlaceId, typeof(game.PlaceId))
print("classname", part.ClassName)
print("name", part.Name)
print("member", part.NotAMember)
part.Name = "Mine" -- the script's own write: it reads what it wrote from now on
print("name", part.Name)
print("write classname", pcall(function()
	part.ClassName = "X"
end))
print("classname", part.ClassName) -- a refused write leaves the value set
