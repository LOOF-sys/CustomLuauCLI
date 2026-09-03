--!nolint
-- The --debugger SETUP script. It runs ONCE, before the guest, and is not
-- re-entered per stop.
--
-- *** THIS FIXTURE WAS REWRITTEN. *** It previously used a superseded API --
-- a `done` guard, a bare `resume({})` global, and `xdebug.envlog` -- none of
-- which still exist. When they were removed the test was UN-REGISTERED rather
-- than updated, so its seven still-valid assertions stopped running and
-- nothing went red. See ENV_LOG.md and DEBUGGER.md for the current surface.

-- xdebug.getfenv() is a full-access view of the debugged environment: every
-- name the script can reach, not just the few its own getfenv() lists.
local env = xdebug.getfenv()
local names, count = {}, 0
for key in env do
    names[key] = true
    count = count + 1
end
for _, required in ipairs({"print", "game", "string", "hookfunction", "_G"}) do
    assert(names[required], "the full environment did not list " .. required)
end
assert(count > 20, "the full environment listed too little to be the real one")
print("ENV-ITERATED")

-- Files in a callback are real, rooted at ./workspace, and cannot escape it.
writefile("probe/a.txt", "hello")
appendfile("probe/a.txt", "-more")
assert(readfile("probe/a.txt") == "hello-more", "workspace round trip failed")
assert(isfile("probe/a.txt") and isfolder("probe"), "workspace stat failed")
assert(not pcall(writefile, "../escape.txt", "x"), "a .. path escaped the workspace")
assert(not pcall(writefile, "C:/tmp/escape.txt", "x"), "an absolute path escaped the workspace")

-- *** TWO MORE SHAPES, AND THE RULE THEY PIN DOWN. ***
-- A leading "/" is absolute without naming a drive, so a guard that looks for a
-- drive letter alone passes it through.
assert(not pcall(writefile, "/abs.txt", "x"),
    "a root-absolute path escaped the workspace")

-- The rule is ANY ".." SEGMENT, not "resolve the path and see where it lands".
-- Both of these are refused: the first would escape, and the SECOND WOULD NOT --
-- "a/../b.txt" resolves to "b.txt", comfortably inside. Refusing it too is the
-- conservative choice and is what DEBUGGER.md documents ("an absolute path, a
-- drive letter, or a `..` segment is refused"). Asserting only the escaping one
-- would leave a "normalise, then check containment" rewrite passing, which is
-- strictly weaker: it has to get the resolution exactly right on every platform
-- to stay safe, where this rule cannot be got wrong.
assert(not pcall(writefile, "a/../../b.txt", "x"),
    "a .. path escaped the workspace")
assert(not pcall(writefile, "a/../b.txt", "x"),
    "a .. segment that stays INSIDE is now allowed -- the rule was tightened to " ..
    "reject the segment outright, so relaxing it needs a deliberate decision")

-- The message names the ABSOLUTE folder and the way to opt out. The doc warns
-- against matching a short prefix, so both halves are checked -- a refusal that
-- stopped saying how to lift it would leave a caller stuck.
local ok, err = pcall(writefile, "../escape.txt", "x")
assert(not ok, "the escape stopped being refused")
err = tostring(err)
assert(string.find(err, "workspace", 1, true), "the refusal no longer names the folder: " .. err)
assert(string.find(err, "--no-sandbox", 1, true),
    "the refusal no longer names the escape hatch: " .. err)
print("WORKSPACE-OK")

-- Writes reach the table that OWNS the name, so a name can be removed outright
-- rather than only shadowed. Assigning nil through a plain table would be a
-- silent no-op, and so would removing it while the environment stays safeenv:
-- Luau resolves a global into a constant slot once and LOP_GETIMPORT keeps
-- serving it. That is the regression this guards, and it was real.
--
-- Everything after this point reports through warn, because print is gone.
env["print"] = nil
env["injectedByDebugger"] = "yes"
warn("ENV-WRITTEN")
