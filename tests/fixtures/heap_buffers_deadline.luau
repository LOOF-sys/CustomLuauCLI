--!nolint
-- The deadline half of the abnormal-exit check. This must NEVER error and NEVER
-- finish, so that the ONLY thing that can stop it is --run-seconds.
--
-- An earlier version of this test shared one fixture with the error case, and that
-- fixture called error() at the end. The deadline never fired -- the script died
-- first -- so the test passed while exercising the error path twice and the
-- deadline path not at all. The whole run took 0.06s, which is what gave it away.
local secret = buffer.create(16)
buffer.writestring(secret, 0, "SURVIVES-DEADLIN")
local keep = function() return buffer.readu8(secret, 0) end
print("live", keep())

-- work that never drains, so the deadline is the only exit. NOTE: this needs
-- --executor, which supplies the scheduler; without it task.spawn does not exist,
-- the script dies by error, and the deadline path is never reached.
task.spawn(function()
    while true do
        task.wait(0.01)
    end
end)
