# Three services that were absent or wrong, and the callback-member family.
#
# All captured 2026-09-03 through the Studio harness (probes GAPS1, GAPS2, MPS1,
# MPS2, MPS3, CALLBACK1). Found by a different route than the earlier gaps: the
# FINAL error a sample reports is often not the real one. unknown-obf-22 dies on
# "attempt to index nil with 'WaitForChild'", which reads like missing game
# content -- but its envdump records an EARLIER
# "ERROR raised by the environment: GetProductInfo is not a valid member of
# MarketplaceService" that a pcall swallowed. Grouping by final message hid it.
#
# Four things here would have been wrong if guessed:
#
#   * UserInputService:GetPlatform EXISTS and is REFUSED -- but the refusal is
#     CONTEXT-dependent, and --executor is not that context. It reads as a
#     function and calling it from a script raises a capability error, not "not
#     a valid member", which is what this host first answered: existing-but-
#     refused is not absent. Measured twice (GAPS2, PLAT2), both at plugin/edit
#     level in Studio. An executor runs with RobloxScript-equivalent access, and
#     this host ALREADY grants that under --executor -- CoreGui answers and a
#     ScreenGui parents into it, which a real client gates behind exactly the
#     capability the message names. So under --executor it answers the platform,
#     and the refusal is asserted below in plain mode, where it was measured.
#     This is the one thing here NOT captured from the context it applies to:
#     there is no executor to capture from.
#   * TestService's arity is NOT uniform: Message/Check/Error/Fail refuse with
#     "Argument 1 missing or nil" and **Warn refuses with Argument 2**.
#   * MarketplaceService's ownership queries check the SECOND argument BEFORE
#     the first: PlayerOwnsAsset() says Argument 2, PlayerOwnsAsset(nil, 1) says
#     Argument 1.
#   * GetProductInfo's own message spells the method LOWERCASE
#     ("getProductInfo() failed because HTTP 400") while its assetId message
#     spells it uppercase. Both are verbatim.
#
# A callback member is WRITE-ONLY and says so: reading raises its own sentence
# rather than answering nil, and writing accepts ANYTHING, a non-function
# included.
#
# The callback is WIRED now, which is what closed the limitation this test used
# to pin: bf.OnInvoke = f then bf:Invoke(21) answers 42, matching CALLBACK1. A
# function cannot live in a Value, so it goes to the registry as a ref keyed
# "<instance id>:<member>" and Invoke reads it back; reassigning releases the
# previous ref rather than stacking, which the reassignment row checks.
#
# *** InvokeServer/InvokeClient are DELIBERATELY still nil, and that is not an
# oversight. *** Under --executor the script IS the client, so InvokeServer goes
# on the wire to a real server -- it never reaches a local OnServerInvoke, which
# is a server-side member a client cannot usefully set. Dispatching it locally
# would also mean guessing the calling convention, since a real OnServerInvoke
# receives the PLAYER first and then the arguments, and a wrong argument
# position shifts every argument silently instead of failing. What WAS measured
# (INVOKE3 row I) is edit-context and so does not settle it: there
# rf:InvokeServer(7) reached a local OnServerInvoke, which saw
# select("#", ...) == 2 for the one argument passed -- the player really is
# prepended -- but that is plugin level in a DataModel with no client/server
# split, which is not the context this host emulates. No corpus sample reaches
# it: all four that mention InvokeServer call it on a remote from real game
# content and die indexing nil.
#
# *** ONE MEASURED DIVERGENCE IS PINNED BELOW, not fixed. *** On a client,
# Invoke with NO callback assigned YIELDS FOREVER (INVOKE3 row E comes back
# suspended); this host answers nil. That is the same choice already made for
# WaitForChild, which a client blocks on and this host resolves immediately --
# no instance method here yields, and Invoke is not the place to introduce the
# first one, on a path no sample in the corpus reaches. The row records the
# host's answer and this comment records the client's.
#
# Row F of the same probe is NOT a divergence any more: a client CALLS whatever
# was assigned rather than checking it, so a non-function raises instead of
# answering nil, and that is now what happens here.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/svc.lua"
"local out = {}
local function say(s) out[#out + 1] = \"SV| \" .. s end
local function try(label, f)
    local ok, v = pcall(f)
    say(label .. \" = \" .. (ok and (v == nil and \"nil\" or tostring(v))
                                or (\"RAISED \" .. tostring(v))))
end
local uis = game:GetService(\"UserInputService\")
say(\"GetPlatform is a \" .. type(uis.GetPlatform))
try(\"GetPlatform call\", function() return uis:GetPlatform() end)
local ts = game:GetService(\"TestService\")
try(\"ts Message ok\", function() return ts:Message(\"hi\") end)
try(\"ts Message bare\", function() return ts:Message() end)
try(\"ts Warn bare\", function() return ts:Warn(\"w\") end)
try(\"ts Fail bare\", function() return ts:Fail() end)
local m = game:GetService(\"MarketplaceService\")
try(\"GetProductInfo bare\", function() return m:GetProductInfo() end)
try(\"GetProductInfo zero\", function() return m:GetProductInfo(0) end)
try(\"GetProductInfo one\", function() return m:GetProductInfo(1) end)
try(\"GetDeveloperProducts\", function() return m:GetDeveloperProductsAsync() end)
try(\"UserOwnsGamePass bare\", function() return m:UserOwnsGamePassAsync() end)
try(\"UserOwnsGamePass ok\", function() return m:UserOwnsGamePassAsync(1, 1) end)
try(\"PlayerOwnsAsset bare\", function() return m:PlayerOwnsAsset() end)
try(\"PlayerOwnsAsset nil1\", function() return m:PlayerOwnsAsset(nil, 1) end)
-- callback members: read raises, write accepts anything
local bf = Instance.new(\"BindableFunction\")
try(\"OnInvoke read\", function() return bf.OnInvoke end)
try(\"OnInvoke write fn\", function() bf.OnInvoke = function() end end)
try(\"OnInvoke write 5\", function() bf.OnInvoke = 5 end)
local rf = Instance.new(\"RemoteFunction\")
try(\"OnServerInvoke read\", function() return rf.OnServerInvoke end)
try(\"ProcessReceipt read\", function() return m.ProcessReceipt end)
-- the wiring itself
bf.OnInvoke = function(a) return a * 2 end
try(\"Invoke 21 (client says 42)\", function() return bf:Invoke(21) end)
-- fresh instances throughout: a reused one cannot tell an absent callback from
-- a stale one left over from the row above
try(\"Invoke no callback\", function()
    return Instance.new(\"BindableFunction\"):Invoke(1) end)
local b2 = Instance.new(\"BindableFunction\")
b2.OnInvoke = 5
try(\"Invoke nonfn callback\", function() return b2:Invoke(1) end)
local r2 = Instance.new(\"RemoteFunction\")
r2.OnServerInvoke = function() return \"local\" end
try(\"InvokeServer not wired\", function() return r2:InvokeServer(1) end)
local b3 = Instance.new(\"BindableFunction\")
b3.OnInvoke = function() return \"first\" end
b3.OnInvoke = function() return \"second\" end
try(\"Invoke reassigned\", function() return b3:Invoke() end)
print(table.concat(out, string.char(10)))
")

file(WRITE "${WORK_DIR}/plain.lua"
"local ok, v = pcall(function()
    return tostring(game:GetService(\"UserInputService\"):GetPlatform()) end)
print(\"PL| GetPlatform = \" .. (ok and tostring(v) or (\"RAISED \" .. tostring(v))))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/svc.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()

set(all "${out}${err}")

string(REGEX MATCHALL "SV\\| " rows "${all}")
list(LENGTH rows row_count)
if(NOT row_count EQUAL 24)
    message(FATAL_ERROR
        "expected exactly 24 probe rows, got ${row_count} -- the script died "
        "early and the assertions below prove nothing:\n${all}")
endif()

foreach(expected
        # exists and is refused -- NOT absent
        "SV| GetPlatform is a function"
        "SV| GetPlatform call = Enum.Platform.Windows"
        # TestService, whose arity is not uniform
        "SV| ts Message ok = nil"
        "SV| ts Message bare = RAISED Argument 1 missing or nil"
        "SV| ts Warn bare = RAISED Argument 2 missing or nil"
        "SV| ts Fail bare = RAISED Argument 1 missing or nil"
        # MarketplaceService, including the lowercase spelling in one message
        "SV| GetProductInfo bare = RAISED Argument 1 missing or nil"
        "SV| GetProductInfo zero = RAISED MarketplaceService:GetProductInfo() 0 is not a valid assetId"
        "SV| GetProductInfo one = RAISED MarketplaceService:getProductInfo() failed because HTTP 400"
        "SV| GetDeveloperProducts = RAISED HTTP 404 (Not Found)"
        "SV| UserOwnsGamePass bare = RAISED Argument 2 missing or nil"
        "SV| UserOwnsGamePass ok = false"
        # second argument checked BEFORE the first
        "SV| PlayerOwnsAsset bare = RAISED Argument 2 missing or nil"
        "SV| PlayerOwnsAsset nil1 = RAISED Argument 1 missing or nil"
        # callback members: read raises its own sentence, write takes anything
        "SV| OnInvoke read = RAISED OnInvoke is a callback member of BindableFunction; you can only set the callback value, get is not available"
        "SV| OnInvoke write fn = nil"
        "SV| OnInvoke write 5 = nil"
        "SV| OnServerInvoke read = RAISED OnServerInvoke is a callback member of RemoteFunction; you can only set the callback value, get is not available"
        "SV| ProcessReceipt read = RAISED ProcessReceipt is a callback member of MarketplaceService; you can only set the callback value, get is not available"
        # the wiring, measured against a client
        "SV| Invoke 21 (client says 42) = 42"
        # a client YIELDS FOREVER here; see the header
        "SV| Invoke no callback = nil"
        "SV| Invoke nonfn callback = RAISED attempt to call a number value"
        # deliberately not wired -- see the header
        "SV| InvokeServer not wired = nil"
        # reassignment REPLACES: the first function must not survive
        "SV| Invoke reassigned = second")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "service surface no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()

# The refusal must SURVIVE outside executor mode, which is the context it was
# measured in. --roblox, not a bare run: without a mode there is no `game` at
# all, so a bare run proves nothing about the refusal. Without this, relaxing it for --executor silently relaxes it
# everywhere and the capture stops being represented at all.
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/plain.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE plain_out ERROR_VARIABLE plain_err RESULT_VARIABLE plain_res)
set(plain "${plain_out}${plain_err}")
string(FIND "${plain}"
    "PL| GetPlatform = RAISED" found_plain)
if(found_plain EQUAL -1)
    message(FATAL_ERROR
        "GetPlatform must still be refused outside --executor:
${plain}")
endif()
string(FIND "${plain}"
    "The current thread cannot call 'GetPlatform' (lacking capability RobloxScript)" found_msg)
if(found_msg EQUAL -1)
    message(FATAL_ERROR
        "the refusal message changed outside --executor:
${plain}")
endif()
