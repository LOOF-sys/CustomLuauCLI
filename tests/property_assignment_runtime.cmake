# Assigning to instance properties: nil, wrong types, and the type NAMES used in
# the message. Captured from a real Roblox client 2026-08-30 (Studio harness,
# probes DEFAULTS1 / CUSTOMPP1 / NILASSIGN1).
#
# Three things were wrong here, and one of them made a property permanently
# unclearable:
#
#   * nil is accepted for an OPTIONAL datatype property and refused for a
#     REQUIRED one. This host refused it for both once the property held a value,
#     so a part could be given CustomPhysicalProperties and never have them
#     cleared. The rule is PER PROPERTY -- blanket-allowing nil would let
#     `part.Size = nil` through, which a client refuses, so the test asserts both
#     directions.
#
#   * CFrame is named "CoordinateFrame" in this message -- the legacy name, not
#     the one typeof() answers. Only this message uses it.
#
#   * A non-string Name used Luau's "invalid argument #3 to '__newindex'", naming
#     an internal metamethod no script mentions. A NUMBER must still coerce:
#     part.Name = 5 reads back "5" on a client, so refusing all non-strings would
#     be a different bug.
#
# Also pinned: CurrentPhysicalProperties, which was missing entirely -- it is the
# custom properties when set and the MATERIAL's otherwise, and Mass follows the
# custom density (a 2x2x2 part is 5.6 on Plastic, 40 with a custom density of 5,
# 7.352 on Ice).
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/assign.lua"
"local function tos(v) local ok,s = pcall(tostring,v) return ok and s or \"<raised>\" end
local function e(label, f)
  local ok, err = pcall(f)
  print(\"PA \" .. label .. \" = \" .. (ok and \"ACCEPTED\" or (tostring(err):gsub(\"^.*:%d+: \", \"\"))))
end
local p = Instance.new(\"Part\")
p.Parent = workspace
p.Size = Vector3.new(2, 2, 2)
print(\"PA mass-default = \" .. tos(p.Mass))
print(\"PA current-default = \" .. tos(p.CurrentPhysicalProperties))
p.CustomPhysicalProperties = PhysicalProperties.new(5, 0.4, 0.6)
print(\"PA current-custom = \" .. tos(p.CurrentPhysicalProperties))
print(\"PA mass-custom = \" .. tos(p.Mass))
p.Material = Enum.Material.Ice
print(\"PA mass-ice-custom = \" .. tos(p.Mass))
e(\"clear-optional\", function() p.CustomPhysicalProperties = nil end)
print(\"PA cleared-reads = \" .. tos(p.CustomPhysicalProperties))
print(\"PA current-ice = \" .. tos(p.CurrentPhysicalProperties))
print(\"PA mass-ice = \" .. tos(p.Mass))
e(\"nil-size\", function() p.Size = nil end)
e(\"nil-color\", function() p.Color = nil end)
e(\"nil-cframe\", function() p.CFrame = nil end)
e(\"nil-name\", function() p.Name = nil end)
p.Name = 5
print(\"PA name-number = \" .. p.Name)
p:Destroy()
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/assign.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # CurrentPhysicalProperties: material default, then custom, then back
        "PA mass-default = 5.599999904632568"
        "PA current-default = 0.699999988, 0.300000012, 0.5, 1, 1, 0.300000012"
        "PA current-custom = 5, 0.400000006, 0.600000024, 1, 1, 1"
        # mass follows the CUSTOM density, and keeps doing so across a material change
        "PA mass-custom = 40"
        "PA mass-ice-custom = 40"
        # *** the optional property can be CLEARED -- it could not be before ***
        "PA clear-optional = ACCEPTED"
        "PA cleared-reads = nil"
        "PA current-ice = 0.91900003, 0.0199999996, 0.150000006, 3, 1, 0.200000003"
        "PA mass-ice = 7.3520002365112305"
        # ...while REQUIRED datatype properties still refuse nil
        "PA nil-size = Unable to assign property Size. Vector3 expected, got nil"
        "PA nil-color = Unable to assign property Color. Color3 expected, got nil"
        # *** CFrame is "CoordinateFrame" in this message, not "CFrame" ***
        "PA nil-cframe = Unable to assign property CFrame. CoordinateFrame expected, got nil"
        # Roblox's property wording, not Luau's "__newindex" argument error
        "PA nil-name = Unable to assign property Name. string expected, got nil"
        # ...but a NUMBER still coerces, so this is not "refuse all non-strings"
        "PA name-number = 5")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "property assignment no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
