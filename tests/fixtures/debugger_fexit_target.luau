--!nolint
-- fexit() is called from inside a coroutine. exit() would only kill that
-- coroutine and let the main thread run on; fexit() must stop everything.

local co = coroutine.create(function()
    trip = 1
    print("COROUTINE-CONTINUED")
end)
coroutine.resume(co)

print("MAIN-STILL-RUNNING")
for index = 1, 3 do
    print("main loop " .. index)
end
print("fexit-target-finished")
