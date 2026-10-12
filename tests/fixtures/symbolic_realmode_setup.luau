-- Setup for tests/symbolic_realmode_runtime.cmake.
--
-- symbolic.vmexit(1): the VM has left virtual operation. From the guest's next
-- instruction every instruction is a concrete event as it runs, and what it
-- writes moves on to its next history index but links nothing.
-- symbolic.vmenter(1): back to symbolic operation.
symbolic.accelerate(1, true)

local bound = false
local registration
registration = xdebug.connect("operation", function(context)
	if not bound and debug.info(context.fn, "n") == "vm" then
		bound = true
		symbolic.vcontext(1, { ["local"] = "R" })
		symbolic.vpc(1, { ["local"] = "ip" })
		local env = xdebug.getfenv()
		-- The analyzer knows Native.mix is real-mode code: real mode for the
		-- whole call.
		local mix
		mix = xdebug.hookfunc(env.Native.mix, function(...)
			symbolic.vmexit(1)
			local result = mix(...)
			symbolic.vmenter(1)
			return result
		end)
		-- And marks inside Native.steps: real mode between them.
		local exit, enter
		exit = xdebug.hookfunc(env.Marks.exit, function(...)
			exit(...) -- the mark itself is not part of it
			print("[mark] vmexit was " .. tostring(symbolic.vmexit(1)))
		end)
		enter = xdebug.hookfunc(env.Marks.enter, function(...)
			print("[mark] vmenter was " .. tostring(symbolic.vmenter(1)))
			return enter(...)
		end)
		xdebug.disconnect(registration)
	end
	context.resume()
end, "index")

xdebug.fend(function()
	local entries = symbolic.symbolized(1)
	local real = {}
	local realCount = 0
	for _, entry in entries do
		local info = entry[1]
		if info.real then
			real[info.seq] = true
			realCount += 1
			print(string.format("[real] %s dest=%s version=%s", entry[2], tostring(info.dest), tostring(info.version)))
		end
	end
	-- nothing outside real mode reaches into it
	local reaches = false
	for _, entry in entries do
		local info = entry[1]
		if not info.real then
			for _, dep in info.deps do
				if real[dep] then
					reaches = true
					print("[reach] #" .. info.seq .. " -> #" .. dep)
				end
			end
		end
	end
	print("[check] nothing reaches into real mode: " .. tostring(not reaches))
	-- a - 5, after vmenter, reads a[2]: the register state real mode left,
	-- with no history behind it
	for _, entry in entries do
		local info = entry[1]
		if not info.real and info.kind == "history" and info.label == "sub" then
			local operand = info.operands[1]
			print(string.format("[check] sub reads %s[%s], history %s", tostring(operand.register), tostring(operand.version), tostring(operand.history)))
		end
	end
	local s = symbolic.stats(1)
	print(string.format("[stats] realmode=%s realinstructions=%d realentries=%d", tostring(s.realmode), s.realinstructions, realCount))
	local listing = symbolic.decompile(1)[1] -- thread 1's program
	writefile("decompiled.lua", listing)
	print("[sym] listing begin")
	print(listing)
	print("[sym] listing end")
end)
