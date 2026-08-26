--!nolint
-- Arms nothing itself: every handler comes from the setup script.

armedGlobal = 7          -- a global write; the watch stops on it
local seen = armedGlobal -- a global read; the "access" watch stops on it too
neverWatched = 9         -- its watch was disconnected, so this must not stop

print("init-target-ok")
