--!nolint
-- Target for the debugger regression test: one of every watch kind, plus the
-- two write-through paths the callback exercises.

-- A function that runs and returns before any stop happens. The callback
-- inspects it to prove the declared-locals fallback works from `context` too.
function returnedFunction()
    local ghost = "gone"
    return ghost
end
returnedFunction()

-- Table writes and reads.
local config = { mode = "safe" }
xdebug.watch{ kind = "table", name = "config", access = "both" }
config.mode = "fast"
local observed = config.mode
assert(observed == "fast", "table read returned the wrong value")
xdebug.clear()

-- Local writes, detected by value change. The callback rewrites the third one.
local counter = 0
xdebug.watch{ kind = "variable", name = "counter" }
counter = 1
counter = 2
counter = 3
assert(counter == 999, "callback failed to write the local, got " .. tostring(counter))
print("LOCAL-APPLIED")
xdebug.clear()

-- A pending table store the callback replaces before it commits.
local guarded = {}
xdebug.watch{ kind = "table", name = "guarded", access = "write" }
guarded.danger = "ORIGINAL"
assert(guarded.danger == "SAFE", "callback failed to intercept the store, got " .. tostring(guarded.danger))
print("VALUE-APPLIED")
xdebug.clear()

-- Global writes.
xdebug.watch{ kind = "global", name = "smokeGlobal", access = "write" }
smokeGlobal = 42
xdebug.clear()

-- Buffer writes, through the buffer library wrappers.
local packet = buffer.create(16)
xdebug.watch{ kind = "buffer", name = "packet", access = "write" }
buffer.writeu32(packet, 0, 7)
assert(buffer.readu32(packet, 0) == 7, "buffer write did not land")
xdebug.clear()

-- Instance property writes, reported from the property accessor.
local part = Instance.new("Part")
xdebug.watch{ kind = "instance", name = "part", access = "write" }
part.Name = "Renamed"
assert(part.Name == "Renamed", "instance write did not land")
xdebug.clear()

-- An execution breakpoint. The line is derived rather than written down: a
-- hard-coded number silently points at a different statement the moment anything
-- above it moves, and the test would keep passing while checking the wrong line.
local breakpointLine = debug.info(1, "l") + 3
xdebug.breakpoint{ line = breakpointLine }
local reached = true
assert(reached, "unreachable")
xdebug.clear()

-- A coroutine is a separate session: the parent's watches must not follow it.
local watched = {}
xdebug.watch{ kind = "table", name = "watched", access = "write" }
local co = coroutine.create(function()
    local inner = {}
    inner.value = 1
end)
coroutine.resume(co)
xdebug.clear()

print("debugger-target-ok")
