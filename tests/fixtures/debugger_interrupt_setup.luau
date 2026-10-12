-- Setup for tests/debugger_interrupt_runtime.cmake: where the guest writes
-- INTERRUPT_HERE, interrupt every thread, then one coroutine to rewrite a
-- local of it, then another to make it exit.
xdebug.connect("watch", function(context)
	local co, doomed = context.env.CO, context.env.DOOMED
	-- every thread, the one asking included: where each stands
	print("[interrupt all]", xdebug.interrupt(nil, function(ictx)
		local names = {}
		for _, record in ictx.locals do
			table.insert(names, record.name)
		end
		print(string.format("[stop] %s line=%d locals=%s", ictx.interrupt.status, ictx.line, table.concat(names, ",")))
		ictx.resume()
	end))
	-- one thread: a local of a suspended coroutine, rewritten
	print("[interrupt co]", xdebug.interrupt(co, function(ictx)
		for _, record in ictx.locals do
			if record.name == "inside" then
				record.value = 99
			end
		end
		print("[co stop]", ictx.interrupt.status, ictx.interrupt.all, ictx.thread == co, ictx.event, ictx.kind)
		ictx.resume()
	end))
	-- and one told to exit: it unwinds when it next runs
	print("[interrupt doomed]", xdebug.interrupt(doomed, function(ictx)
		ictx.exit("doomed: exited by an interrupt")
	end))
	print("[bad]", pcall(xdebug.interrupt, 5, print))
	print("[bad]", pcall(xdebug.interrupt, nil, 5))
	-- nothing has stopped yet: the interrupts are delivered once this returns
	print("[queued]")
	context.resume()
end, "INTERRUPT_HERE", "write")
