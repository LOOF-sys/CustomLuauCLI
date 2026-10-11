-- Setup for tests/debugger_lifecycle_runtime.cmake.
--
-- xdebug.end(cb [, thread]) / xdebug.onend: cb(ok, err, thread) when the
-- thread (the guest's main thread when none is given) ends.
-- xdebug.fend(cb): cb(ok, reason) once, when the whole run is over.
xdebug.onend(function(ok, err, thread)
	print("[end] main", ok, err, type(thread))
end)
xdebug["end"](function(ok)
	print("[end] main via end", ok)
end)
xdebug.fend(function(ok, reason)
	print("[fend]", ok, reason)
end)

-- Every coroutine the guest makes gets an end handler. The callback
-- environment is the debugger's own snapshot, so the guest's coroutine.create
-- is reached through xdebug.getfenv().
local create
create = xdebug.hookfunc(xdebug.getfenv().coroutine.create, function(f)
	local co = create(f)
	xdebug.onend(function(ok, err)
		print("[end] coroutine", ok, err)
	end, co)
	return co
end)
