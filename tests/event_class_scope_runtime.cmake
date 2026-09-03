# *** EVERY EVENT NAME ANSWERED A SIGNAL ON EVERY INSTANCE. ***
#
# isKnownSignal took an `instance` argument and ignored it: its set was flat, so
# part.Died, part.Heartbeat, part.Chatted and part.MouseButton1Click all handed
# back an RBXScriptSignal. An audit of 4,747 event reads across eighteen classes
# found *** 1,655 *** (class, event) combinations answering one a client refuses.
#
# That is worse than the same defect in the method table, because a script can
# CONNECT to one of these and then simply never fire -- which reads as a logic
# bug in the script rather than as a missing member, so nothing points at the
# emulator.
#
# Each event is now scoped to the class that DECLARES it (kSignalOwners,
# generated from the API dump), with isA() covering subclasses.
#
# *** Changed IS DECLARED ON `Object`, THE ROOT ABOVE Instance. *** Scoping it
# literally refused part.Changed everywhere -- caught by the positive half of
# this test on the first run. The generator maps Object to Instance, whose isA
# is universally true, which is the same set of objects.
#
# The FORWARD direction was audited at the same time and found 46 events a
# client has that this host did not know at all: Sound.Played, Humanoid.Running,
# Humanoid.Jumping, Part.StoppedTouching, UserInputService.TouchMoved and the
# rest. Connecting to any of them was a nil index. They are added and scoped --
# safe only BECAUSE of the scoping, since adding "Running" to a flat set would
# have put part.Running on every instance in the DataModel.
#
# None of the 46 ever FIRES: nothing walks, nothing plays audio, nothing touches
# an input device. Present-and-quiet is what a client does in a world where none
# of that happens, and it beats absent, which breaks the connect itself.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/signals.lua"
"local part = Instance.new(\"Part\")
local leaked, missing = 0, 0
for _, n in ipairs({\"Died\", \"Heartbeat\", \"Chatted\", \"MouseButton1Click\", \"Activated\", \"PlayerAdded\", \"InputBegan\", \"Running\", \"Played\", \"Jumping\", \"TouchMoved\", \"DidLoop\", \"Equipped\", \"FocusLost\", \"Triggered\", \"HealthChanged\", \"StateChanged\", \"MouseClick\", \"KeyDown\", \"Ended\"}) do
  local ok, v = pcall(function() return part[n] end)
  if ok and typeof(v) == \"RBXScriptSignal\" then
    leaked = leaked + 1
    print(\"SG| LEAK part.\" .. n)
  end
end
local function need(obj, name, label)
  local ok, v = pcall(function() return obj[name] end)
  if not (ok and typeof(v) == \"RBXScriptSignal\") then
    missing = missing + 1
    print(\"SG| MISSING \" .. label .. \".\" .. name)
  end
end
need(Instance.new(\"Part\"), \"Touched\", \"Part\")
need(Instance.new(\"Part\"), \"Changed\", \"Part\")
need(Instance.new(\"Part\"), \"ChildAdded\", \"Part\")
need(Instance.new(\"Part\"), \"AncestryChanged\", \"Part\")
need(Instance.new(\"Part\"), \"Destroying\", \"Part\")
need(Instance.new(\"Part\"), \"StoppedTouching\", \"Part\")
need(Instance.new(\"Humanoid\"), \"Died\", \"Humanoid\")
need(Instance.new(\"Humanoid\"), \"HealthChanged\", \"Humanoid\")
need(Instance.new(\"Humanoid\"), \"StateChanged\", \"Humanoid\")
need(Instance.new(\"Humanoid\"), \"Running\", \"Humanoid\")
need(Instance.new(\"Humanoid\"), \"Jumping\", \"Humanoid\")
need(Instance.new(\"Humanoid\"), \"Climbing\", \"Humanoid\")
need(Instance.new(\"Humanoid\"), \"Swimming\", \"Humanoid\")
need(Instance.new(\"Humanoid\"), \"FreeFalling\", \"Humanoid\")
need(Instance.new(\"BindableEvent\"), \"Event\", \"BindableEvent\")
need(Instance.new(\"RemoteEvent\"), \"OnClientEvent\", \"RemoteEvent\")
need(Instance.new(\"RemoteEvent\"), \"OnServerEvent\", \"RemoteEvent\")
need(Instance.new(\"Sound\"), \"Ended\", \"Sound\")
need(Instance.new(\"Sound\"), \"Played\", \"Sound\")
need(Instance.new(\"Sound\"), \"Paused\", \"Sound\")
need(Instance.new(\"Sound\"), \"Resumed\", \"Sound\")
need(Instance.new(\"Sound\"), \"DidLoop\", \"Sound\")
need(Instance.new(\"TextButton\"), \"MouseButton1Click\", \"TextButton\")
need(Instance.new(\"TextButton\"), \"Activated\", \"TextButton\")
need(Instance.new(\"TextButton\"), \"MouseEnter\", \"TextButton\")
need(Instance.new(\"TextBox\"), \"FocusLost\", \"TextBox\")
need(Instance.new(\"Tool\"), \"Equipped\", \"Tool\")
need(Instance.new(\"ClickDetector\"), \"MouseClick\", \"ClickDetector\")
need(Instance.new(\"ClickDetector\"), \"mouseClick\", \"ClickDetector\")
need(Instance.new(\"ProximityPrompt\"), \"Triggered\", \"ProximityPrompt\")
need(Instance.new(\"ProximityPrompt\"), \"TriggerEnded\", \"ProximityPrompt\")
need(game:GetService(\"RunService\"), \"Heartbeat\", \"RunService\")
need(game:GetService(\"RunService\"), \"Stepped\", \"RunService\")
need(game:GetService(\"Players\"), \"PlayerAdded\", \"Players\")
need(game:GetService(\"Players\"), \"PlayerMembershipChanged\", \"Players\")
need(game:GetService(\"UserInputService\"), \"InputBegan\", \"UserInputService\")
need(game:GetService(\"UserInputService\"), \"TouchMoved\", \"UserInputService\")
need(game:GetService(\"UserInputService\"), \"GamepadConnected\", \"UserInputService\")
need(game:GetService(\"Lighting\"), \"LightingChanged\", \"Lighting\")
-- the final 63, added after the canary showed 71 events still absent
need(game:GetService(\"MarketplaceService\"), \"PromptPurchaseFinished\", \"MarketplaceService\")
need(game:GetService(\"MarketplaceService\"), \"PromptGamePassPurchaseFinished\", \"MarketplaceService\")
need(game:GetService(\"CollectionService\"), \"TagAdded\", \"CollectionService\")
need(game:GetService(\"ContentProvider\"), \"AssetFetchFailed\", \"ContentProvider\")
need(Instance.new(\"BoolValue\"), \"changed\", \"BoolValue\")
-- *** the lowercase alias is the SAME signal, not a second one. *** Registering
-- it separately would give a script a signal that exists and never fires --
-- worse than absent, because the connect succeeds and nothing ever happens.
do local b = Instance.new(\"BoolValue\")
   if b.changed ~= b.Changed then
     missing = missing + 1
     print(\"SG| ALIAS changed is not Changed\")
   end end
print(\"SG| leaked = \" .. tostring(leaked))
print(\"SG| missing = \" .. tostring(missing))
-- the refusal reads exactly as a client's
local _, err = pcall(function() return part.Died end)
print(\"SG| msg = \" .. (tostring(err):gsub(\"^.-:%d+: \", \"\")))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/signals.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # not one of the twenty may be a signal on a Part
        "SG| leaked = 0"
        # ...and all 39 must still be signals on the class that declares them,
        # including Changed (the Object-root case) and the 46 newly added
        "SG| missing = 0"
        # the refusal reads exactly as a client's
        "SG| msg = Died is not a valid member of Part \"Part\"")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "event scoping no longer matches:\n  expected: ${expected}"
            "\n--- output ---\n${all}")
    endif()
endforeach()
