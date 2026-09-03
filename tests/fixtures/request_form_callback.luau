--!nolint
-- *** THE TWO SWITCHES THAT CHANGE WHAT AN --online REQUEST LOOKS LIKE. ***
--
-- Both live on the debugger table, which the GUEST CAN NEVER SEE in any mode --
-- xdebug is not a global, it exists only in the debugger's own environment.
-- That is deliberate (a global named xdebug would itself be a tell), and it is
-- why these are reachable only from a --debugger setup script like this one and
-- had no test at all: no ordinary .luau fixture can reach them.
--
-- Everything asserted here is a claim DEBUGGER.md publishes with a worked
-- return value. They are fingerprint controls, so a silent regression changes
-- what every --online request looks like on the wire.

-- *** READ THE DEFAULT FIRST. *** setrequestform() with no argument reports
-- without changing anything, but once the setter below runs the default is
-- gone. The default is the interesting half: it follows the MODE, so this same
-- line must print "executor" under --executor and "roblox" under --roblox.
print("FORM-DEFAULT " .. xdebug.setrequestform())

-- With no argument useragent() only reports. Both returns matter: the full
-- header value AND the mode.
local agent, mode = xdebug.useragent()
print("UA-DEFAULT " .. mode .. " " .. agent)

local studioAgent, studioMode = xdebug.useragent("studio")
print("UA-STUDIO " .. studioMode .. " " .. studioAgent)

local playerAgent, playerMode = xdebug.useragent("player")
print("UA-PLAYER " .. playerMode .. " " .. playerAgent)

-- "Everything after the token is the same either way" -- the ONLY difference
-- between the two agents is the leading product token.
local studioTail = string.gsub(studioAgent, "^RobloxStudio", "")
local playerTail = string.gsub(playerAgent, "^Roblox", "")
print("UA-TAILS-MATCH " .. tostring(studioTail == playerTail))

-- The setter round-trips in both directions and reports what it set.
print("FORM-SET-ROBLOX " .. xdebug.setrequestform("roblox"))
print("FORM-SET-EXECUTOR " .. xdebug.setrequestform("executor"))

-- Anything else is refused, with the value quoted back.
local okAgent, agentErr = pcall(xdebug.useragent, "netscape")
print("UA-REJECTS " .. tostring(okAgent) .. " " .. tostring(agentErr))

local okForm, formErr = pcall(xdebug.setrequestform, "curl")
print("FORM-REJECTS " .. tostring(okForm) .. " " .. tostring(formErr))

print("SETUP-DONE")
