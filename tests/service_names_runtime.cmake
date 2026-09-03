# *** A SERVICE'S NAME IS NOT ALWAYS ITS CLASS NAME. *** tostring(service) and
# service.Name answer the instance NAME, and for most services that is the class
# name -- but not all.
#
# Swept every service under `game` 2026-08-31 (Studio harness, probe SVCNAME1).
# Of 139, exactly THREE differ, and only RunService was modelled here:
#
#     RunService       ->  "Run Service"      (was already right)
#     ScriptContext    ->  "Script Context"   (answered "ScriptContext")
#     TeleportService  ->  "Teleport Service" (answered "TeleportService")
#
# *** THE SETTINGS TREE IS ENTIRELY DISPLAY-NAMED, AND WAS ENTIRELY WRONG. ***
# Every one of these answered its class name:
#
#     settings()                       ->  "Global Settings"
#     UserSettings()                   ->  "GlobalBasicSettings"
#     settings():GetService("NetworkSettings")  ->  "Network"
#     settings():GetService("TaskScheduler")    ->  "Task Scheduler"
#     UserSettings():GetService("UserGameSettings") -> "GameSettings"
#
# Note the crossover: UserGameSettings answers "GameSettings", while the OTHER
# GameSettings answers "Game Options". Two different objects whose names swap
# past each other -- which is exactly why this had to be captured rather than
# derived from the class names.
#
# The negative half matters too and is asserted below: the great majority of
# services DO answer their class name, so a blanket "insert a space before each
# capital" rule would be wrong 136 times out of 139.
#
# Studio also carries objects whose Name is the literal "Instance"
# (AssetDeliveryProxy, VirtualUser) and some with a blank ClassName. Those are
# Studio-context artifacts rather than members of a running game, and are
# deliberately not modelled.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/svcnames.lua"
"local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format(\"SN| WRONG %-22s got [%s] want [%s]\", label, tostring(got), expected))
  end
end
-- the three that differ from their class name
want(\"RunService\", game:GetService(\"RunService\").Name, \"Run Service\")
want(\"ScriptContext\", game:GetService(\"ScriptContext\").Name, \"Script Context\")
want(\"TeleportService\", game:GetService(\"TeleportService\").Name, \"Teleport Service\")
-- ...and a sample of the many that do NOT
for _, c in ipairs({\"Workspace\", \"Lighting\", \"Players\", \"HttpService\",
                    \"CollectionService\", \"SoundService\", \"Debris\",
                    \"TweenService\", \"UserInputService\", \"MarketplaceService\"}) do
  want(c, game:GetService(c).Name, c)
end
-- the settings tree, which is display-named throughout
want(\"settings()\", settings().Name, \"Global Settings\")
want(\"UserSettings()\", UserSettings().Name, \"GlobalBasicSettings\")
want(\"NetworkSettings\", settings():GetService(\"NetworkSettings\").Name, \"Network\")
want(\"TaskScheduler\", settings():GetService(\"TaskScheduler\").Name, \"Task Scheduler\")
want(\"UserGameSettings\", UserSettings():GetService(\"UserGameSettings\").Name, \"GameSettings\")
-- tostring must agree with .Name, since that is how a script usually sees it
want(\"tostring(RunService)\", tostring(game:GetService(\"RunService\")), \"Run Service\")
want(\"tostring(settings())\", tostring(settings()), \"Global Settings\")
print(\"SN| wrong = \" .. tostring(bad))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/svcnames.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

if(NOT all MATCHES "SN\\| wrong = 0")
    message(FATAL_ERROR
        "service names no longer match the captured client:\n${all}")
endif()
