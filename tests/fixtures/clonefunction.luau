-- clonefunction, for BOTH C and Lua functions.
--
-- The C half used to be `lua_pushvalue` -- it handed back the SAME object, so
-- `clonefunction(print) == print` was true. Three consequences, all fixed here:
--
--   * it failed the distinctness property executors are tested on
--     (`clone ~= original`);
--   * there was NO hook isolation for C functions, because there was only ever
--     one object -- hooking the "clone" hooked the original;
--   * the identity itself was a one-line tell.
--
-- The clone shares the underlying lua_CFunction pointer ON PURPOSE. That is
-- what makes it behave like the original, and it is also what keeps a cloned
-- call attributable in the environment log, which names an unrecognised C
-- closure by falling back to that pointer. A clone with its own `c.f` would
-- start logging as "?" instead of "print", so the sharing is load-bearing in
-- two directions at once.

local failures = 0
local function check(label, got, want)
    if got ~= want then
        failures += 1
        print(string.format("FAIL %s: got %s want %s", label, tostring(got), tostring(want)))
    else
        print(string.format("ok   %s = %s", label, tostring(got)))
    end
end

local function luaFn(a) return a * 2 end

-- ------------------------------------------------------------ distinctness --
check("C clone is a new object", clonefunction(print) ~= print, true)
check("Lua clone is a new object", clonefunction(luaFn) ~= luaFn, true)
check("C clone is a function", type(clonefunction(print)), "function")

-- --------------------------------------------------------------- behaviour --
check("cloned string.rep agrees", clonefunction(string.rep)("q", 3), "qqq")
check("cloned tostring agrees", clonefunction(tostring)(42), "42")
check("cloned Lua fn agrees", clonefunction(luaFn)(21), luaFn(21))
-- a C function taking multiple arguments, to be sure arguments are not lost
check("cloned table.concat agrees",
    clonefunction(table.concat)({"a", "b"}, "+"), "a+b")

-- --------------------------------------------------------- hook isolation --
-- The property that did not exist for C functions before.
do
    local clone = clonefunction(string.upper)
    hookfunction(clone, function() return "HOOKED" end)
    check("hooked C clone is hooked", clone("abc"), "HOOKED")
    check("C original is untouched", string.upper("abc"), "ABC")
end
-- ... and the same for a Lua function, in BOTH directions
do
    local function orig(a) return "ORIG:" .. tostring(a) end
    local clone = clonefunction(orig)
    hookfunction(clone, function(a) return "HOOKED:" .. tostring(a) end)
    check("hooked Lua clone is hooked", clone(1), "HOOKED:1")
    check("Lua original is untouched", orig(1), "ORIG:1")
end
do
    local function orig2(a) return "O2:" .. tostring(a) end
    local clone2 = clonefunction(orig2)
    hookfunction(orig2, function(a) return "H2:" .. tostring(a) end)
    check("hooked original is hooked", orig2(1), "H2:1")
    check("clone does not follow original", clone2(1), "O2:1")
end

-- ------------------------------------------------------------ error path ---
do
    local ok = pcall(function() return clonefunction(42) end)
    check("clonefunction refuses a non-function", ok, false)
end

if failures == 0 then
    print("CLONEFUNCTION OK")
else
    print(string.format("CLONEFUNCTION FAILED (%d)", failures))
end
