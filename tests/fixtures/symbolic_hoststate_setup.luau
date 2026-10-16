-- Setup for tests/symbolic_hoststate_runtime.cmake: everything here is host
-- state -- hooks of guest exports, instances made, connected and parented,
-- the DataModel changed while the guest is stopped at a query -- and none of
-- it may become a symbolic event.
local env = xdebug.getfenv()
symbolic.accelerate(1, true)
-- at setup time: hook guest exports from the host
env.hookfunction(env.warn, function(...) end)
env.hookmetamethod(env.game, "__index", env.getrawmetatable(env.game).__index)
local hooked = false
xdebug.connect("monitor", function(c)
	if not hooked then
		hooked = true
		symbolic.vcontext(1, { "container", env.R, name = "R" })
		-- inside a callback: hooks, instances made, parented, connected, all from host state
		env.hookfunction(env.print, function(...) end)
		local p = env.Instance.new("Part", env.workspace)
		p.Name = "HostMade"
		local q = env.Instance.new("BindableEvent")
		q.Event:Connect(function() end)
		q.Parent = env.workspace
	end
	-- the indirect path: the host changes the DataModel while the guest is
	-- stopped at a query
	env.workspace.Name = "Workspace"
	env.workspace:SetAttribute("host", os.clock())
	c.resume()
end, "calls", env.game.FindFirstChild)
symbolic.callbacks(1, 2000, -1, -1, -1, function(context, instructions, history, func)
	print("[asked]", instructions.entries[1] and instructions.entries[1].label)
	return true
end)
xdebug.fend(function()
	local st = symbolic.stats(1)
	print("[stats]", st.instance_events, st.sc_events, st.traced_instances, st.symbolized)
end)
