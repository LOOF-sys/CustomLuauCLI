--!nolint
-- *** FOUR DOCUMENTED FUNCTIONS THAT NO FIXTURE EVER CALLED. ***
--
-- Found by listing every `### \`name` heading in EXECUTOR_API.md and checking
-- which names appear in non-comment lines of tests/fixtures. Five of 58 never
-- did; __hook_dispatch is internal machinery and is exercised through
-- hookfunction, so these are the four that are API.

-- --- printidentity -----------------------------------------------------------
-- Documented as printing `Current identity is <n>` and RETURNING NOTHING, with
-- the number being the same value getthreadidentity() reports. The link between
-- the two is the part worth pinning: they are separate implementations that
-- must not drift apart.
local returned = {printidentity()}
print("PI-RETURNS " .. #returned)
print("PI-AGREES " .. tostring(getthreadidentity()))

-- --- fireproximityprompt -----------------------------------------------------
-- MODELLED: "Accepted; returns nothing." A stub that started raising, or that
-- began returning a value, would break a guest that calls it bare.
local prompt = Instance.new("ProximityPrompt")
local promptResults = {fireproximityprompt(prompt)}
print("FPP-RETURNS " .. #promptResults)

-- --- setnamecallmethod -------------------------------------------------------
-- Marked REAL, not modelled: it rewrites L->namecall and redirects the dispatch
-- already in flight. The documented example is read "New" / write "Destroy" and
-- watch the original handler run Destroy -- so this calls a method that DOES
-- NOT EXIST and redirects it to one that does. If the redirect stops working
-- the call raises instead, which is a loud and specific failure.
local part = Instance.new("Part")
part.Parent = workspace
local meta = getrawmetatable(part)
setreadonly(meta, false)
local original = meta.__namecall
meta.__namecall = newcclosure(function(self, ...)
    if getnamecallmethod() == "NoSuchMethod" then
        setnamecallmethod("Destroy")
    end
    return original(self, ...)
end)

local ok, err = pcall(function() part:NoSuchMethod() end)
meta.__namecall = original
setreadonly(meta, true)

print("SNM-CALL-OK " .. tostring(ok) .. " " .. tostring(err))
-- Destroy unparents, so this is the observable proof the redirect took effect.
print("SNM-DESTROYED " .. tostring(part.Parent == nil))

-- --- gethwid -----------------------------------------------------------------
-- *** DELIBERATELY DOES NOT ASSERT CROSS-RUN BEHAVIOUR. ***
-- EXECUTOR_API.md says the id is "stable across runs on the same machine"; the
-- implementation comment in RobloxEnvironment.cpp says the opposite, that it is
-- "different every execution", and the binary follows the code. Which one is
-- right is an OPEN QUESTION with privacy consequences -- making it genuinely
-- machine-stable means deriving it from real hardware identifiers and sending
-- that to a protector's license server.
--
-- So this pins only what is true under EITHER answer. Do not add a cross-run
-- assertion here to make the contradiction go away; resolve the contradiction.
local hwid = gethwid()
print("HWID-LEN " .. #hwid)
print("HWID-UPPER-HEX " .. tostring(string.match(hwid, "^[0-9A-F]+$") ~= nil))
-- Stable WITHIN a run: repeated reads and compares must agree, or a protector
-- that reads it twice sees two machines in one session.
print("HWID-STABLE-IN-RUN " .. tostring(gethwid() == hwid))
print("HWID-ALIAS " .. tostring(get_hwid() == hwid))

-- --- the virtual filesystem's size cap ---------------------------------------
-- *** A GUEST-REACHABLE LIMIT ON HOSTILE INPUT. *** writefile goes to an
-- in-memory filesystem, so an unbounded write is an unbounded allocation inside
-- the host analysing the sample. The cap is 2 MB per file. It was working but
-- untested, which is how kMaxDumpDepth came to sit above the depth at which the
-- thing it guarded had already crashed.
local underCap = string.rep("a", 1024 * 1024)
print("VF-UNDER " .. tostring(pcall(writefile, "cap-under.txt", underCap)))

local overCap = string.rep("b", 3 * 1024 * 1024)
local vfOk, vfErr = pcall(writefile, "cap-over.txt", overCap)
print("VF-OVER " .. tostring(vfOk))
print("VF-MESSAGE " .. tostring(string.find(tostring(vfErr), "virtual file limit", 1, true) ~= nil))

-- Appending must respect it too, or the cap is trivially bypassed in a loop.
local appendOk = pcall(function()
    for _ = 1, 4 do appendfile("cap-under.txt", underCap) end
end)
print("VF-APPEND " .. tostring(appendOk))

print("COVERAGE-DONE")
