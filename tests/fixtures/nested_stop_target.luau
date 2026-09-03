--!nolint
-- guestPoke is called BY the watch handler; being guest code, its write is
-- monitored and trips the same watch again.
function guestPoke() armed = (armed or 0) + 1 end
armed = 1
print("TARGET-DONE")
