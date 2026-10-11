-- Guest for tests/debugger_lifecycle_runtime.cmake: three coroutines that end
-- three ways (finished, errored, left suspended), then deferred work the
-- scheduler runs after the main chunk returns.
local a = coroutine.create(function()
	print("a body")
end)
local b = coroutine.create(function()
	error("boom")
end)
local c = coroutine.create(function()
	coroutine.yield()
end)
coroutine.resume(a)
coroutine.resume(b)
coroutine.resume(c)
task.delay(0.05, function()
	print("deferred ran")
end)
print("guest done")
