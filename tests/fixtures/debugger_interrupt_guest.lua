-- Guest for tests/debugger_interrupt_runtime.cmake: threads standing in every
-- way a thread can wait -- a coroutine suspended in a yield, another one, a
-- task parked in the scheduler -- when the setup interrupts them all.
local co = coroutine.create(function(a)
	local inside = a * 2
	coroutine.yield(inside) -- suspended here when the setup interrupts
	print("co resumed", inside) -- the interrupt rewrote `inside`
end)
print("co yielded", coroutine.resume(co, 21))
local doomed = coroutine.create(function()
	local alive = true
	coroutine.yield()
	print("doomed resumed", alive) -- never: an interrupt asked it to exit
end)
coroutine.resume(doomed)
task.spawn(function()
	local parked = "yes"
	task.wait(0.01) -- parked in the scheduler
	print("parked resumed", parked)
end)
CO, DOOMED = co, doomed
INTERRUPT_HERE = true -- the setup interrupts here
print("main continues")
print("co", coroutine.resume(co))
print("doomed", coroutine.resume(doomed))
print("done")
