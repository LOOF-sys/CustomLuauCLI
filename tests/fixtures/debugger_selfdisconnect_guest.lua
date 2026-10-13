-- Guest for tests/debugger_selfdisconnect_runtime.cmake: three calls each to
-- two functions the setup monitors, and two caught errors.
function A(n)
	return n
end
function B(n)
	return n
end
READY = true -- the setup registers its monitors here
for i = 1, 3 do
	A(i)
end
for i = 1, 3 do
	B(i)
end
print("errors", pcall(error, "first"), pcall(error, "second"))
print("guest done")
