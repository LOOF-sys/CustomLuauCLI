--!nolint
-- *** A WATCH HANDLER THAT RE-TRIGGERS ITSELF MUST STOP, NOT RECURSE. ***
--
-- A stop can nest: a callback may run guest code, and that guest code is
-- monitored, so it can trip the same watch again. Debugger::Impl::fire caps that
-- at kMaxNestedStops = 4 "so a handler that re-triggers itself through the guest
-- stops instead of recursing until the stack gives out".
--
-- *** GETTING THIS TO NEST AT ALL TAKES CARE. *** Writing the watched global
-- from the DEBUGGER side does not re-enter -- session.inCallback suppresses it,
-- which is correct, because the debugger must not observe itself. Two probes
-- written that way reached depth 1 and would have "proved" the guard works while
-- exercising nothing. Only calling a GUEST function, which is monitored, nests.
local depth, maxDepth = 0, 0

xdebug.connect("watch", function(context)
    depth = depth + 1
    if depth > maxDepth then maxDepth = depth end
    if depth < 20 then
        local env = xdebug.getfenv()
        if env.guestPoke then env.guestPoke() end
    end
    depth = depth - 1
    if depth == 0 then print("MAXDEPTH " .. maxDepth) end
    context.resume()
end, "armed", "write")

print("SETUP-DONE")
