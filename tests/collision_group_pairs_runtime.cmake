# A collision-group PAIR KEY must actually separate its two halves.
#
# PhysicsService stores per-pair collidability under a key built by joining the
# two group names, sorted so the pair is order-independent. The join was
#
#     return a + "<NUL>" + b;      -- a RAW NUL byte in the string literal
#
# and `std::string + const char*` measures the pointer with strlen, which is 0
# for a literal that begins with NUL. So nothing was appended and the key was
# simply a + b:
#
#     pairKey("ab", "c") == pairKey("a", "bc") == "abc"
#
# Setting one pair's collidability therefore silently changed the other's.
# Measured before the fix: CollisionGroupSetCollidable("ab","c",false) also
# reported ("a","bc") as non-collidable.
#
# The raw NUL had a second effect that is why this survived so long: it made
# every text tool treat RobloxEnvironment.cpp as BINARY -- grep printed
# "Binary file matches" instead of the matching lines -- so the join was
# invisible to ordinary source search.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/cgroups.lua"
"local PS = game:GetService(\"PhysicsService\")
for _, n in ipairs({\"ab\", \"c\", \"a\", \"bc\", \"x\"}) do PS:RegisterCollisionGroup(n) end
PS:CollisionGroupSetCollidable(\"ab\", \"c\", false)
print(\"SET-PAIR \" .. tostring(PS:CollisionGroupsAreCollidable(\"ab\", \"c\")))
print(\"OTHER-PAIR \" .. tostring(PS:CollisionGroupsAreCollidable(\"a\", \"bc\")))
print(\"ORDER-SWAPPED \" .. tostring(PS:CollisionGroupsAreCollidable(\"c\", \"ab\")))
print(\"UNRELATED \" .. tostring(PS:CollisionGroupsAreCollidable(\"ab\", \"x\")))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/cgroups.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        # the pair that was actually set
        "SET-PAIR false"
        # *** THE REGRESSION. *** ("a","bc") joins to the same "abc" as
        # ("ab","c") when the separator is dropped, so this read false.
        "OTHER-PAIR true"
        # the key is still order-independent, which the sort provides
        "ORDER-SWAPPED false"
        # and an unrelated pair is untouched
        "UNRELATED true")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "collision-group pair keys are colliding again -- the separator is "
            "not being appended.\n  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
