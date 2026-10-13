-- Guest for tests/debugger_linespoof_runtime.cmake: every way a script reads
-- its own lines, and a chunk named after a multi-line source.
local function where()
	return debug.info(1, "l")
end
print("currentline", where())
print("linedefined", debug.info(where, "l"))
MARK = true -- line 8: the setup's watch reports the line it stopped on
print("runtime error", pcall(function()
	local t = nil
	return t.x
end))
print("error level 1", pcall(function()
	error("up", 1)
end))
local chunk = loadstring("local a = 1\nlocal b = nil\nreturn b.c")
print("chunk error", pcall(chunk))
print("chunk name", debug.info(chunk, "s"))
local traceback = debug.traceback("tb")
print("traceback", (string.gsub((string.gsub(traceback, "%s+$", "")), "\n", " | ")))
