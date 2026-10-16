-- Setup for tests/symbolic_instances_runtime.cmake: what the listing holds
-- and leaves out under instance tracing. (The control run is this setup with
-- symbolic.options(1, { instances = false }) put first.)
local env = xdebug.getfenv()
symbolic.accelerate(1, true)
local declared = false
xdebug.connect("monitor", function(c)
	if not declared and env.R then
		declared = true
		symbolic.vcontext(1, { "container", env.R, name = "R" })
	end
	c.resume()
end, "calls", env.Instance.new)
local asked, walked = 0, 0
symbolic.callbacks(1, 2000, -1, -1, -1, function(context, instructions, history, func)
	asked += 1
	if instructions.entries[1] and #history > 0 then
		walked += 1
	end
	return true, "arg" .. asked
end)
xdebug.fend(function()
	local source = (symbolic.decompile(1) or {})[1] or ""
	local function has(text)
		return string.find(source, text, 1, true) ~= nil
	end
	local function count(text)
		local n, at = 0, 1
		while true do
			local s, e = string.find(source, text, at, true)
			if not s then
				return n
			end
			n += 1
			at = e + 1
		end
	end
	print("[made in game]", has('Instance.new("Part", '), has('.Name = "InGame"'))
	print("[never in game]", has('"Orphan"'))
	print("[parented later]", has('Instance.new("Folder")'), has('.Name = "Later"'))
	print("[subtree]", has('Instance.new("Model")'), has('.Name = "Child"'))
	print("[connects]", count(":Connect(function"))
	local resurfaced = string.find(source, ":Connect(function", 1, true)
	local depended = string.find(source, 'Instance.new("StringValue")', 1, true)
	print("[resurfaced in place]", resurfaced ~= nil and depended ~= nil and resurfaced < depended)
	print("[depended on]", depended ~= nil, has('.Value = "kept"'))
	print("[query, effect]", has("FindFirstChild"), has('WaitForChild("InGame")'))
	print("[remote out of game]", has("FireServer"), has('Instance.new("RemoteEvent")'))
	print("[hook]", has("hookfunction(print, function"))
	print("[cross-thread]", has('local R2 = "crossthread"'))
	print("[asked]", asked, walked)
	-- the listing marks every SC entry: a shadow, or C-symbolized since
	local shadow, converted = 0, 0
	for _, entry in symbolic.symbolized(1, 1) do
		local info = entry[1]
		if info.sc then
			if info.shadow then
				shadow += 1
			else
				converted += 1
			end
		end
	end
	print("[sc entries]", shadow > 0, converted > 0)
end)
