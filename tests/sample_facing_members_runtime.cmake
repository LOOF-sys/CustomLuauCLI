# Members an anti-tamper sample reads, captured from a real client rather than
# invented. All three were absent, and each failed in a different way:
#
#   * CoreGui.RobloxGui -- a ScreenGui a real client always has. A sample did
#     `local rg = cg:FindFirstChild("RobloxGui")` then `rg.ClassName`, and its
#     own kill() only sets a flag, so the nil fell through and killed the WHOLE
#     run with "attempt to index nil with 'ClassName'". Every other check in
#     that sample passed; this one absence was the entire difference.
#
#   * MarketplaceService.PromptPremiumPurchase -- read, not called, by
#     `typeof(x) == "function"`. Reading an absent member RAISES on Roblox, so
#     an absent member is not a failed check, it is a dead script.
#
#   * Players:GetCharacterAppearanceInfoAsync -- checked in detail: every asset
#     needs a numeric id, a string name, and an assetType TABLE with a string
#     name. Captured for userId 1 (probes VELOIX1/2/3): 17 assets with their
#     real ids, version ids and asset types, six bodyColors, six bodyColor3s,
#     and the scales. The values are pinned, not just the types, because the
#     point of capturing was to avoid a plausible-looking invention.
#
# *** THE TWO SERVICE METHODS MUST NOT APPEAR ON AN ORDINARY INSTANCE. *** The
# method set they were added to is FLAT -- every name in it reads as a function
# on every instance -- so a bare add would have made part.PromptPremiumPurchase
# a function. A real client raises "PromptPremiumPurchase is not a valid member
# of Part"; measured VELOIX3, which tested fourteen shared-list methods on a
# Part and got fourteen refusals. The last two assertions below are that guard.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/members.lua"
"local function tos(v) local ok,s = pcall(tostring,v) return ok and s or \"<raised>\" end

-- CoreGui.RobloxGui
local cg = game:GetService(\"CoreGui\")
local rg = cg:FindFirstChild(\"RobloxGui\")
print(\"CG| RobloxGui = \" .. tos(rg))
print(\"CG| ClassName = \" .. tos(rg and rg.ClassName))
print(\"CG| IsA = \" .. tos(rg and rg:IsA(\"ScreenGui\")))
print(\"CG| FullName = \" .. tos(rg and rg:GetFullName()))

-- the appearance payload
local info = game:GetService(\"Players\"):GetCharacterAppearanceInfoAsync(1)
print(\"CG| assets = \" .. tostring(#info.assets))
print(\"CG| avatarType = \" .. tos(info.playerAvatarType))
print(\"CG| shirtApplied = \" .. tos(info.defaultShirtApplied))
local a1 = info.assets[1]
print(\"CG| a1 = \" .. tos(a1.id) .. \" \" .. tos(a1.name) .. \" \" .. tos(a1.currentVersionId))
print(\"CG| a1type = \" .. tos(a1.assetType.id) .. \" \" .. tos(a1.assetType.name))
print(\"CG| a17type = \" .. tos(info.assets[17].assetType.name))
print(\"CG| torsoColorId = \" .. tos(info.bodyColors.torsoColorId))
print(\"CG| torsoColor3 = \" .. tos(info.bodyColor3s.torsoColor3))
print(\"CG| scaleBodyType = \" .. tos(info.scales.bodyType))
print(\"CG| scaleHeight = \" .. tos(info.scales.height))
-- every asset must satisfy what the sample checks
local bad = 0
for _, a in pairs(info.assets) do
  if type(a.id) ~= \"number\" then bad = bad + 1 end
  if type(a.name) ~= \"string\" then bad = bad + 1 end
  if type(a.assetType) ~= \"table\" then bad = bad + 1 end
  if type(a.assetType.name) ~= \"string\" then bad = bad + 1 end
end
print(\"CG| malformedAssets = \" .. tostring(bad))
local sbad = 0
for _, k in ipairs({\"bodyType\",\"head\",\"height\",\"proportion\",\"depth\",\"width\"}) do
  if type(info.scales[k]) ~= \"number\" then sbad = sbad + 1 end
end
for _, k in ipairs({\"leftArmColorId\",\"torsoColorId\",\"rightArmColorId\",\"headColorId\",\"leftLegColorId\",\"rightLegColorId\"}) do
  if type(info.bodyColors[k]) ~= \"number\" then sbad = sbad + 1 end
end
print(\"CG| malformedScalesColors = \" .. tostring(sbad))

-- PromptPremiumPurchase exists and is callable
print(\"CG| prompt = \" .. typeof(game:GetService(\"MarketplaceService\").PromptPremiumPurchase))

-- *** and neither leaks onto an ordinary Instance ***
local part = Instance.new(\"Part\")
for _, n in ipairs({\"PromptPremiumPurchase\", \"GetCharacterAppearanceInfoAsync\"}) do
  local ok, err = pcall(function() return part[n] end)
  print(\"CG| part.\" .. n .. \" = \" .. (ok and \"EXISTS\" or (tostring(err):gsub(\"^.-:%d+: \", \"\"))))
end
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox local "StarterPlayer.StarterPlayerScripts"
            "${WORK_DIR}/members.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # CoreGui.RobloxGui, exactly as a client reports it
        "CG| RobloxGui = RobloxGui"
        "CG| ClassName = ScreenGui"
        "CG| IsA = true"
        "CG| FullName = CoreGui.RobloxGui"
        # the captured avatar payload
        "CG| assets = 17"
        "CG| avatarType = R15"
        "CG| shirtApplied = false"
        "CG| a1 = 301811432 Oakley Pants 10151325111"
        "CG| a1type = 12 Pants"
        "CG| a17type = Torso"
        "CG| torsoColorId = 23"
        "CG| torsoColor3 = 0.0509804, 0.411765, 0.67451"
        "CG| scaleBodyType = 0"
        "CG| scaleHeight = 1"
        # ...and every asset satisfies what the sample actually checks
        "CG| malformedAssets = 0"
        "CG| malformedScalesColors = 0"
        "CG| prompt = function"
        # *** scoped: absent on an ordinary instance, as on a client ***
        "CG| part.PromptPremiumPurchase = PromptPremiumPurchase is not a valid member of Part \"Part\""
        "CG| part.GetCharacterAppearanceInfoAsync = GetCharacterAppearanceInfoAsync is not a valid member of Part \"Part\"")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "sample-facing members no longer match the captured client:"
            "\n  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
