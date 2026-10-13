-- Setup for tests/heap_store_runtime.cmake: where the Luau heap was.
xdebug.fend(function()
	local m = symbolic.stats(1, true).memory
	print(string.format("[heap] memory=%d disk=%d views=%d stored=%d trims=%d", m.luaumemory, m.luaudisk, m.luauviews, m.luaustored,
		m.luautrims))
end)
