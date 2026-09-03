# How a client answers a BAD ENUM ARGUMENT is a property of the DATATYPE.
#
# docs/ROBLOX_EMULATION.md has recorded that for a while, and three of its five
# claims already matched this host. Two did not, and both were host bugs -- the
# doc was right. Captured from a real Roblox client on 2026-08-30 through the
# Studio harness (probes ERRWORD1/2/3/4), then implemented:
#
#   TweenInfo REFUSES, with its own sentence naming the ARGUMENT ORDINAL:
#       TweenInfo.new(1,'Quad')          second argument expects Enum.EasingStyle input
#       TweenInfo.new(1,Quad,'Bogus')    third argument expects Enum.EasingDirection input
#     ...but a NUMBER is coerced BY VALUE, truncating toward zero, and only an
#     out-of-range number is refused. An OMITTED argument takes the default; an
#     EXPLICIT nil does not -- it is refused. The host used lua_isnoneornil and
#     so treated those two alike.
#
#   PathWaypoint IGNORES a non-EnumItem entirely and keeps the default Walk:
#       PathWaypoint.new(v,"Jump")   -> Walk    (NOT Jump -- silent discard, not coercion)
#       PathWaypoint.new(v,"Bogus")  -> Walk
#       PathWaypoint.new(v,1)        -> Walk
#     The "Jump" row is the one worth pinning: it is what distinguishes DISCARD
#     from coercion-by-name, and a probe that only tried "Walk" cannot tell them
#     apart because "Walk" is also the default.
#
# Both wordings are exactly the kind of string a sample fingerprints on, and
# neither was pinned by any test before this one.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/enumargs.lua"
"local function err(f)
  local ok, e = pcall(f)
  if ok then return \"(NO ERROR)\" end
  return (tostring(e):gsub(\"^.*:%d+: \", \"\"))
end
local function ti(...)
  local a = table.pack(...)
  local ok, t = pcall(function() return TweenInfo.new(table.unpack(a, 1, a.n)) end)
  if not ok then return \"RAISED: \" .. (tostring(t):gsub(\"^.*:%d+: \", \"\")) end
  return tostring(t.EasingStyle) .. \" / \" .. tostring(t.EasingDirection)
end
local function pw(v)
  local ok, w = pcall(function() return PathWaypoint.new(Vector3.new(), v) end)
  if not ok then return \"RAISED: \" .. tostring(w) end
  return tostring(w.Action)
end
print(\"TW-STR2 \" .. err(function() return TweenInfo.new(1, \"Quad\") end))
print(\"TW-STR3 \" .. err(function() return TweenInfo.new(1, Enum.EasingStyle.Quad, \"Bogus\") end))
print(\"TW-OMIT \" .. ti(1))
print(\"TW-NIL2 \" .. ti(1, nil))
print(\"TW-NIL3 \" .. ti(1, Enum.EasingStyle.Quad, nil))
print(\"TW-N0 \" .. ti(1, 0))
print(\"TW-N3 \" .. ti(1, 3))
print(\"TW-TRUNC \" .. ti(1, 2.9))
print(\"TW-HIGH \" .. ti(1, 11))
print(\"TW-NEG \" .. ti(1, -1))
print(\"PW-JUMPSTR \" .. pw(\"Jump\"))
print(\"PW-BOGUS \" .. pw(\"Bogus\"))
print(\"PW-NUM \" .. pw(1))
print(\"PW-ENUM \" .. pw(Enum.PathWaypointAction.Jump))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/enumargs.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # TweenInfo's bespoke sentence, by ordinal -- NOT the generic Luau
        # "invalid argument #2 to 'new'" form this host used to raise
        "TW-STR2 TweenInfo.new second argument expects Enum.EasingStyle input"
        "TW-STR3 TweenInfo.new third argument expects Enum.EasingDirection input"
        # omitted takes the default; an EXPLICIT nil is refused, and they differ
        "TW-OMIT Enum.EasingStyle.Quad / Enum.EasingDirection.Out"
        "TW-NIL2 RAISED: TweenInfo.new second argument expects Enum.EasingStyle input"
        "TW-NIL3 RAISED: TweenInfo.new third argument expects Enum.EasingDirection input"
        # a number coerces by VALUE, truncating toward zero (2.9 -> Back, not Quad)
        "TW-N0 Enum.EasingStyle.Linear / Enum.EasingDirection.Out"
        "TW-N3 Enum.EasingStyle.Quad / Enum.EasingDirection.Out"
        "TW-TRUNC Enum.EasingStyle.Back / Enum.EasingDirection.Out"
        # out of range is refused with the same sentence
        "TW-HIGH RAISED: TweenInfo.new second argument expects Enum.EasingStyle input"
        "TW-NEG RAISED: TweenInfo.new second argument expects Enum.EasingStyle input"
        # PathWaypoint DISCARDS a non-EnumItem; "Jump" must NOT become Jump
        "PW-JUMPSTR Enum.PathWaypointAction.Walk"
        "PW-BOGUS Enum.PathWaypointAction.Walk"
        "PW-NUM Enum.PathWaypointAction.Walk"
        # ...but a real EnumItem still passes through
        "PW-ENUM Enum.PathWaypointAction.Jump")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "enum-argument fidelity regressed against captured client behaviour:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
