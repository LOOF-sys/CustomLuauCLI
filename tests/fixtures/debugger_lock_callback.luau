--!nolint
-- *** THE FOUR xdebug FUNCTIONS NOTHING EXERCISED. ***
--
-- islocked, unlock and secure_call had NO test at all, and lock had only a
-- comment in debugger_hook_runtime.cmake claiming it was covered -- attached to
-- an assertion about getconstants concealment, which is a different thing
-- entirely. A grep for "xdebug.lock" in tests/ found that comment and reported
-- the surface as covered. It was not.
--
-- getaddress is here for its FORMAT, which the DEBUGGER.md summary table got
-- wrong: it advertised "0x..." while the reference section (and the binary)
-- give bare uppercase hex with no prefix.

-- --- lock / unlock / islocked ------------------------------------------------
-- All three are documented precisely, and the interesting claim is
-- counterintuitive: islocked() DOES NOT REPORT YOUR OWN LOCK. It answers "is
-- another thread holding this", so from the holder it stays false. A reader who
-- assumed otherwise would use it to test re-entrancy and always get "no".
print("LOCK-BEFORE " .. tostring(xdebug.islocked()))
print("LOCK-RET " .. tostring(xdebug.lock()))
print("LOCK-HELD-BY-SELF " .. tostring(xdebug.islocked()))
print("UNLOCK-RET " .. tostring(xdebug.unlock()))
print("LOCK-AFTER " .. tostring(xdebug.islocked()))

-- --- secure_call --------------------------------------------------------------
-- It must be transparent to the CALL itself: whatever func returns comes back,
-- and arguments forward. The frame hiding is what it is for, but a version that
-- hid frames and dropped a return value would be useless.
local function two() return "a", "b" end
local first, second = xdebug.secure_call(1, two)
print("SECURE-RETURNS " .. tostring(first) .. tostring(second))

local function echo(...) return ... end
local x, y = xdebug.secure_call(1, echo, 10, 20)
print("SECURE-FORWARDS " .. tostring(x) .. "," .. tostring(y))

-- Errors must still propagate; a swallowed error inside a stealthed call would
-- be invisible by construction.
local ok, err = pcall(function()
    xdebug.secure_call(1, function() error("boom") end)
end)
print("SECURE-ERROR " .. tostring(ok) .. " " .. tostring(string.find(tostring(err), "boom") ~= nil))

-- --- getaddress format ---------------------------------------------------------
local addr = xdebug.getaddress({})
print("ADDR-SAMPLE " .. tostring(addr))
-- Bare uppercase hex, no 0x, and identity-shaped values only.
print("ADDR-NO-PREFIX " .. tostring(string.sub(tostring(addr), 1, 2) ~= "0x"))
print("ADDR-UPPER-HEX " .. tostring(string.match(tostring(addr), "^[0-9A-F]+$") ~= nil))
print("ADDR-SCALAR-NIL " .. tostring(xdebug.getaddress(5) == nil))

-- The same table twice must give the same identity, or it is not an identity.
local shared = {}
print("ADDR-STABLE " .. tostring(xdebug.getaddress(shared) == xdebug.getaddress(shared)))
-- Both held in locals: two TEMPORARIES could legitimately share an address, the
-- first having been collected before the second was allocated, which would make
-- this assertion flaky rather than wrong.
local other = {}
print("ADDR-DISTINCT " .. tostring(xdebug.getaddress(shared) ~= xdebug.getaddress(other)))

print("SETUP-DONE")
