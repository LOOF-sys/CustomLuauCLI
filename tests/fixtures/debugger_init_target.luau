--!nolint
-- Arms nothing itself: every breakpoint comes from the init callback.

local config = { mode = "safe" }
config.mode = "fast"
local seen = config.mode

armedGlobal = 7
neverWatched = 9      -- removed during init, so this must not stop

local function onLine()
    local marker = true    -- line 12
    return marker
end
onLine()

print("init-target-ok")
