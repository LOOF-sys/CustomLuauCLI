-- Guest for tests/debugger_errmon_frames_runtime.cmake: errors pcall catches, at
-- the top level and in a coroutine, each stopped at by an error monitor.
local results = {}
for i = 1, 5 do
	local ok, err = pcall(function() error("boom " .. i) end)
	results[#results + 1] = tostring(ok) .. ":" .. tostring(err):match("boom %d")
end
print("caught", table.concat(results, ","))
local co = coroutine.create(function()
	local ok, err = pcall(function() error("inner") end)
	coroutine.yield(ok, (tostring(err):match("inner")))
	return "done"
end)
print("co", coroutine.resume(co))
print("co", coroutine.resume(co))
print("traceback lines", select(2, string.gsub(debug.traceback(), "\n", "")))
