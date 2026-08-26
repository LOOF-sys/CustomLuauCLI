--!nolint
-- Target for the debugger regression. Every handler is registered by the setup
-- script; this arms nothing itself.

-- A global write the handler intercepts, rewriting 42 -> 999 before it commits.
smokeGlobal = 42
assert(smokeGlobal == 999, "the write-through did not reach the global, got " .. tostring(smokeGlobal))
print("VALUE-APPLIED")

-- A global read, so the "access" watch stops on both directions.
local observed = smokeGlobal

-- An error under a protected call still reaches the error monitor.
pcall(function()
    error("caught error")
end)

print("debugger-target-ok")
