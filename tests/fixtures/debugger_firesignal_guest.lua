-- Guest for tests/debugger_firesignal_runtime.cmake: handlers the program
-- connects and never fires itself, and a thread parked in Wait(); the setup
-- fires them with xdebug.fire_signal. R is declared virtual context by the
-- setup, so the engine lists the handler's write to it -- if it sees it.
R = { 0, 41 }
local ev = Instance.new("BindableEvent")
EVENT = ev
ev.Event:Connect(function(x, tag)
	R[1] = R[2] + x
	print("handler", R[1], tag, debug.info(2, "f") == nil)
end)
local part = Instance.new("Part")
PART = part
part:GetPropertyChangedSignal("Name"):Connect(function(...)
	print("name signal", select("#", ...))
end)
task.spawn(function()
	print("waited", ev.Event:Wait())
end)
for i = 1, 5 do
	task.wait(0.05)
end
print("guest done", R[1])
