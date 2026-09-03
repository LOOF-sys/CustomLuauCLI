--!nolint
-- *** --spoof-source, WHICH DID NOTHING ON ITS OWN. ***
--
-- A chunk loaded at runtime with no chunkname is named after its SOURCE TEXT,
-- so getinfo(f).source carries the formatting -- newlines and tabs a protected
-- one-line file would never have. Flattening them is what the flag is for.
--
-- short_src cannot show this: Lua truncates it at the first newline anyway, so
-- it reads [string "local a = 1..."] whether the flag is on or off. Probing
-- short_src is what made this look like it worked.
local payload = 'local a = 1\n\tlocal b = 2\nreturn debug.getinfo(1)'
local info = loadstring(payload)()
local source = tostring(info.source)
print("HAS_NEWLINE " .. tostring(string.find(source, "\n", 1, true) ~= nil))
print("HAS_TAB " .. tostring(string.find(source, "\t", 1, true) ~= nil))

-- *** LINES MUST BE UNTOUCHED. *** --spoof-source flattens the SOURCE only.
-- The flattening lives inside the line-spoofing walk, which rewrites every
-- line unconditionally, so the obvious fix (just let --spoof-source into that
-- walk) would report every function as defined on line 0 -- a far louder tell
-- than the newlines it hid.
local function where() return debug.info(1, "l") end
print("LINE " .. tostring(where()))
print("SPOOF-SOURCE-DONE")
