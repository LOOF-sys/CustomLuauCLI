--!nolint
-- A script that FINISHES while leaving the scheduler permanently busy.
--
-- This is the shape that made --run-seconds look broken: once the main chunk
-- returns, the drain loop keeps resuming a coroutine that spends nearly all of
-- its time asleep in task.wait. Almost no Lua executes, so the deadline check in
-- the VM interrupt -- which only samples the clock every 65,536 interrupts --
-- effectively never fires, and the process ran until it was killed by hand.
task.spawn(function()
    while true do
        task.wait(0.05)
    end
end)
print("run-seconds-fixture-started")
