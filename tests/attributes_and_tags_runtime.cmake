# Attributes and CollectionService, captured from a real Roblox client
# 2026-08-30 (Studio harness, probes ATTRTAG1 / ATTRRULE1 / ATTRCHAR1).
#
# 18 of 22 rows already matched -- all nine attribute value types round-trip with
# the right typeof, and the tag lifecycle was correct. Four did not:
#
#   ATTRIBUTE NAMES ARE VALIDATED and this host accepted anything.
#     The legal set was found by walking every printable ASCII character:
#         legal    A-Z a-z 0-9 _ - . /          (66)
#         illegal  everything else, incl. SPACE  (28), at ANY position
#     and the reserved prefix is "RBX", CASE SENSITIVE -- rbxfoo, Rbxfoo, ROBLOX
#     and ROBLOXfoo are all accepted, so a case-insensitive test refuses three
#     names a client allows.
#
#   CollectionService: OMITTED is fine, an explicit nil is NOT, and the argument
#     NUMBER is inconsistent between methods -- AddTag/HasTag say "Argument 3"
#     for their second argument while GetTagged says "Argument 1" for its first.
#     Each is asserted as measured; a shared helper would have to be wrong for
#     one of them. Instance methods use a third convention again (see
#     instance_method_arguments), which is why all three tests exist.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/attrs.lua"
"local function e(label, f)
  local ok, r = pcall(f)
  print(\"AT \" .. label .. \" = \" .. (ok and (\"OK \" .. tostring(r)) or (tostring(r):gsub(\"^.*:%d+: \", \"\"))))
end
local p = Instance.new(\"Part\")
p.Parent = workspace
-- value types round-trip
p:SetAttribute(\"num\", 1.5)
p:SetAttribute(\"v3\", Vector3.new(1,2,3))
p:SetAttribute(\"enum\", Enum.Axis.X)
print(\"AT num = \" .. tostring(p:GetAttribute(\"num\")) .. \" \" .. typeof(p:GetAttribute(\"num\")))
print(\"AT v3 = \" .. tostring(p:GetAttribute(\"v3\")) .. \" \" .. typeof(p:GetAttribute(\"v3\")))
print(\"AT enum = \" .. tostring(p:GetAttribute(\"enum\")) .. \" \" .. typeof(p:GetAttribute(\"enum\")))
-- name validation
e(\"legal-dash\", function() p:SetAttribute(\"a-b\", 1) return \"set\" end)
e(\"legal-dot\", function() p:SetAttribute(\"a.b\", 1) return \"set\" end)
e(\"legal-slash\", function() p:SetAttribute(\"a/b\", 1) return \"set\" end)
e(\"illegal-space\", function() p:SetAttribute(\"has space\", 1) end)
e(\"illegal-bang\", function() p:SetAttribute(\"has!bang\", 1) end)
e(\"illegal-at\", function() p:SetAttribute(\"has@at\", 1) end)
e(\"empty\", function() p:SetAttribute(\"\", 1) end)
e(\"reserved-RBX\", function() p:SetAttribute(\"RBXfoo\", 1) end)
e(\"lowercase-rbx-ok\", function() p:SetAttribute(\"rbxfoo\", 1) return \"set\" end)
e(\"ROBLOX-ok\", function() p:SetAttribute(\"ROBLOXfoo\", 1) return \"set\" end)
e(\"order-RBX-beats-char\", function() p:SetAttribute(\"RBX bad\", 1) end)
e(\"order-no-prefix-hits-char\", function() p:SetAttribute(\"rbx bad\", 1) end)
-- CollectionService argument handling
local CS = game:GetService(\"CollectionService\")
e(\"addtag-omitted\", function() CS:AddTag(p) return \"noerror\" end)
e(\"addtag-explicit-nil\", function() CS:AddTag(p, nil) end)
e(\"hastag-omitted\", function() return CS:HasTag(p) end)
e(\"hastag-explicit-nil\", function() return CS:HasTag(p, nil) end)
e(\"gettagged-missing\", function() return CS:GetTagged() end)
p:Destroy()
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/attrs.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # values keep their type through the round trip
        "AT num = 1.5 number"
        "AT v3 = 1, 2, 3 Vector3"
        "AT enum = Enum.Axis.X EnumItem"
        # - . / are legal, and were accepted before too
        "AT legal-dash = OK set"
        "AT legal-dot = OK set"
        "AT legal-slash = OK set"
        # *** the validation this host did not have ***
        "AT illegal-space = Attribute name contains illegal character ' ' (\"has space\")"
        "AT illegal-bang = Attribute name contains illegal character '!' (\"has!bang\")"
        "AT illegal-at = Attribute name contains illegal character '@' (\"has@at\")"
        "AT empty = Attribute name cannot be empty (\"\")"
        "AT reserved-RBX = Attempt to assign attribute RBXfoo. CoreScript permission required"
        # ...and the prefix is CASE SENSITIVE -- these two must keep working
        "AT lowercase-rbx-ok = OK set"
        "AT ROBLOX-ok = OK set"
        # *** the RBX check WINS over the character check *** -- a reserved name
        # is refused as reserved even when it is also malformed, which is the
        # opposite of the order that reads naturally and was got wrong first time
        "AT order-RBX-beats-char = Attempt to assign attribute RBX bad. CoreScript permission required"
        "AT order-no-prefix-hits-char = Attribute name contains illegal character ' ' (\"rbx bad\")"
        # omitted is fine, explicit nil is not, and the numbers differ per method
        "AT addtag-omitted = OK noerror"
        "AT addtag-explicit-nil = Argument 3 missing or nil"
        "AT hastag-omitted = OK false"
        "AT hastag-explicit-nil = Argument 3 missing or nil"
        "AT gettagged-missing = Argument 1 missing or nil")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "attributes / CollectionService no longer match the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
