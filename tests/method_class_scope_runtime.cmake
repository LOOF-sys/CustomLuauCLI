# *** A SERVICE METHOD MUST NOT EXIST ON AN ORDINARY INSTANCE. ***
#
# The instance method set is FLAT -- a name in it used to read as a function on
# EVERY instance -- so this host answered part.GetService, part.Kick,
# part.JSONEncode, part.FireServer, part.GetDataStore and part.IsResimulating
# with functions. A real client raises "GetService is not a valid member of
# Part" for every one of them. Measured 2026-08-30 (Studio harness, probe
# VELOIX3): fourteen names read off a Part, fourteen refusals. That is captured
# behaviour, not an inference from the API dump.
#
# This was a broad fingerprinting surface: reading an implausible member off a
# Part and expecting a raise is a cheap, reliable check, and this host answered
# a function every time.
#
# The fix scopes each method to the class that DECLARES it (kMethodOwners,
# generated from the API dump), with isA() covering subclasses -- BasePart
# answers for all nineteen part types, PVInstance for all thirty-three pivotable
# ones. 128 of the 183 method names turned out to be class-specific.
#
# Both directions are asserted, because scoping too eagerly is the obvious way
# to break this: the first block is the fourteen that must now REFUSE on a Part,
# the second is twenty-one that must still RESOLVE on the class that owns them.
# Security-gated and NotScriptable members were excluded when the table was
# generated -- a script cannot see those, so they must not appear here either.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/scope.lua"
"local part = Instance.new(\"Part\")
local leaked = 0
for _, n in ipairs({\"GetService\", \"GetPlayers\", \"JSONEncode\", \"Kick\", \"IsResimulating\", \"FireServer\", \"GenerateGUID\", \"AddItem\", \"SetCore\", \"BindToRenderStep\", \"GetTextSize\", \"GetDataStore\", \"PromptPremiumPurchase\", \"GetCharacterAppearanceInfoAsync\"}) do
  local ok = pcall(function() return part[n] end)
  if ok then print(\"MS| LEAK \" .. n) leaked = leaked + 1 end
end
print(\"MS| leaked = \" .. tostring(leaked))
-- The legacy lowercase ALIASES need the same scoping. They route to methods
-- this host already implements -- sound:play(), model:moveTo(),
-- humanoid:takeDamage() -- and when they were added to the flat method set
-- they answered on every instance, which the reverse audit caught as leaks
-- (Accessory.fire, Accessory.moveTo). Both directions are checked here for
-- the same reason the rest of this file checks both: scoping too eagerly
-- would silently remove a member the class really has.
local aliasLeaked = 0
for _, n in ipairs({\"fire\", \"moveTo\", \"play\", \"pause\", \"stop\", \"takeDamage\", \"isFriendsWith\", \"addItem\", \"getPlayers\", \"players\", \"playerFromCharacter\"}) do
  local ok = pcall(function() return part[n] end)
  if ok then print(\"MS| ALIAS-LEAK \" .. n) aliasLeaked = aliasLeaked + 1 end
end
print(\"MS| aliasLeaked = \" .. tostring(aliasLeaked))
local aliasBroke = 0
local function alias(cls, n)
  local ok, r = pcall(function() return Instance.new(cls)[n] end)
  if not (ok and type(r) == \"function\") then
    print(\"MS| ALIAS-BROKE \" .. cls .. \".\" .. n)
    aliasBroke = aliasBroke + 1
  end
end
alias(\"Sound\", \"play\")
alias(\"Sound\", \"stop\")
alias(\"Model\", \"moveTo\")
alias(\"Humanoid\", \"takeDamage\")
-- The SERVICE aliases route the same way, and one of them is a RENAME rather
-- than a case change: playerFromCharacter -> GetPlayerFromCharacter. A naive
-- lowercase mapping would have missed it.
local function svcAlias(svc, n)
  local ok, r = pcall(function() return game:GetService(svc)[n] end)
  if not (ok and type(r) == \"function\") then
    print(\"MS| ALIAS-BROKE \" .. svc .. \".\" .. n)
    aliasBroke = aliasBroke + 1
  end
end
svcAlias(\"Players\", \"getPlayers\")
svcAlias(\"Players\", \"players\")
svcAlias(\"Players\", \"playerFromCharacter\")
svcAlias(\"Debris\", \"addItem\")
-- Workspace inherits moveTo through isA(Model) rather than its own entry,
-- which is what proves the scoping flows through inheritance.
svcAlias(\"Workspace\", \"moveTo\")
print(\"MS| aliasBroke = \" .. tostring(aliasBroke))
-- the message a client gives for one of them, verbatim
local _, e = pcall(function() return part.GetService end)
print(\"MS| msg = \" .. (tostring(e):gsub(\"^.-:%d+: \", \"\")))
local broke = 0
do local ok, r = pcall(function() return (game).GetService end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE GetService\") broke = broke + 1 end end
do local ok, r = pcall(function() return (game:GetService(\"Players\")).GetPlayers end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE GetPlayers\") broke = broke + 1 end end
do local ok, r = pcall(function() return (game:GetService(\"HttpService\")).JSONEncode end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE JSONEncode\") broke = broke + 1 end end
do local ok, r = pcall(function() return (game:GetService(\"HttpService\")).GenerateGUID end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE GenerateGUID\") broke = broke + 1 end end
do local ok, r = pcall(function() return (game:GetService(\"RunService\")).IsResimulating end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE IsResimulating\") broke = broke + 1 end end
do local ok, r = pcall(function() return (game:GetService(\"RunService\")).IsClient end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE IsClient\") broke = broke + 1 end end
do local ok, r = pcall(function() return (game:GetService(\"Debris\")).AddItem end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE AddItem\") broke = broke + 1 end end
do local ok, r = pcall(function() return (game:GetService(\"StarterGui\")).SetCore end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE SetCore\") broke = broke + 1 end end
do local ok, r = pcall(function() return (game:GetService(\"CollectionService\")).GetTagged end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE GetTagged\") broke = broke + 1 end end
do local ok, r = pcall(function() return (game:GetService(\"TweenService\")).Create end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE Create\") broke = broke + 1 end end
do local ok, r = pcall(function() return (game:GetService(\"MarketplaceService\")).PromptPremiumPurchase end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE PromptPremiumPurchase\") broke = broke + 1 end end
do local ok, r = pcall(function() return (part).GetMass end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE GetMass\") broke = broke + 1 end end
do local ok, r = pcall(function() return (part).GetTouchingParts end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE GetTouchingParts\") broke = broke + 1 end end
do local ok, r = pcall(function() return (part).PivotTo end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE PivotTo\") broke = broke + 1 end end
do local ok, r = pcall(function() return (part).GetPivot end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE GetPivot\") broke = broke + 1 end end
do local ok, r = pcall(function() return (workspace).Raycast end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE Raycast\") broke = broke + 1 end end
do local ok, r = pcall(function() return (Instance.new(\"Model\")).GetBoundingBox end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE GetBoundingBox\") broke = broke + 1 end end
do local ok, r = pcall(function() return (Instance.new(\"RemoteEvent\")).FireServer end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE FireServer\") broke = broke + 1 end end
do local ok, r = pcall(function() return (Instance.new(\"Frame\")).TweenPosition end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE TweenPosition\") broke = broke + 1 end end
do local ok, r = pcall(function() return (Instance.new(\"Humanoid\")).TakeDamage end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE TakeDamage\") broke = broke + 1 end end
do local ok, r = pcall(function() return (Instance.new(\"BindableEvent\")).Fire end)
  if not (ok and type(r) == \"function\") then print(\"MS| BROKE Fire\") broke = broke + 1 end end
-- *** THE LEGACY LOWERCASE FORMS OF GetService. *** Declared on
-- ServiceProvider with Security=None, so a real client answers both. They
-- were invisible to the forward canary, which probes creatable classes and
-- services -- and DataModel is neither, so `game` was never probed at all.
local alias = 0
for _, n in ipairs({\"getService\", \"service\"}) do
  local ok, r = pcall(function() return game[n](game, \"Players\") end)
  if not (ok and r ~= nil and r.ClassName == \"Players\") then
    alias = alias + 1 print(\"MS| BROKE game:\" .. n) end
  -- ...and they stay SCOPED: a Part is not a ServiceProvider
  local ok2 = pcall(function() return Instance.new(\"Part\")[n] end)
  if ok2 then alias = alias + 1 print(\"MS| LEAK Part.\" .. n) end
end
-- the alias must reach the SAME service the canonical spelling does
if game:getService(\"Players\") ~= game:GetService(\"Players\") then
  alias = alias + 1 print(\"MS| ALIAS MISMATCH getService\") end
if game:service(\"Players\") ~= game:GetService(\"Players\") then
  alias = alias + 1 print(\"MS| ALIAS MISMATCH service\") end
print(\"MS| alias = \" .. tostring(alias))
print(\"MS| broke = \" .. tostring(broke))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox local "StarterPlayer.StarterPlayerScripts"
            "${WORK_DIR}/scope.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # not one of the fourteen may resolve on a Part
        "MS| leaked = 0"
        # ...and the refusal reads exactly as a client's does
        "MS| msg = GetService is not a valid member of Part \"Part\""
        # ...while every method still resolves on the class that declares it
        "MS| broke = 0"
        # game:getService() and game:service() resolve, stay scoped to
        # ServiceProvider, and reach the SAME instance as GetService
        "MS| alias = 0"
        # The legacy lowercase aliases -- fire, moveTo, play, pause, stop,
        # takeDamage, isFriendsWith -- must NOT answer on a Part. Adding them to
        # the flat method set alone made every instance answer them, which the
        # reverse audit caught as Accessory.fire and Accessory.moveTo leaks.
        "MS| aliasLeaked = 0"
        # ...and must still answer on the class that declares them. Scoping too
        # tightly is the opposite failure and is just as silent.
        "MS| aliasBroke = 0")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "method scoping no longer matches the captured client:"
            "\n  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
