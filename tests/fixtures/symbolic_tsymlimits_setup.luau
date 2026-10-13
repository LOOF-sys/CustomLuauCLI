-- Setup for tests/symbolic_tsymlimits_runtime.cmake; LIMITS_MODE is replaced
-- by the test:
--   none       no limits
--   transfers  options tsym_transfers = 2
--   csym       options tsym_csymlimit = 2
--   jcc        tsym_transfers = 2, and autojcc explores `a > 100`'s body,
--              whose transfers and event must be put back with the path
--   status     tsym_transfers = 3; tsym_status reads a's limits, then sets
--              its transfers to 0 and, later, its events to 1
local mode = "LIMITS_MODE"
symbolic.vcontext(1, { ["local"] = "V", proto = { name = "run" }, name = "V" })
local options = { returns = false }
if mode == "transfers" or mode == "jcc" then
	options.tsym_transfers = 2
elseif mode == "csym" then
	options.tsym_csymlimit = 2
elseif mode == "status" then
	options.tsym_transfers = 3
end
if mode == "jcc" then
	options.autojcc = 200
end
symbolic.options(1, options)
local current = symbolic.options(1)
print(string.format("[options] transfers=%s csym=%s", tostring(current.tsym_transfers), tostring(current.tsym_csymlimit)))
print("[bad option]", pcall(symbolic.options, 1, { tsym_transfers = -1 }))
symbolic.accelerate(1, true)

local function show(state)
	if not state then
		return "nil"
	end
	return string.format("%s/%s", tostring(state.tsym_csymlimit), tostring(state.tsym_transferlimit))
end

-- b = a + 1, before it runs: a holds the vread
local added = false
xdebug.connect("operation", function(context)
	if added or debug.info(context.fn, "n") ~= "run" or mode ~= "status" then
		return
	end
	added = true
	print("[status a]", show(symbolic.tsym_status(1, "a")))
	local set = symbolic.tsym_status(1, "a", { tsym_transferlimit = 0 })
	print("[status set]", show(set), set[1], set[2])
	print("[status b]", show(symbolic.tsym_status(1, "b")))
	print("[status buffer]", pcall(symbolic.tsym_status, 1, { buffer.create(4), 0, 1 }))
	print("[status bad]", pcall(symbolic.tsym_status, 1, "a", { tsym_csymlimit = -1 }))
end, "add")

-- e = a * 2: one event left for a
xdebug.connect("operation", function(context)
	if debug.info(context.fn, "n") ~= "run" or mode ~= "status" then
		return
	end
	print("[status events]", show(symbolic.tsym_status(1, "a", { 1 })))
end, "mul")

xdebug.connect("monitor", function(context)
	if context.protected == false then
		local lines = {}
		for _, entry in symbolic.symbolized(1) do
			local info = entry[1]
			-- every call in run is a print (on an explored path, a stub stands in
			-- for it: an impure call is not made there)
			if info.kind == "call" then
				table.insert(lines, tostring(info.line))
			end
		end
		table.sort(lines, function(x, y)
			return tonumber(x) < tonumber(y)
		end)
		print("[events] " .. table.concat(lines, ","))
		print("[tsymstates]", symbolic.stats(1).tsymstates > 0)
	end
	context.resume()
end, "error")
