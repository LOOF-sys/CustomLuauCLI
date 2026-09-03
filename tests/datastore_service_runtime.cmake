# DataStoreService. GetDataStore was absent, so every call raised
# "GetDataStore is not a valid member of DataStoreService" -- a sentence no
# client produces.
#
# Both refusals are MEASURED (Studio harness, probe VELOIX2) and they name
# different things:
#
#     GetDataStore("")          DataStore name can't be empty string
#     GetDataStore("t", "")     DataStore scope can't be empty string
#     GetDataStore("test")      an Instance, ClassName "DataStore", Name "test"
#
# *** THE ASYNC METHODS' RETURN SHAPES ARE NOT MEASURED. *** The capture ran in
# Studio, where every one of them refuses with a 403 or 502 because API access
# is off, so what a client answers on SUCCESS could not be captured. What IS
# measured is that all seven exist and are functions. The behaviour asserted
# below is a working in-memory store -- what a real game SERVER has -- chosen
# because an emulator that accepts a write and loses it is worse than one that
# refuses, and refusing is Studio's behaviour rather than a game's.
#
# *** DATASTORES ARE SERVER-ONLY, AND GETTING THAT WRONG IS SELF-DETECTING. ***
# Adding GetDataStore made this host accept the call on a CLIENT too, and an
# anti-tamper sample caught it on the next run: its check passes only when the
# call RAISES, so a working DataStore inside a LocalScript is itself the tell.
# The client-side refusal is asserted separately below. Its wording is the ONE
# unmeasured string here -- it comes from that sample's expected text, because
# the edit-context capture is server-side and could not produce it. It needs a
# Play-mode run at LocalScript level to confirm.
#
# The last three assertions are the ones that catch a careless implementation:
# no emulator-internal member may be readable (this briefly stored its bucket
# key as a PROPERTY, and ds.__StoreKey answered it), and the store methods must
# not leak onto an ordinary instance.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/ds.lua"
"local function e(label, f)
  local ok, r = pcall(f)
  print(string.format(\"DS| %-26s %s\", label,
    ok and (\"OK \" .. tostring(r)) or (tostring(r):gsub(\"^.-:%d+: \", \"\"))))
end
local dss = game:GetService(\"DataStoreService\")
e(\"empty name\", function() return dss:GetDataStore(\"\") end)
e(\"empty scope\", function() return dss:GetDataStore(\"t\", \"\") end)
local ds = dss:GetDataStore(\"test\")
print(\"DS| ClassName = \" .. ds.ClassName)
print(\"DS| Name = \" .. ds.Name)
print(\"DS| cached = \" .. tostring(rawequal(ds, dss:GetDataStore(\"test\"))))
local missing = 0
for _, n in ipairs({\"GetAsync\", \"SetAsync\", \"RemoveAsync\", \"IncrementAsync\", \"UpdateAsync\", \"GetVersionAsync\", \"ListKeysAsync\"}) do
  if typeof(ds[n]) ~= \"function\" then missing = missing + 1 end
end
print(\"DS| missingMethods = \" .. tostring(missing))
ds:SetAsync(\"k\", 42)
e(\"get\", function() return ds:GetAsync(\"k\") end)
e(\"increment\", function() return ds:IncrementAsync(\"n\", 5) end)
e(\"increment again\", function() return ds:IncrementAsync(\"n\", 5) end)
e(\"update\", function() return ds:UpdateAsync(\"k\", function(old) return (old or 0) + 1 end) end)
e(\"remove\", function() return ds:RemoveAsync(\"k\") end)
e(\"get after remove\", function() return ds:GetAsync(\"k\") end)
ds:SetAsync(\"t\", {a = 1})
e(\"table round trip\", function() return ds:GetAsync(\"t\").a end)
-- *** no emulator-internal member may be readable ***
e(\"internal key\", function() return ds.__StoreKey end)
-- ...and the methods must not leak onto an ordinary instance
local part = Instance.new(\"Part\")
e(\"part.GetDataStore\", function() return part.GetDataStore end)
e(\"part.SetAsync\", function() return part.SetAsync end)
")
file(WRITE "${WORK_DIR}/dsclient.lua"
"local ok, err = pcall(function()
  return game:GetService(\"DataStoreService\"):GetDataStore(\"test\")
end)
print(\"DC| client = \" .. (ok and \"ACCEPTED\" or (tostring(err):gsub(\"^.-:%d+: \", \"\"))))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/ds.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "server run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # measured refusals, naming different things
        "DS| empty name                 DataStore name can't be empty string"
        "DS| empty scope                DataStore scope can't be empty string"
        # the store object
        "DS| ClassName = DataStore"
        "DS| Name = test"
        # two calls with one name answer the SAME object
        "DS| cached = true"
        "DS| missingMethods = 0"
        # a working store
        "DS| get                        OK 42"
        "DS| increment                  OK 5"
        "DS| increment again            OK 10"
        "DS| update                     OK 43"
        "DS| remove                     OK 43"
        "DS| get after remove           OK nil"
        # values are not flattened to strings
        "DS| table round trip           OK 1"
        # *** no emulator-internal member is readable ***
        "DS| internal key               __StoreKey is not a valid member of DataStore \"test\""
        # ...and nothing leaks onto an ordinary instance
        "DS| part.GetDataStore          GetDataStore is not a valid member of Part \"Part\""
        "DS| part.SetAsync              SetAsync is not a valid member of Part \"Part\"")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "DataStoreService no longer matches:\n  expected: ${expected}"
            "\n--- output ---\n${all}")
    endif()
endforeach()

# ...and the same call from a CLIENT must be refused
execute_process(
    COMMAND "${EXECUTABLE}" --roblox local "StarterPlayer.StarterPlayerScripts"
            "${WORK_DIR}/dsclient.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE c_out ERROR_VARIABLE c_err RESULT_VARIABLE c_res)
if(NOT c_res EQUAL 0)
    message(FATAL_ERROR "client run failed (${c_res}):\n${c_out}${c_err}")
endif()
if(NOT "${c_out}${c_err}" MATCHES "DC\\| client = DataStore can't be accessed from client")
    message(FATAL_ERROR
        "a DataStore must NOT be reachable from a client:\n${c_out}${c_err}")
endif()
