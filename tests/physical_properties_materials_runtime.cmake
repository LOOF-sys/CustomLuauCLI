# PhysicalProperties.new(Enum.Material.X) must answer THAT MATERIAL's properties.
#
# It used to answer PLASTIC's numbers for EVERY material. The source said so
# outright -- "the Enum.Material overload uses Roblox's defaults for plastic; the
# per-material table is not modelled here" -- so this was a DOCUMENTED gap rather
# than a hidden one, and it survived anyway because no test ever asked for a
# second material. A known limitation with no test is indistinguishable from a
# bug: both are just wrong answers.
#
# All 45 materials captured from a real Roblox client 2026-08-30 (Studio
# harness, probe MATPROPS1) by walking Enum.Material:GetEnumItems(). Ice against
# Plastic shows how far off a single answer was:
#
#     Plastic   density 0.7    friction 0.3   frictionWeight 1
#     Ice       density 0.919  friction 0.02  frictionWeight 3
#
# The values print at %.9g, which is the float32 a client stores -- a double
# would render differently, so this pins the narrowing as well as the table.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/materials.lua"
"local function n(v) return string.format(\"%.9g\", v) end
for _, m in ipairs(Enum.Material:GetEnumItems()) do
  local ok, p = pcall(function() return PhysicalProperties.new(m) end)
  if ok then
    print(\"MP \" .. m.Name
      .. \" \" .. n(p.Density) .. \" \" .. n(p.Friction)
      .. \" \" .. n(p.Elasticity) .. \" \" .. n(p.FrictionWeight)
      .. \" \" .. n(p.ElasticityWeight))
  end
end
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/materials.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        "MP Plastic 0.699999988 0.300000012 0.5 1 1"
        "MP SmoothPlastic 0.699999988 0.200000003 0.5 1 1"
        "MP Neon 0.699999988 0.300000012 0.200000003 1 1"
        "MP Wood 0.349999994 0.479999989 0.200000003 1 1"
        "MP WoodPlanks 0.349999994 0.479999989 0.200000003 1 1"
        "MP Marble 2.56299996 0.200000003 0.170000002 1 1"
        "MP Basalt 2.69099998 0.699999988 0.150000006 0.300000012 1"
        "MP Slate 2.69099998 0.400000006 0.200000003 1 1"
        "MP CrackedLava 2.69099998 0.649999976 0.150000006 1 1"
        "MP Concrete 2.40300012 0.699999988 0.200000003 0.300000012 1"
        "MP Limestone 2.69099998 0.5 0.150000006 1 1"
        "MP Granite 2.69099998 0.400000006 0.200000003 1 1"
        "MP Pavement 2.69099998 0.5 0.170000002 0.300000012 1"
        "MP Brick 1.92200005 0.800000012 0.150000006 0.300000012 1"
        "MP Pebble 2.40300012 0.400000006 0.170000002 1 1.5"
        "MP Cobblestone 2.69099998 0.5 0.170000002 1 1"
        "MP Rock 2.69099998 0.5 0.170000002 1 1"
        "MP Sandstone 2.69099998 0.5 0.150000006 5 1"
        "MP CorrodedMetal 7.8499999 0.699999988 0.200000003 1 1"
        "MP DiamondPlate 7.8499999 0.349999994 0.25 1 1"
        "MP Foil 2.70000005 0.400000006 0.25 1 1"
        "MP Metal 7.8499999 0.400000006 0.25 1 1"
        "MP Grass 0.899999976 0.400000006 0.100000001 1 1.5"
        "MP LeafyGrass 0.899999976 0.400000006 0.100000001 2 2"
        "MP Sand 1.602 0.5 0.0500000007 5 2.5"
        "MP Fabric 0.699999988 0.349999994 0.0500000007 1 1"
        "MP Snow 0.899999976 0.300000012 0.0299999993 3 4"
        "MP Mud 0.899999976 0.300000012 0.0700000003 3 4"
        "MP Ground 0.899999976 0.449999988 0.100000001 1 1"
        "MP Asphalt 2.3599999 0.800000012 0.200000003 0.300000012 1"
        "MP Salt 2.16499996 0.5 0.0500000007 1 1"
        "MP Ice 0.91900003 0.0199999996 0.150000006 3 1"
        "MP Glacier 0.91900003 0.0500000007 0.150000006 2 1"
        "MP Glass 2.40300012 0.25 0.200000003 1 1"
        "MP ForceField 2.40300012 0.25 0.200000003 1 1"
        "MP Air 0.00999999978 0.00999999978 0.00999999978 1 1"
        "MP Water 1 0.00499999989 0.00999999978 1 1"
        "MP Cardboard 0.699999988 0.5 0.0500000007 1 2"
        "MP Carpet 1.10000002 0.400000006 0.25 1 2"
        "MP CeramicTiles 2.4000001 0.50999999 0.200000003 1 1"
        "MP ClayRoofTiles 2 0.50999999 0.200000003 1 1"
        "MP RoofShingles 2.3599999 0.800000012 0.200000003 0.300000012 1"
        "MP Leather 0.860000014 0.349999994 0.25 1 1"
        "MP Plaster 0.75 0.600000024 0.200000003 0.300000012 1"
        "MP Rubber 1.29999995 1.5 0.949999988 3 2")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "PhysicalProperties no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()

# ---------------------------------------------------------------------------
# The SIXTH field, and the clamping -- both settled 2026-08-30 (ACOUSTIC1/2).
#
# The source used to say: "The sixth is 1 and this host has no member for it ...
# One capture of the field name would settle it." It is AcousticAbsorption, it
# is readable, and it FOLLOWS THE MATERIAL -- so emitting the constant 1 was
# wrong for every material overload, not just cosmetically incomplete.
#
# The client also CLAMPS, and this host did not clamp at all:
#     density has a FLOOR of 0.0001, not 0
#     friction has a floor of 0
#     elasticity and acoustic absorption are held to [0, 1]
#     the two WEIGHTS are not clamped -- 4 and 5 pass through
file(WRITE "${WORK_DIR}/acoustic.lua"
"local function s(label, ...)
  local ok, p = pcall(PhysicalProperties.new, ...)
  print(label .. ' = ' .. (ok and tostring(p) or 'RAISED'))
end
s('CLAMP-HIGH', 1, 2, 3, 4, 5, 6)
s('CLAMP-LOW', 1, 2, -1, 4, 5, -1)
s('CLAMP-DENSITY', -1, -2, -3)
s('CLAMP-THREE', 1, 2, 3)
print('MEMBER = ' .. tostring(PhysicalProperties.new(1,2,3).AcousticAbsorption))
print('ICE = ' .. tostring(PhysicalProperties.new(Enum.Material.Ice)))
print('RUBBER = ' .. tostring(PhysicalProperties.new(Enum.Material.Rubber)))
")
execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/acoustic.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE a_out ERROR_VARIABLE a_err RESULT_VARIABLE a_res)
if(NOT a_res EQUAL 0)
    message(FATAL_ERROR "acoustic run failed (${a_res}):\n${a_out}${a_err}")
endif()
set(a_all "${a_out}${a_err}")
foreach(expected
        # elasticity 3 -> 1 and acoustic 6 -> 1; the weights 4 and 5 survive
        "CLAMP-HIGH = 1, 2, 1, 4, 5, 1"
        # ...and -1 -> 0 for both
        "CLAMP-LOW = 1, 2, 0, 4, 5, 0"
        # density floors at 0.0001, NOT at 0
        "CLAMP-DENSITY = 9.99999975e-05, 0, 0, 1, 1, 1"
        "CLAMP-THREE = 1, 2, 1, 1, 1, 1"
        # the member the source asked to have named
        "MEMBER = 1"
        # and the sixth value follows the MATERIAL rather than being constant 1
        "ICE = 0.91900003, 0.0199999996, 0.150000006, 3, 1, 0.200000003"
        "RUBBER = 1.29999995, 1.5, 0.949999988, 3, 2, 0.5")
    string(FIND "${a_all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "PhysicalProperties clamping / AcousticAbsorption no longer matches "
            "the captured client:\n  expected: ${expected}\n--- output ---\n${a_all}")
    endif()
endforeach()

# *** THE VALID ARITIES ARE 1, 3, 5 AND 6, AND THEY ARE NOT CONTIGUOUS. ***
# Captured 2026-08-30 (probes PPARITY2 and PHYSPROP1). This host accepted every
# count from 0 up, so PhysicalProperties.new(1.5, 0.4) quietly built an object a
# client refuses outright -- and the four-argument call, which sits BETWEEN two
# valid arities, is exactly the shape a plausible guess produces.
#
# Two one-argument calls do different things, and the TYPE decides, not the
# count: a MATERIAL gives that material's properties, while a lone NUMBER gives
# an all-zero object that prints the word "default" -- it does NOT set density.
#
# The usage message is multi-line. The rows below flatten whitespace runs to
# " | ", which pins the wording and the arity set but not the layout, so the
# last two rows count the newlines and tabs against PHYSPROP1's raw capture:
# five newlines (one after the colon, one ending each of the four lines) and
# twenty tabs (five per line). A trailing COLON on a captured message is a
# truncation smell -- an earlier capture kept only the first line and this
# host's source claimed the omission was deliberate client behaviour.
file(WRITE "${WORK_DIR}/arity.lua"
"local function shot(label, ...)
  local n = select(\"#\", ...)
  local a = table.pack(...)
  local ok, p = pcall(function() return PhysicalProperties.new(table.unpack(a,1,n)) end)
  if not ok then
    print(\"PA| \" .. label .. \" = RAISED \" .. (tostring(p):gsub(\"^.*:%d+: \",\"\"):gsub(\"[\\t\\n]+\",\" | \")))
  else
    print(\"PA| \" .. label .. \" = [\" .. tostring(p) .. \"]  Density=\" .. tostring(p.Density))
  end
end
shot(\"0 args\")
shot(\"1 number\", 1.5)
shot(\"2 numbers\", 1.5, 0.4)
shot(\"3 numbers\", 1.5, 0.4, 0.6)
shot(\"4 numbers\", 1.5, 0.4, 0.6, 2)
shot(\"5 numbers\", 1.5, 0.4, 0.6, 2, 3)
shot(\"6 numbers\", 1.5, 0.4, 0.6, 2, 3, 0.5)
shot(\"7 numbers\", 1.5, 0.4, 0.6, 2, 3, 0.5, 9)
shot(\"material\", Enum.Material.Ice)
shot(\"material + extra\", Enum.Material.Ice, 5)
-- the raw shape, which the flattened rows above cannot show
local _, raw = pcall(function() return PhysicalProperties.new() end)
raw = tostring(raw):gsub(\"^.*:%d+: \", \"\")
print(\"PA| newlines = \" .. select(2, raw:gsub(\"\\n\", \"\\n\")))
print(\"PA| tabs = \" .. select(2, raw:gsub(\"\\t\", \"\\t\")))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/arity.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE ar_out ERROR_VARIABLE ar_err RESULT_VARIABLE ar_res)
if(NOT ar_res EQUAL 0)
    message(FATAL_ERROR "arity run failed (${ar_res}):
${ar_out}${ar_err}")
endif()
set(ar_all "${ar_out}${ar_err}")

foreach(expected
        # the full message, verbatim, for the count that used to be special-cased
        "PA| 0 args = RAISED Invalid number of arguments: 0. Four ways to call PhysicalProperties.new: | 1. new(material: Material)  -- returns default properties for the given material | 2. new(density: number, friction: number, elasticity: number) | 3. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number) | 4. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number, acousticAbsorption: number) | "
        # ...and the same message for the other three invalid counts
        "PA| 2 numbers = RAISED Invalid number of arguments: 2. Four ways to call PhysicalProperties.new: | 1. new(material: Material)  -- returns default properties for the given material | 2. new(density: number, friction: number, elasticity: number) | 3. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number) | 4. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number, acousticAbsorption: number) | "
        "PA| 4 numbers = RAISED Invalid number of arguments: 4. Four ways to call PhysicalProperties.new: | 1. new(material: Material)  -- returns default properties for the given material | 2. new(density: number, friction: number, elasticity: number) | 3. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number) | 4. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number, acousticAbsorption: number) | "
        "PA| 7 numbers = RAISED Invalid number of arguments: 7. Four ways to call PhysicalProperties.new: | 1. new(material: Material)  -- returns default properties for the given material | 2. new(density: number, friction: number, elasticity: number) | 3. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number) | 4. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number, acousticAbsorption: number) | "
        # a lone NUMBER is the all-zero "default" object -- density is NOT 1.5
        "PA| 1 number = [default]  Density=0"
        # the three valid numeric arities, with the omitted weights defaulting to 1
        "PA| 3 numbers = [1.5, 0.400000006, 0.600000024, 1, 1, 1]  Density=1.5"
        "PA| 5 numbers = [1.5, 0.400000006, 0.600000024, 2, 3, 1]  Density=1.5"
        "PA| 6 numbers = [1.5, 0.400000006, 0.600000024, 2, 3, 0.5]  Density=1.5"
        # a lone MATERIAL is the other one-argument call
        "PA| material = [0.91900003, 0.0199999996, 0.150000006, 3, 1, 0.200000003]  Density=0.9190000295639038"
        # ...and a material with anything after it is a two-argument call
        "PA| material + extra = RAISED Invalid number of arguments: 2. Four ways to call PhysicalProperties.new: | 1. new(material: Material)  -- returns default properties for the given material | 2. new(density: number, friction: number, elasticity: number) | 3. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number) | 4. new(density: number, friction: number, elasticity: number, frictionWeight: number, elasticityWeight: number, acousticAbsorption: number) | "
        # the raw layout, which the flattened rows above cannot show
        "PA| newlines = 5"
        "PA| tabs = 20")
    string(FIND "${ar_all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "PhysicalProperties.new arity no longer matches the captured client:
"
            "  expected: ${expected}
--- output ---
${ar_all}")
    endif()
endforeach()
