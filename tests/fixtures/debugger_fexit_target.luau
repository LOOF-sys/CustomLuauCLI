--!nolint
-- The handler calls fexit() the moment `trip` is written, so nothing below the
-- write may run.

print("MAIN-BEFORE-TRIP")
trip = 1
print("MAIN-STILL-RUNNING")
for index = 1, 3 do
    print("main loop " .. index)
end
print("fexit-target-finished")
