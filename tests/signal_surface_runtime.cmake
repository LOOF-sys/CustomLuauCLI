# RBXScriptSignal / RBXScriptConnection, captured from a real Roblox client
# 2026-08-30 (Studio harness, probe SIGNAL1). Samples use these constantly --
# PlayerAdded:Wait, Heartbeat:Connect -- so the observable shape is load-bearing.
#
# Twenty-one of twenty-two rows already matched. The one that did not:
#
#     c.Connected = false
#       was: attempt to index RBXScriptConnection with 'Connected'   (raw Luau)
#       is:  Connected is not a valid member of RBXScriptConnection
#
# There was no __newindex on the connection metatable at all, so the write fell
# through to the raw userdata. Note the rule this establishes: a WRITE answers
# "is not a valid member" even for a member that READS fine -- Roblox does not
# distinguish read-only from unknown here, unlike the value datatypes, which say
# "... is read-only and cannot be assigned to". Two surfaces, two rules.
#
# Also pinned because they are easy to "tighten" wrongly: Connect accepts a
# MISSING argument and a NON-FUNCTION, returning a Connection either way, and
# Disconnect is idempotent.
#
# NOT ASSERTED: whether a signal fires synchronously. A client defers -- after
# parenting a child, a ChildAdded handler has NOT yet run -- while this host
# fires immediately. That is Roblox's deferred signal behaviour and changing it
# is a scheduler-wide decision, not a local fix.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/signal.lua"
"local function tos(v) local ok,s = pcall(tostring,v) return ok and s or \"<raised>\" end
local function e(label, f)
  local ok, r = pcall(f)
  print(\"SG \" .. label .. \" = \" .. (ok and (\"OK \" .. tos(r)) or (tostring(r):gsub(\"^.*:%d+: \", \"\"))))
end
local p = Instance.new(\"Part\")
p.Parent = workspace
local sig = p.ChildAdded
print(\"SG typeof-signal = \" .. typeof(sig))
print(\"SG tostring-signal = \" .. tos(sig))
print(\"SG signal-eq = \" .. tos(p.ChildAdded == p.ChildAdded))
e(\"signal.NoSuchMember\", function() return sig.NoSuchMember end)
e(\"Connect-missing\", function() return sig:Connect() end)
e(\"Connect-number\", function() return sig:Connect(5) end)
local c = sig:Connect(function() end)
print(\"SG typeof-connection = \" .. typeof(c))
print(\"SG tostring-connection = \" .. tos(c))
print(\"SG connected-before = \" .. tos(c.Connected))
e(\"connection.NoSuchMember\", function() return c.NoSuchMember end)
e(\"write-Connected\", function() c.Connected = false end)
c:Disconnect()
print(\"SG connected-after = \" .. tos(c.Connected))
e(\"disconnect-twice\", function() c:Disconnect() return \"ok\" end)
p:Destroy()
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/signal.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        "SG typeof-signal = RBXScriptSignal"
        "SG tostring-signal = Signal ChildAdded"
        "SG signal-eq = true"
        "SG signal.NoSuchMember = NoSuchMember is not a valid member of RBXScriptSignal"
        # Connect is permissive: a missing argument and a non-function both work
        "SG Connect-missing = OK Connection"
        "SG Connect-number = OK Connection"
        "SG typeof-connection = RBXScriptConnection"
        "SG tostring-connection = Connection"
        "SG connected-before = true"
        "SG connection.NoSuchMember = NoSuchMember is not a valid member of RBXScriptConnection"
        # *** the regression: a WRITE says "not a valid member", not read-only,
        # and certainly not Luau's raw "attempt to index" ***
        "SG write-Connected = Connected is not a valid member of RBXScriptConnection"
        "SG connected-after = false"
        "SG disconnect-twice = OK ok")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "signal surface no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
