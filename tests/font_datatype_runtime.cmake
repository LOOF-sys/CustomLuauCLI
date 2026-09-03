# Font was a STUB: it constructed and exposed NOTHING. Family, Weight, Style and
# Bold all raised, and fromEnum/fromName/fromId did not exist -- so
# Font.fromEnum was "attempt to call a nil value" where a client answers a Font.
# Captured 2026-08-30 (Studio harness, probes FONT1 and FONT2); every row below
# is measured.
#
# *** ALL 52 FAMILY PATHS ARE ASSERTED, BECAUSE THEY CANNOT BE DERIVED. ***
# The enum name does not give the file name:
#
#     Gotham      -> GothamSSm.json         (not Gotham.json)
#     SourceSans  -> SourceSansPro.json
#     Bodoni      -> AccanthisADFStd.json   (nothing like the name)
#     Garamond    -> Guru.json              (nothing like the name)
#     Arcade      -> PressStart2P.json
#     SciFi       -> Zekton.json
#
# ...and several items share ONE family at different weights: the four Gotham
# entries are Regular/Medium/Bold/Heavy of GothamSSm, ArialBold is Arial at Bold.
#
# *** Bold IS DERIVED FROM Weight, AND THE THRESHOLD IS SemiBold. *** Measured:
# SemiBold, Bold, ExtraBold and Heavy all read true; Regular and Medium read
# false. A guess would have put the line at Bold (700) and been wrong for
# SemiBold. Writing Bold moves Weight instead -- true gives Bold, false gives
# Regular -- because Bold has nowhere of its own to live.
#
# The read/write asymmetry is measured too, not a slip: a missing member READS
# as "'NoSuch' is not a valid member of Font" WITH quotes and WRITES as
# "NoSuch is not a valid member of Font" WITHOUT.
#
# fromName and fromId use DIFFERENT schemes: rbxasset://fonts/families/X.json
# versus rbxassetid://<id> with no suffix.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/font.lua"
"local function tos(v) local ok,s = pcall(tostring,v) return ok and s or \"<raised>\" end
local bad = 0
local function want(item, family, weight, style)
  local f = Font.fromEnum(Enum.Font[item])
  if f.Family ~= family or tostring(f.Weight) ~= \"Enum.FontWeight.\" .. weight
     or tostring(f.Style) ~= \"Enum.FontStyle.\" .. style then
    bad = bad + 1
    print(string.format(\"FN| WRONG %-22s %s %s %s\", item, tos(f.Family), tos(f.Weight), tos(f.Style)))
  end
end
want(\"Legacy\", \"rbxasset://fonts/families/LegacyArial.json\", \"Regular\", \"Normal\")
want(\"Arial\", \"rbxasset://fonts/families/Arial.json\", \"Regular\", \"Normal\")
want(\"ArialBold\", \"rbxasset://fonts/families/Arial.json\", \"Bold\", \"Normal\")
want(\"SourceSans\", \"rbxasset://fonts/families/SourceSansPro.json\", \"Regular\", \"Normal\")
want(\"SourceSansBold\", \"rbxasset://fonts/families/SourceSansPro.json\", \"Bold\", \"Normal\")
want(\"SourceSansLight\", \"rbxasset://fonts/families/SourceSansPro.json\", \"Light\", \"Normal\")
want(\"SourceSansItalic\", \"rbxasset://fonts/families/SourceSansPro.json\", \"Regular\", \"Italic\")
want(\"Bodoni\", \"rbxasset://fonts/families/AccanthisADFStd.json\", \"Regular\", \"Normal\")
want(\"Garamond\", \"rbxasset://fonts/families/Guru.json\", \"Regular\", \"Normal\")
want(\"Cartoon\", \"rbxasset://fonts/families/ComicNeueAngular.json\", \"Regular\", \"Normal\")
want(\"Code\", \"rbxasset://fonts/families/Inconsolata.json\", \"Regular\", \"Normal\")
want(\"Highway\", \"rbxasset://fonts/families/HighwayGothic.json\", \"Regular\", \"Normal\")
want(\"SciFi\", \"rbxasset://fonts/families/Zekton.json\", \"Regular\", \"Normal\")
want(\"Arcade\", \"rbxasset://fonts/families/PressStart2P.json\", \"Regular\", \"Normal\")
want(\"Fantasy\", \"rbxasset://fonts/families/Balthazar.json\", \"Regular\", \"Normal\")
want(\"Antique\", \"rbxasset://fonts/families/RomanAntique.json\", \"Regular\", \"Normal\")
want(\"SourceSansSemibold\", \"rbxasset://fonts/families/SourceSansPro.json\", \"SemiBold\", \"Normal\")
want(\"Gotham\", \"rbxasset://fonts/families/GothamSSm.json\", \"Regular\", \"Normal\")
want(\"GothamMedium\", \"rbxasset://fonts/families/GothamSSm.json\", \"Medium\", \"Normal\")
want(\"GothamBold\", \"rbxasset://fonts/families/GothamSSm.json\", \"Bold\", \"Normal\")
want(\"GothamBlack\", \"rbxasset://fonts/families/GothamSSm.json\", \"Heavy\", \"Normal\")
want(\"AmaticSC\", \"rbxasset://fonts/families/AmaticSC.json\", \"Regular\", \"Normal\")
want(\"Bangers\", \"rbxasset://fonts/families/Bangers.json\", \"Regular\", \"Normal\")
want(\"Creepster\", \"rbxasset://fonts/families/Creepster.json\", \"Regular\", \"Normal\")
want(\"DenkOne\", \"rbxasset://fonts/families/DenkOne.json\", \"Regular\", \"Normal\")
want(\"Fondamento\", \"rbxasset://fonts/families/Fondamento.json\", \"Regular\", \"Normal\")
want(\"FredokaOne\", \"rbxasset://fonts/families/FredokaOne.json\", \"Regular\", \"Normal\")
want(\"GrenzeGotisch\", \"rbxasset://fonts/families/GrenzeGotisch.json\", \"Regular\", \"Normal\")
want(\"IndieFlower\", \"rbxasset://fonts/families/IndieFlower.json\", \"Regular\", \"Normal\")
want(\"JosefinSans\", \"rbxasset://fonts/families/JosefinSans.json\", \"Regular\", \"Normal\")
want(\"Jura\", \"rbxasset://fonts/families/Jura.json\", \"Regular\", \"Normal\")
want(\"Kalam\", \"rbxasset://fonts/families/Kalam.json\", \"Regular\", \"Normal\")
want(\"LuckiestGuy\", \"rbxasset://fonts/families/LuckiestGuy.json\", \"Regular\", \"Normal\")
want(\"Merriweather\", \"rbxasset://fonts/families/Merriweather.json\", \"Regular\", \"Normal\")
want(\"Michroma\", \"rbxasset://fonts/families/Michroma.json\", \"Regular\", \"Normal\")
want(\"Nunito\", \"rbxasset://fonts/families/Nunito.json\", \"Regular\", \"Normal\")
want(\"Oswald\", \"rbxasset://fonts/families/Oswald.json\", \"Regular\", \"Normal\")
want(\"PatrickHand\", \"rbxasset://fonts/families/PatrickHand.json\", \"Regular\", \"Normal\")
want(\"PermanentMarker\", \"rbxasset://fonts/families/PermanentMarker.json\", \"Regular\", \"Normal\")
want(\"Roboto\", \"rbxasset://fonts/families/Roboto.json\", \"Regular\", \"Normal\")
want(\"RobotoCondensed\", \"rbxasset://fonts/families/RobotoCondensed.json\", \"Regular\", \"Normal\")
want(\"RobotoMono\", \"rbxasset://fonts/families/RobotoMono.json\", \"Regular\", \"Normal\")
want(\"Sarpanch\", \"rbxasset://fonts/families/Sarpanch.json\", \"Regular\", \"Normal\")
want(\"SpecialElite\", \"rbxasset://fonts/families/SpecialElite.json\", \"Regular\", \"Normal\")
want(\"TitilliumWeb\", \"rbxasset://fonts/families/TitilliumWeb.json\", \"Regular\", \"Normal\")
want(\"Ubuntu\", \"rbxasset://fonts/families/Ubuntu.json\", \"Regular\", \"Normal\")
want(\"BuilderSans\", \"rbxasset://fonts/families/BuilderSans.json\", \"Regular\", \"Normal\")
want(\"BuilderSansMedium\", \"rbxasset://fonts/families/BuilderSans.json\", \"Medium\", \"Normal\")
want(\"BuilderSansBold\", \"rbxasset://fonts/families/BuilderSans.json\", \"Bold\", \"Normal\")
want(\"BuilderSansExtraBold\", \"rbxasset://fonts/families/BuilderSans.json\", \"ExtraBold\", \"Normal\")
want(\"Arimo\", \"rbxasset://fonts/families/Arimo.json\", \"Regular\", \"Normal\")
want(\"ArimoBold\", \"rbxasset://fonts/families/Arimo.json\", \"Bold\", \"Normal\")
print(\"FN| wrongFamilies = \" .. tostring(bad))
print(\"FN| count = \" .. tostring(#Enum.Font:GetEnumItems()))
-- Bold is DERIVED from Weight, and the threshold is SemiBold, not Bold
local function boldOf(n) return tostring(Font.fromEnum(Enum.Font[n]).Bold) end
print(\"FN| bold = \" .. boldOf(\"Gotham\") .. \" \" .. boldOf(\"GothamMedium\")
  .. \" \" .. boldOf(\"SourceSansSemibold\") .. \" \" .. boldOf(\"GothamBold\")
  .. \" \" .. boldOf(\"GothamBlack\"))
-- writing Bold moves Weight
local f = Font.fromEnum(Enum.Font.Gotham)
f.Bold = true
print(\"FN| afterBold = \" .. tos(f))
f.Bold = false
print(\"FN| afterUnbold = \" .. tos(f))
-- tostring uses BARE enum names
print(\"FN| tostring = \" .. tos(Font.fromEnum(Enum.Font.Gotham)))
local function e(label, fn)
  local ok, r = pcall(fn)
  print(string.format(\"FN| %-18s %s\", label,
    ok and (\"OK \" .. tos(r)) or (tostring(r):gsub(\"^.-:%d+: \", \"\"))))
end
e(\"unknown\", function() return Font.fromEnum(Enum.Font.Unknown) end)
e(\"fromEnum()\", function() return Font.fromEnum() end)
e(\"fromEnum(5)\", function() return Font.fromEnum(5) end)
e(\"fromName\", function() return Font.fromName(\"Arial\") end)
e(\"fromId\", function() return Font.fromId(12187365364) end)
e(\"new()\", function() return Font.new() end)
e(\"new(5)\", function() return Font.new(5) end)
e(\"readMiss\", function() return Font.fromEnum(Enum.Font.Gotham).NoSuch end)
e(\"writeMiss\", function() Font.fromEnum(Enum.Font.Gotham).NoSuch = 1 end)
e(\"badWeight\", function() Font.fromEnum(Enum.Font.Gotham).Weight = 5 end)
e(\"eq\", function() return Font.fromEnum(Enum.Font.Gotham) == Font.fromEnum(Enum.Font.Gotham) end)
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/font.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # every one of the 52 families, weights and styles
        "FN| wrongFamilies = 0"
        "FN| count = 53"
        # *** the Bold threshold is SemiBold, not Bold ***
        "FN| bold = false false true true true"
        # writing Bold moves Weight
        "FN| afterBold = Font { Family = rbxasset://fonts/families/GothamSSm.json, Weight = Bold, Style = Normal }"
        "FN| afterUnbold = Font { Family = rbxasset://fonts/families/GothamSSm.json, Weight = Regular, Style = Normal }"
        # tostring renders the enums as BARE names
        "FN| tostring = Font { Family = rbxasset://fonts/families/GothamSSm.json, Weight = Regular, Style = Normal }"
        # Unknown has its own sentence; anything else is the generic enum error
        "FN| unknown            Enum.Font.Unknown can't be passed to Font.fromEnum"
        "FN| fromEnum()         Invalid value for enum 'Font'"
        "FN| fromEnum(5)        Invalid value for enum 'Font'"
        # the two other constructors, with their different schemes
        "FN| fromName           OK Font { Family = rbxasset://fonts/families/Arial.json, Weight = Regular, Style = Normal }"
        "FN| fromId             OK Font { Family = rbxassetid://12187365364, Weight = Regular, Style = Normal }"
        # the CONSTRUCTOR names itself, unlike the datatype's own members
        "FN| new()              missing argument #1 to 'new' (string expected)"
        # a non-string family is coerced, not refused
        "FN| new(5)             OK Font { Family = 5, Weight = Regular, Style = Normal }"
        # *** quoted on read, unquoted on write ***
        "FN| readMiss           'NoSuch' is not a valid member of Font"
        "FN| writeMiss          NoSuch is not a valid member of Font"
        "FN| badWeight          Invalid value for enum 'FontWeight'"
        "FN| eq                 OK true")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "Font no longer matches the captured client:\n  expected: ${expected}"
            "\n--- output ---\n${all}")
    endif()
endforeach()
