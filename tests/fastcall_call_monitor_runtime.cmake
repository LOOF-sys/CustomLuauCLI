# A FASTCALL that BAILS must be reported once, not twice.
#
# Luau lowers builtin calls to LOP_FASTCALL followed by the ordinary
# GETIMPORT+CALL. FASTCALL is a GUARDED fast path: on success it runs the
# builtin inline and jumps over the pair, but when the guard fails it falls
# through and that CALL executes for real. The Roblox environments clear
# safeenv, so under --debugger nearly every builtin call takes the BAIL path.
#
# connect("monitor", cb, "calls") used to fire at the FASTCALL itself, before
# the VM had shown which way it went. Every bailed builtin was therefore
# reported TWICE -- once with builtin=true and no callee or args, then again
# from the real CALL. Measured on this exact probe: math.floor, bit32.band,
# bit32.bxor, math.max, string.byte, math.abs, type, tonumber and tostring all
# came back 2 for a single call, while os.clock and print (not fastcall
# builtins) correctly came back 1. That skew is silent and it is exactly the
# kind of number an audit reads as evidence.
#
# The fix records the FASTCALL and settles it on the next instruction, the way
# VmCapture's env log already settled its own. BOTH outcomes are live here, so
# this is not a test that would pass if the branch were simply deleted:
# tonumber on line 1 still runs INLINE (the env is still safeenv that early)
# and is reported through the success path, while everything after it bails and
# is reported through the CALL path. Each must count exactly 1.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

# The tally is dumped when the guest calls print("__TALLY__"). Counting happens
# before that call is reported, so every earlier call is already in. `print` is
# not a fastcall builtin, so it arrives with args and the sentinel is visible.
file(WRITE "${WORK_DIR}/setup.luau"
"local seen = {}
xdebug.connect(\"monitor\", function(context)
    local p = context.calleepath or context.calleename or \"?\"
    if p == \"print\" and context.args and context.args[1] == \"__TALLY__\" then
        local keys = {}
        for k in pairs(seen) do keys[#keys + 1] = k end
        table.sort(keys)
        for _, k in ipairs(keys) do print(\"FC| \" .. k .. \" = \" .. seen[k]) end
        return
    end
    seen[p] = (seen[p] or 0) + 1
end, \"calls\")
")

# *** THE ARGUMENTS MUST BE OPAQUE TO THE CONSTANT FOLDER. *** At -O2 Luau folds
# math.floor(1.5) at COMPILE time, so a probe written with literal arguments
# measures nothing at all and reports a comfortable zero for every builtin. The
# tonumber() seed is what keeps every value below unknown until runtime.
file(WRITE "${WORK_DIR}/guest.lua"
"local n = tonumber(\"1.5\")
local s = tostring(n) .. \"abc\"
local a = math.floor(n)
local b = bit32.band(a, 1)
local c = bit32.bxor(a, 1)
local d = math.max(n, 2)
local e = string.byte(s)
local f = type(n)
local g = math.abs(-n)
print(\"__TALLY__\")
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor --debugger "${WORK_DIR}/setup.luau" "${WORK_DIR}/guest.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()

set(all "${out}${err}")

# A floor: without it, a run that died before the sentinel would satisfy the
# loop below vacuously -- every expectation absent is every expectation unmet
# only because something is there to compare against.
string(REGEX MATCHALL "FC\| " rows "${all}")
list(LENGTH rows row_count)
if(row_count LESS 9)
    message(FATAL_ERROR
        "only ${row_count} tally rows came back, expected at least 9 -- the "
        "sentinel never fired and the assertions below prove nothing:\n${all}")
endif()

foreach(expected
        # every one of these is called exactly ONCE by the guest
        "FC| tonumber = 1"      # taken inline: the success path
        "FC| tostring = 1"
        "FC| math.floor = 1"    # all of these bail: the CALL path
        "FC| bit32.band = 1"
        "FC| bit32.bxor = 1"
        "FC| math.max = 1"
        "FC| string.byte = 1"
        "FC| math.abs = 1"
        "FC| type = 1")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "a builtin call is no longer reported exactly once to "
            "connect(\"monitor\", cb, \"calls\"):\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
