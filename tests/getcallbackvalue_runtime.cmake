# getcallbackvalue exists to read a member that CANNOT be read normally.
#
# A callback member raises on read -- "OnInvoke is a callback member of
# BindableFunction; you can only set the callback value, get is not available"
# -- which is correct for a script and is exactly what this function is for
# getting around. It was implemented as a plain field read of instance[property],
# so the one case it exists for was the one case it could not answer: it raised
# for a bound callback and returned a value only for ordinary properties, where
# it is redundant with a normal read. docs/EXECUTOR_API.md said so in as many
# words ("there is no callback registry here"); there is one now.
#
# The lookup has to answer TWO things, because nil alone is ambiguous: a
# callback member with nothing bound and a member that is not a callback at all
# both have no value, and only the first may answer nil. The second must fall
# back to the field read, or ordinary properties stop working. The unbound row
# below is what caught this -- the first version fell through and raised.
#
# The helper is published in the REGISTRY, not as a global: the guest must not
# be able to see it. The last-but-one row is that check.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/gcv.lua"
"local out = {}
local function say(s) out[#out + 1] = \"GC| \" .. s end
local bf = Instance.new(\"BindableFunction\")
local f = function(a) return a * 2 end
bf.OnInvoke = f
local got = getcallbackvalue(bf, \"OnInvoke\")
say(\"bound type = \" .. type(got))
say(\"bound identity = \" .. tostring(got == f))
say(\"bound calls = \" .. tostring(got(21)))
say(\"unbound = \" .. tostring(getcallbackvalue(Instance.new(\"BindableFunction\"), \"OnInvoke\")))
say(\"normal property = \" .. tostring(getcallbackvalue(bf, \"Name\")))
local rf = Instance.new(\"RemoteFunction\")
rf.OnServerInvoke = f
say(\"OnServerInvoke = \" .. tostring(getcallbackvalue(rf, \"OnServerInvoke\") == f))
local m = game:GetService(\"MarketplaceService\")
m.ProcessReceipt = f
say(\"ProcessReceipt = \" .. tostring(getcallbackvalue(m, \"ProcessReceipt\") == f))
local b2 = Instance.new(\"BindableFunction\")
b2.OnInvoke = 5
say(\"non-function = \" .. tostring(getcallbackvalue(b2, \"OnInvoke\")))
say(\"guest cannot see helper = \" .. tostring(rawget(getfenv(0), \"customluau.callbacklookup\")))
local ok = pcall(function() return bf.OnInvoke end)
say(\"plain read still raises = \" .. tostring(ok))
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/gcv.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):
${out}${err}")
endif()

set(all "${out}${err}")

string(REGEX MATCHALL "GC\| " rows "${all}")
list(LENGTH rows row_count)
if(NOT row_count EQUAL 10)
    message(FATAL_ERROR
        "expected exactly 10 probe rows, got ${row_count} -- the script died "
        "early and the assertions below prove nothing:
${all}")
endif()

foreach(expected
        # the case the old implementation could not answer at all
        "GC| bound type = function"
        "GC| bound identity = true"
        "GC| bound calls = 42"
        # a callback member with nothing bound answers nil, it does NOT raise
        "GC| unbound = nil"
        # ordinary properties keep working, which is why the fallback stays
        "GC| normal property = BindableFunction"
        # every callback member, not just BindableFunction's
        "GC| OnServerInvoke = true"
        "GC| ProcessReceipt = true"
        # whatever was assigned comes back, function or not
        "GC| non-function = 5"
        # published in the registry, so a script cannot reach it
        "GC| guest cannot see helper = nil"
        # and the normal read is UNCHANGED: still raises
        "GC| plain read still raises = false")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "getcallbackvalue no longer answers the callback registry:
"
            "  expected: ${expected}
--- output ---
${all}")
    endif()
endforeach()
