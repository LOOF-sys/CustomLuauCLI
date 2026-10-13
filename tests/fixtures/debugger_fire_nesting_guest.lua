-- Guest for tests/debugger_fire_nesting_runtime.cmake: a BindableEvent whose
-- handler runs long enough for the setup's 5 ms timer to ask for the next fire
-- inside it, while the script keeps waiting for 2 seconds.
local be = Instance.new("BindableEvent")
BE = be
local count, deepest = 0, 0
be.Event:Connect(function()
	count += 1
	COUNT = count
	local depth = select(2, string.gsub(debug.traceback(), "\n", ""))
	if depth > deepest then deepest = depth end
	local x = 0
	for i = 1, 20000 do
		x += i
	end
end)
local t0 = os.clock()
while os.clock() - t0 < 2 do
	local y = 0
	for i = 1, 10000 do
		y += i
	end
	task.wait()
end
DONE = true
print("ran", count > 20, "deepest", deepest)
