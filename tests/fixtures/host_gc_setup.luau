-- Setup for tests/host_gc_runtime.cmake: a csymcb callback per vwrite, whose
-- context and data are garbage the moment it returns, held weakly here next to
-- one unreferenced table of the host's own.
symbolic.vcontext(1, { "container", ["local"] = "R", proto = { name = "run" }, name = "R" })
local weak = setmetatable({}, { __mode = "k" })
weak[{}] = "sentinel"
local calls = 0
symbolic.csymcb(1, function(context, data)
	calls += 1
	weak[context] = "context"
	weak[data] = "data"
end)
symbolic.accelerate(1, true)
xdebug.fend(function()
	local left = { sentinel = 0, context = 0, data = 0 }
	for _, what in weak do
		left[what] += 1
	end
	local m = symbolic.stats(1, true).memory
	print(string.format("[host] calls=%d sentinel=%d context=%d data=%d luahost=%d collections=%d",
		calls, left.sentinel, left.context, left.data, m.luahost, m.hostcollections))
end)
