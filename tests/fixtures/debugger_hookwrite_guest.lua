-- calls the hooked function on a coroutine.wrap thread, then on the main
-- thread, then looks for the files the debugger's hook wrote
coroutine.wrap(function()
	CFrame.new(4, 5, 6)
end)()
CFrame.new(1, 2, 3)
print("guest: isfile hook1/hook2", isfile("hook1.txt"), isfile("hook2.txt"))
print("guest: readfile hook1", (pcall(readfile, "hook1.txt")))
