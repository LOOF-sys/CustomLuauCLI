# The ten sequence-valued properties are WRITABLE, not just readable.
#
# Their defaults are COMPUTED in the read path rather than seeded, because the
# model's property map cannot build a NumberSequence or ColorSequence record.
# That table used to live inside lInstanceIndex, so __newindex knew nothing
# about these members and refused every write with
#
#     Color is not a valid member of UIGradient "UIGradient"
#
# for a member that reads perfectly well. A corpus sample (wearedevs/wrd_obf.lua)
# died on exactly that, and only reached it once --no-sandbox let it past an
# earlier writefile.
#
# Captured 2026-09-03 from a real client through the Studio harness (probe
# SEQWRITE1). The defaults were already correct here; only the write side was
# wrong. Both halves are pinned:
#
#   * a correctly typed value is ACCEPTED and READS BACK -- the read-back is the
#     half that catches a write which is accepted and then discarded, because
#     the computed default would otherwise keep being served;
#   * a wrong type is a TYPE error naming the datatype, never a membership
#     error: "Unable to assign property Color. ColorSequence expected, got
#     Color3". A Roblox datatype names ITS type, not "userdata".
#
# *** THE NEGATIVES MATTER. *** A fix that simply let any key through would pass
# the accept rows and fail these: an unknown member must still be refused, and
# assigning a NumberSequence where a ColorSequence belongs must still raise.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/seq.lua"
"local out = {}
local function say(s) out[#out + 1] = \"SQ| \" .. s end
local function try(label, f)
    local ok, e = pcall(f)
    say(label .. \" = \" .. (ok and \"OK\" or (\"RAISED \" .. tostring(e))))
end
local g = Instance.new(\"UIGradient\")
try(\"gradient colour\", function() g.Color = ColorSequence.new(Color3.new(1, 0, 0)) end)
say(\"gradient colour reads \" .. tostring(g.Color))
try(\"gradient alpha\", function() g.Transparency = NumberSequence.new(0.25) end)
say(\"gradient alpha reads \" .. tostring(g.Transparency))
local b = Instance.new(\"Beam\")
try(\"beam colour\", function() b.Color = ColorSequence.new(Color3.new(0, 1, 0)) end)
say(\"beam colour reads \" .. tostring(b.Color))
local p = Instance.new(\"ParticleEmitter\")
try(\"emitter size\", function() p.Size = NumberSequence.new(3) end)
say(\"emitter size reads \" .. tostring(p.Size))
-- an untouched instance still serves the captured default
say(\"default gradient colour \" .. tostring(Instance.new(\"UIGradient\").Color))
say(\"default beam alpha \" .. tostring(Instance.new(\"Beam\").Transparency))
say(\"default emitter size \" .. tostring(Instance.new(\"ParticleEmitter\").Size))
-- wrong types are TYPE errors, naming the datatype
try(\"colour given Color3\", function() g.Color = Color3.new(1, 0, 0) end)
try(\"colour given number\", function() g.Color = 5 end)
try(\"colour given nil\", function() g.Color = nil end)
try(\"colour given NumberSequence\", function() g.Color = NumberSequence.new(1) end)
try(\"alpha given number\", function() g.Transparency = 0.5 end)
-- and an unknown member is STILL a membership error
try(\"unknown member\", function() g.NoSuchThing = 1 end)
-- FontFace has the SAME shape: computed on read, and it was refused on write
local t = Instance.new(\"TextLabel\")
say(\"font default \" .. tostring(t.FontFace))
try(\"font write\", function() t.FontFace = Font.new(\"rbxasset://fonts/families/Arial.json\") end)
say(\"font reads \" .. tostring(t.FontFace))
try(\"font given number\", function() t.FontFace = 5 end)
try(\"font given EnumItem\", function() t.FontFace = Enum.Font.Gotham end)
-- and the class that has Font but NOT FontFace must still refuse it
try(\"bounds FontFace\", function() return Instance.new(\"GetTextBoundsParams\").FontFace end)
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/seq.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()

set(all "${out}${err}")

string(REGEX MATCHALL "SQ\\| " rows "${all}")
list(LENGTH rows row_count)
if(NOT row_count EQUAL 23)
    message(FATAL_ERROR
        "expected exactly 23 probe rows, got ${row_count} -- the script died "
        "early and the assertions below prove nothing:\n${all}")
endif()

foreach(expected
        # accepted, and the assigned value must survive the read
        "SQ| gradient colour = OK"
        "SQ| gradient colour reads 0 1 0 0 0 1 1 0 0 0 "
        "SQ| gradient alpha = OK"
        "SQ| gradient alpha reads 0 0.25 0 1 0.25 0 "
        "SQ| beam colour = OK"
        "SQ| beam colour reads 0 0 1 0 0 1 0 1 0 0 "
        "SQ| emitter size = OK"
        "SQ| emitter size reads 0 3 0 1 3 0 "
        # an untouched instance keeps the captured default
        "SQ| default gradient colour 0 1 1 1 0 1 1 1 1 0 "
        "SQ| default beam alpha 0 0.5 0 1 0.5 0 "
        "SQ| default emitter size 0 1 0 1 1 0 "
        # wrong types name the DATATYPE, and are type errors not membership ones
        "SQ| colour given Color3 = RAISED Unable to assign property Color. ColorSequence expected, got Color3"
        "SQ| colour given number = RAISED Unable to assign property Color. ColorSequence expected, got number"
        "SQ| colour given nil = RAISED Unable to assign property Color. ColorSequence expected, got nil"
        "SQ| colour given NumberSequence = RAISED Unable to assign property Color. ColorSequence expected, got NumberSequence"
        "SQ| alpha given number = RAISED Unable to assign property Transparency. NumberSequence expected, got number"
        # and an unknown member is still refused as a member
        "SQ| unknown member = RAISED NoSuchThing is not a valid member of UIGradient"
        # FontFace, same defect and same fix (probe FONTFACE2)
        "SQ| font default Font { Family = rbxasset://fonts/families/LegacyArial.json, Weight = Regular, Style = Normal }"
        "SQ| font write = OK"
        "SQ| font reads Font { Family = rbxasset://fonts/families/Arial.json, Weight = Regular, Style = Normal }"
        "SQ| font given number = RAISED Unable to assign property FontFace. Font expected, got number"
        "SQ| font given EnumItem = RAISED Unable to assign property FontFace. Font expected, got EnumItem"
        # GetTextBoundsParams carries Font, NOT FontFace -- a client refuses this
        "SQ| bounds FontFace = RAISED FontFace is not a valid member of GetTextBoundsParams")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "sequence-valued property assignment no longer matches the client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
