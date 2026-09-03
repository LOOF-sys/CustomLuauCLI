# *** A WRITE THROUGH getgenv()/getrenv() MUST ACTUALLY TAKE EFFECT. ***
#
# Luau resolves a global like `print` ONCE, at load time, into a constant slot
# (lvmload.cpp: `if (L->gt->safeenv)`), and LOP_GETIMPORT then serves that
# constant for the life of the chunk (lvmexecute.cpp: `if (!ttisnil(kv) &&
# cl->env->safeenv)`). Nothing in Luau clears safeenv on an ordinary table
# write, so patching a global through these tables used to change the
# environment while every already-compiled call site kept calling the original:
#
#     getrenv().print = f
#     print("x")        --> the ORIGINAL print, silently
#     getfenv().print   --> f     (the write HAD landed)
#
# That is the worst failure mode this host has: the write succeeds, reads back
# correctly, and does not take effect. There is nothing for a script to detect
# and nothing to report. getgenv/getrenv now clear safeenv when they hand out
# the table, exactly as Luau's own luaB_getfenv/luaB_setfenv do.
#
# THE FIRST ASSERTION IS THE ONE THAT DISCRIMINATES. Before the fix the same
# binary printed "hello" unpatched, isfolder answered false and hookfunction
# survived deletion; after it, all three behave. Case 4 is the negative half --
# INJECTING a new name always worked, and must not be traded away for case 1.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/globalpatch.lua"
"local rp = print
local bad = 0
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    rp(string.format(\"GP| WRONG %-28s got [%s] want [%s]\",
      label, tostring(got), tostring(expected)))
  end
end

-- 1. REPLACING an existing global through getrenv() must reach a call site
--    that was ALREADY COMPILED. This is the case the import cache broke.
local seen = nil
getrenv().print = function(...) seen = select(1, ...) end
print(\"hello\")
want(\"renv patch reaches print\", seen, \"hello\")
getrenv().print = rp

-- 2. ...and through getgenv(), on an executor-half global.
local realis = isfolder
getgenv().isfolder = function() return \"NEW\" end
want(\"genv patch reaches isfolder\", isfolder(\"x\"), \"NEW\")
getgenv().isfolder = realis

-- 3. DELETING an existing global must take effect too.
local realhook = hookfunction
getgenv().hookfunction = nil
want(\"genv delete removes global\", type(hookfunction), \"nil\")
getgenv().hookfunction = realhook
want(\"genv restore puts it back\", type(hookfunction), \"function\")

-- 4. THE NEGATIVE HALF. Injecting a NEW name already worked before the fix;
--    assert it still does, so a future change cannot trade one for the other.
getgenv().zzNewFlag = 42
want(\"genv injects a new name\", zzNewFlag, 42)
getgenv().zzNewFlag = nil
want(\"genv removes what it added\", zzNewFlag, nil)

-- 5. The write must be VISIBLE as well as effective: a script that patches
--    and then reads back has to see one value, not two.
local marker = function() end
getrenv().tick = marker
want(\"identity: global == mirror\", tick == getrenv().tick, true)
want(\"identity: global == marker\", rawequal(tick, marker), true)

rp(\"GP| wrong = \" .. tostring(bad))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/globalpatch.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

if(NOT all MATCHES "GP\\| wrong = 0")
    message(FATAL_ERROR
        "a write through getgenv()/getrenv() no longer takes effect:\n${all}")
endif()
