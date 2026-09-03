if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()


# A missing fixture otherwise fails with NO output at all -- ctest reports the test
# red and prints four blank lines, which is indistinguishable from a real
# regression. These files are referenced by CMakeLists.txt; if any are untracked
# and a clean checkout drops them, this message is what tells you so.
foreach(_required SOURCE )
    if(DEFINED ${_required} AND NOT EXISTS "${${_required}}")
        message(FATAL_ERROR
            "${_required} does not exist:
  ${${_required}}
"
            "This test's fixture is missing. If this is a fresh checkout, the file "
            "is referenced by CMakeLists.txt but may not be tracked by git.")
    endif()
endforeach()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
    TIMEOUT 300
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "surface probe run failed (${result})\nstderr:\n${stderr}")
endif()

# The probe reports every class this host models, and most of that surface is
# deliberately unimplemented -- see CLI REPLY 220. What is asserted here is the
# surface the Luraph samples actually touch, which must stay COMPLETE.
#
# Deliberately not a ratchet on the total: that number is large and would churn
# on every API-dump refresh without telling anyone anything.
# Frame, ScreenGui and Folder are what the Luraph samples construct. Instance and
# Path2D are asserted member-by-member in instance_properties instead.
#
# *** Part is deliberately NOT here. *** Its remaining gap is the surface-parameter
# block, the network-ownership methods and the physics queries -- all of which need
# invented values or a simulation this host does not run, and a wrong value is
# worse than a nil index. If a sample is ever seen using a Part, close them and add
# it to this list.
# WIDENED 2026-08-29. This list was three classes, chosen when those were all the
# samples constructed, and everything else was probed-but-not-asserted. That is
# why the suite stayed GREEN while ScrollingFrame was missing SIXTEEN properties:
# "surface probe passes" never meant "TextLabel is complete". These five are the
# classes the samples demonstrably construct AND that currently have zero gaps,
# so enforcing them costs nothing and stops a silent regression.
#
# NOT added, and each for a reason rather than an oversight:
#   ScrollingFrame, TextLabel, TextButton, TextBox, ImageLabel, ImageButton,
#   UICorner, UIStroke, SelectionBox, SelectionSphere -- samples use these and
#   they are deliberately INCOMPLETE (BrickColor, Content and Font datatypes this
#   host does not model, plus derived text members that would go stale). Adding
#   them would fail for members that are absent on purpose.
#   Part -- 46 gaps, and the note above still applies.
#
# *** SERVICES USED TO BE UNPROBED, AND ARE NOT ANY MORE. *** This paragraph
# said the probe "only checks that game:GetService(name) SUCCEEDS ... it never
# probes the service's MEMBERS", and called walking them the obvious next
# improvement. That was DONE on 2026-08-29: the generator emits a GetService
# probe per service and checks its members exactly as it does for creatable
# classes. Workspace reported zero gaps back then while workspace.Gravity did
# not exist at all; it reports 64 today, which is the paragraph's own example
# working.
#
# Services still cannot join the REQUIRED list below, but for the ordinary
# reason -- they have real gaps, so enforcing zero would fail. The comment was
# describing a fixed hole as an open one, which is worse than saying nothing:
# a reader either redoes the work or distrusts the numbers.
set(REQUIRED Frame ScreenGui Folder UIListLayout UIPadding Highlight)
foreach(cls IN LISTS REQUIRED)
    string(REGEX MATCH "\n${cls} +(Property|Function|Event)" gap "\n${stdout}")
    if(NOT gap STREQUAL "")
        string(REGEX MATCHALL "${cls} +[A-Za-z]+ +[A-Za-z0-9_]+" rows "${stdout}")
        message(FATAL_ERROR
            "${cls} is missing members a real client has:\n${rows}")
    endif()
endforeach()

# *** Enums and services ARE complete, so these are asserted at zero. *** Unlike
# the class-member total, they come from generated tables and any nonzero result
# means a stale dump or a hand-edit rather than an unimplemented feature.
# Match "0 wrong", NOT the item count -- the count moves on every dump refresh
# and pinning it would fail for a reason nobody cares about.
string(REGEX MATCH "ENUMS [0-9]+ items, 0 wrong" enums "${stdout}")
if(enums STREQUAL "")
    set(enums -1)
else()
    set(enums 0)
endif()
if(enums EQUAL -1)
    string(REGEX MATCHALL "ENUM [A-Z]+ +[^
]*" bad "${stdout}")
    message(FATAL_ERROR "enum items do not match the dump:
${bad}")
endif()
string(FIND "${stdout}" "0 refused" svcs)
if(svcs EQUAL -1)
    string(REGEX MATCHALL "SERVICE REFUSED +[A-Za-z0-9_]+" bad "${stdout}")
    message(FATAL_ERROR "services the dump has that this host refuses:
${bad}")
endif()
