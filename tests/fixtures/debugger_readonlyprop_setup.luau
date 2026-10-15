-- Setup for tests/debugger_readonlyprop_runtime.cmake: where the guest writes
-- SET_HERE, set members it cannot set.
xdebug.connect("watch", function(context)
	local part = context.env.PART
	xdebug.set_readonly_property(game, "PlaceId", 4242)
	xdebug.set_readonly_property(part, "ClassName", "Fake")
	xdebug.set_readonly_property(part, "Name", "Forced")
	xdebug.set_readonly_property(part, "NotAMember", "anything")
	print("[bad]", pcall(xdebug.set_readonly_property, {}, "x", 1))
	context.resume()
end, "SET_HERE", "write")
