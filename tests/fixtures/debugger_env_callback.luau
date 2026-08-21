-- Runs once, on the init stop, before the target executes a line.
if done then
    resume({})
    return
end
done = true

-- xdebug.getfenv() is a full-access view of the debugged environment: every
-- name the script can reach, not just the few its own getfenv() lists.
local env = xdebug.getfenv()
local names, count = {}, 0
for key in env do
    count = count + 1
    names[key] = true
end
assert(count > 50, "the full environment should list far more than the script's own")
for _, required in ipairs({"print", "game", "string", "hookfunction", "_G"}) do
    assert(names[required], "full environment is missing " .. required)
end
print("ENV-ITERATED")

-- Writes reach the table that owns the name, so a name can be removed outright
-- rather than only shadowed. Assigning nil through a plain table would be a
-- no-op, which is the regression this guards.
env["print"] = nil
env["injectedByDebugger"] = "yes"
print("ENV-WRITTEN")

-- Files in a callback are real, rooted at ./workspace, and cannot escape it.
writefile("probe/a.txt", "hello")
appendfile("probe/a.txt", "-more")
assert(readfile("probe/a.txt") == "hello-more", "workspace round trip failed")
assert(isfile("probe/a.txt") and isfolder("probe"), "workspace stat failed")
assert(not pcall(writefile, "../escape.txt", "x"), "a .. path escaped the workspace")
assert(not pcall(writefile, "C:/tmp/escape.txt", "x"), "an absolute path escaped the workspace")
print("WORKSPACE-OK")

-- Environment logging can be switched on from here with no --env-log flag.
assert(xdebug.envlog(3, true, "file") == true, "envlog did not apply")
print("ENVLOG-ON")

resume({})
