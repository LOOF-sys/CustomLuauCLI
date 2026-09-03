# *** A NON-STRING MEMBER KEY MUST NOT NAME __index OR __newindex. ***
#
# Indexing a datatype or an Instance with a table, a boolean or a number used to
# answer Luau's own argument error:
#
#     invalid argument #2 to '__index' (string expected, got table)
#
# A real client says the same thing WITHOUT the "to '__index'" -- it checks the
# key itself instead of leaving it to luaL_checkstring. The trailing metamethod
# name is a Luau artifact: it comes from the debug name of the running C
# function, and it advertises that member lookup is a Lua metamethod at all,
# where a client's datatypes are userdata bound in C++. It appeared on 18 types,
# and on writes this host printed a literal "?" for the key it could not
# convert ("? cannot be assigned to").
#
# Captured 2026-08-30 (Studio harness, probe RAWIDX1), 74 rows, all matched.
#
# A NUMBER key splits the types in two, and the split is EXACTLY the quoted /
# bare split of the missing-member message -- 15 of 15 datatypes:
#
#     bare   Vector3 Vector2 CFrame Color3 UDim2 Ray Region3
#            refuse it: "invalid argument #2 (string expected, got number)"
#     quoted UDim Rect NumberRange TweenInfo PhysicalProperties
#            NumberSequence ColorSequence BrickColor
#            coerce it:  "'1' is not a valid member of UDim"
#
# so the implementation reuses the quoted list rather than keeping a second one
# that could drift. Instance, Enum and EnumItem coerce as well but with their
# own message shapes and NO quotes, so they are named explicitly.
#
# Three of these were BEHAVIOURAL, not wording: Region3, PhysicalProperties and
# BrickColor answered nil for a numeric key where a client raises. A number key
# fell past every `lua_type(state, 2) == LUA_TSTRING` branch in the record
# reader and reached the nil at the end, so the key check now runs FIRST.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/memberkey.lua"
"local function clean(e) return (tostring(e):gsub(\"^.-:%d+: \",\"\")) end
local function shot(name, value)
  for _, k in ipairs({{\"table\", {}}, {\"boolean\", true}, {\"number\", 1}}) do
    local ok, r = pcall(function() return value[k[2]] end)
    print(string.format(\"RX| %-20s read[%-7s] = %s\", name, k[1],
      ok and (\"OK -> \" .. tostring(r)) or clean(r)))
  end
  local okw, w = pcall(function() value[{}] = 1 end)
  print(string.format(\"RX| %-20s write[table ] = %s\", name, okw and \"ACCEPTED\" or clean(w)))
end
shot(\"Vector3\", Vector3.new(1,2,3))
shot(\"CFrame\", CFrame.new())
shot(\"Ray\", Ray.new(Vector3.new(), Vector3.new(1,1,1)))
shot(\"Region3\", Region3.new(Vector3.new(), Vector3.new(1,1,1)))
shot(\"UDim\", UDim.new(1,2))
shot(\"TweenInfo\", TweenInfo.new(1))
shot(\"PhysicalProperties\", PhysicalProperties.new(1,1,1))
shot(\"BrickColor\", BrickColor.new(1))
shot(\"Instance\", Instance.new(\"Part\"))
shot(\"EnumItem\", Enum.Material.Ice)
shot(\"Enum\", Enum.Material)
local plain = {}
print(\"RX| control = \" .. tostring(plain[{}]))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/memberkey.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

# *** the class-level guard: no metamethod name may reach a guest message ***
if(all MATCHES "__index" OR all MATCHES "__newindex")
    message(FATAL_ERROR
        "a metamethod name leaked into a guest-visible message:\n${all}")
endif()

foreach(expected
        # the metamethod name must not appear
        "RX| Vector3              read[table  ] = invalid argument #2 (string expected, got table)"
        "RX| Vector3              read[boolean] = invalid argument #2 (string expected, got boolean)"
        # the BARE family REFUSES a number key rather than looking it up
        "RX| Vector3              read[number ] = invalid argument #2 (string expected, got number)"
        "RX| CFrame               read[number ] = invalid argument #2 (string expected, got number)"
        "RX| Ray                  read[number ] = invalid argument #2 (string expected, got number)"
        # Region3 ANSWERED nil here -- behavioural, not wording
        "RX| Region3              read[number ] = invalid argument #2 (string expected, got number)"
        # the QUOTED family COERCES it and reports the miss
        "RX| UDim                 read[number ] = '1' is not a valid member of UDim"
        "RX| TweenInfo            read[number ] = '1' is not a valid member of TweenInfo"
        # these two also answered nil before
        "RX| PhysicalProperties   read[number ] = '1' is not a valid member of PhysicalProperties"
        "RX| BrickColor           read[number ] = '1' is not a valid member of BrickColor"
        # Instance, EnumItem and Enum coerce too, with their OWN shapes and NO quotes
        "RX| Instance             read[number ] = 1 is not a valid member of Part \"Part\""
        "RX| EnumItem             read[number ] = 1 is not a valid member of \"Enum.Material.Ice\""
        "RX| Enum                 read[number ] = 1 is not a valid member of \"Enum.Material\""
        # WRITES answer the same bare error; this host printed a literal "?"
        "RX| Vector3              write[table ] = invalid argument #2 (string expected, got table)"
        "RX| UDim                 write[table ] = invalid argument #2 (string expected, got table)"
        "RX| PhysicalProperties   write[table ] = invalid argument #2 (string expected, got table)"
        "RX| Instance             write[table ] = invalid argument #2 (string expected, got table)"
        "RX| Enum                 write[table ] = invalid argument #2 (string expected, got table)"
        # a plain Lua table is untouched: no metamethod, so nil
        "RX| control = nil")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "member-key handling no longer matches the captured client:"
            "\n  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
