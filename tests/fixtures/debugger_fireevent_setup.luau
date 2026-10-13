-- Setup for tests/debugger_fireevent_runtime.cmake: where the guest writes
-- FIRE_HERE, fire every event it connected, and set members it cannot set.
xdebug.connect("watch", function(context)
	local events = context.env.EVENTS
	print("[fire]", xdebug.fire_event(events.be, "a", 1))
	print("[fire]", xdebug.fire_event(events.re, "r1", "r2"))
	print("[fire]", xdebug.fire_event(events.bf, 21))
	print("[fire]", xdebug.fire_event(events.rf, 5))
	print("[fire]", xdebug.fire_event(events.sv)) -- a ValueBase: its Value
	print("[fire]", xdebug.fire_event(events.part, "Name")) -- .Changed, and the property's own signal
	print("[fire]", xdebug.fire_event(events.part.Changed, "Size")) -- a signal itself
	print("[bad]", pcall(xdebug.fire_event, 5))
	xdebug.set_readonly_property(game, "PlaceId", 4242)
	xdebug.set_readonly_property(events.part, "ClassName", "Fake")
	xdebug.set_readonly_property(events.part, "Name", "Forced")
	xdebug.set_readonly_property(events.part, "NotAMember", "anything")
	print("[bad]", pcall(xdebug.set_readonly_property, {}, "x", 1))
	-- nothing has fired yet: the events fire at the scheduler's next step
	print("[queued]")
	context.resume()
end, "FIRE_HERE", "write")
