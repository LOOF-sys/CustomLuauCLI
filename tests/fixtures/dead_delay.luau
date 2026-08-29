--!nolint
-- A cancelled task.delay must NOT hold the run open.
--
-- The guest schedules a long callback and immediately closes the thread, which
-- is correct on its part -- and a real obfuscated sample does exactly this
-- (task.delay(480, f) then coroutine.close(t), 0.068s into the run). The
-- scheduler used to keep the closed entry queued, wait out the ENTIRE delay,
-- and only then discover the thread was dead, printing "cannot resume dead
-- coroutine" after the wait. That turned a run that had finished all its Lua
-- work into an eight-minute hang that looked exactly like an infinite loop.
--
-- 480 rather than a small number on purpose: the test's own timeout is the
-- assertion, so the delay has to be far longer than any plausible run.
local delayed = task.delay(480, function()
    print("dead-delay-FIRED")  -- must never happen: the thread was closed
end)
coroutine.close(delayed)
print("dead-delay-status " .. tostring(coroutine.status(delayed)))

-- A LIVE timer must still be honoured, or "don't wait for dead threads" could
-- be satisfied by not waiting for anything.
task.delay(0.05, function() print("dead-delay-live-fired") end)
print("dead-delay-started")
