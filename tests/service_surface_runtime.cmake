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
#   * UserInputService:GetPlatform EXISTS and is REFUSED. It reads as a function
#     and calling it raises a capability error -- not "not a valid member",
#     which is what this host answered. Existing-but-refused is not absent.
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
# *** KNOWN LIMITATION, DELIBERATELY NOT ASSERTED AS WORKING. *** A client wires
# the callback: after bf.OnInvoke = f, bf:Invoke(21) returns 42. Value has no
# function alternative, so the function is accepted and dropped here and Invoke
# still answers nil. The row below pins the CURRENT behaviour so the day it is
# implemented this test fails and gets updated, rather than silently drifting.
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
-- the known limitation, pinned as-is
bf.OnInvoke = function(a) return a * 2 end
try(\"Invoke 21 (client says 42)\", function() return bf:Invoke(21) end)
print(table.concat(out, string.char(10)))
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
if(NOT row_count EQUAL 20)
    message(FATAL_ERROR
        "expected exactly 20 probe rows, got ${row_count} -- the script died "
        "early and the assertions below prove nothing:\n${all}")
endif()

foreach(expected
        # exists and is refused -- NOT absent
        "SV| GetPlatform is a function"
        "SV| GetPlatform call = RAISED The current thread cannot call 'GetPlatform' (lacking capability RobloxScript)"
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
        # KNOWN LIMITATION: a client answers 42 here. Pinned so implementing the
        # wiring fails this test loudly instead of drifting unnoticed.
        "SV| Invoke 21 (client says 42) = nil")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "service surface no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
