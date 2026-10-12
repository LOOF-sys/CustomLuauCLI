-- Setup for tests/symbolic_storage_runtime.cmake. SIZES is substituted by the
-- test: {} (the defaults: nothing of this run reaches disk), or segments and
-- read-in regions of a few KB, so that the C-symbolic output and the history
-- are stored to disk and read back many times over.
symbolic.options(1, SIZES)
symbolic.accelerate(1, true)

local bound = false
local registration
registration = xdebug.connect("operation", function(context)
	if not bound and debug.info(context.fn, "n") == "vm" then
		bound = true
		symbolic.vcontext(1, { ["local"] = "R" })
		symbolic.vpc(1, { ["local"] = "ip" })
		xdebug.disconnect(registration)
	end
	context.resume()
end, "index")

xdebug.fend(function()
	local lines = {}
	for i, entry in symbolic.symbolized(1) do
		local info = entry[1]
		lines[i] = string.format("%d %s %s %s", info.seq, info.kind, info.opcode, entry[2])
	end
	writefile("symbolized.txt", table.concat(lines, "\n") .. "\n")
	-- the first entries again, by csymlist: from the oldest segment
	local first = {}
	for i, entry in symbolic.csymlist(1, { 0, 9 }) do
		first[i + 1] = entry.address .. " " .. entry.string .. " " .. #entry.bytearray
	end
	writefile("csymlist.txt", table.concat(first, "\n") .. "\n")
	local sources, assemblies = symbolic.decompile(1) -- one per thread; this guest has one
	writefile("decompiled.lua", sources[1])
	writefile("assembly.txt", assemblies[1])
	local s = symbolic.stats(1)
	print(string.format("[storage] entries=%d segments=%d stored=%d loads=%d spilled=%d segmentloads=%d", s.symbolized,
		s.outputsegments, s.outputstored, s.outputloads, s.spilled, s.segmentloads))
end)
