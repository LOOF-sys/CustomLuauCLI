--!nolint
-- Custom Luau CLI smoke test.
--
-- One file, three modes. Sections are gated on the globals the mode installs,
-- so the same script is a valid run for each of:
--
--   custom-luau.exe tests/fixtures/cli_smoke.luau                    -- core only
--   custom-luau.exe --roblox Workspace tests/fixtures/cli_smoke.luau -- core + DataModel
--   custom-luau.exe --executor tests/fixtures/cli_smoke.luau         -- core + DataModel + UNC
--
-- Every check runs under pcall, so one broken area reports itself instead of
-- hiding the rest of the surface. A non-zero exit means at least one failed.

local passed, failed = 0, 0
local failures = {}
local section = "?"

local function check(name, fn)
    local ok, err = pcall(fn)
    if ok then
        passed += 1
    else
        failed += 1
        local line = string.format("%s / %s: %s", section, name, tostring(err))
        table.insert(failures, line)
        print("  FAIL  " .. line)
    end
end

local function expect(actual, wanted, what)
    if actual ~= wanted then
        error(string.format("%s: expected %s, got %s", what or "value",
            tostring(wanted), tostring(actual)), 0)
    end
end

local function expectType(value, wanted, what)
    local got = typeof and typeof(value) or type(value)
    if got ~= wanted then
        error(string.format("%s: expected type %s, got %s (%s)", what or "value",
            wanted, got, tostring(value)), 0)
    end
end

local function expectNear(actual, wanted, tolerance, what)
    if type(actual) ~= "number" or math.abs(actual - wanted) > tolerance then
        error(string.format("%s: expected ~%s (+/-%s), got %s", what or "value",
            tostring(wanted), tostring(tolerance), tostring(actual)), 0)
    end
end

local function banner(name)
    section = name
    print("[" .. name .. "]")
end

-- ---------------------------------------------------------------- core Luau

banner("core")

check("arithmetic", function()
    expect(2 + 3, 5, "add")
    expect(7 // 2, 3, "floor div")
    expect(7 % 3, 1, "mod")
    expect(2 ^ 10, 1024, "pow")
    expect(-7 // 2, -4, "floor div rounds down")
end)

check("strings", function()
    expect(("abc"):upper(), "ABC", "upper")
    expect(string.format("%d-%s-%.2f", 5, "x", 1.5), "5-x-1.50", "format")
    expect(string.rep("ab", 3), "ababab", "rep")
    expect(#("a,b,c"):split(","), 3, "split length")
    expect(("hello"):sub(2, 3), "el", "sub")
    expect(string.byte("A"), 65, "byte")
end)

check("string interpolation", function()
    local who = "world"
    local n = 3
    expect(`hi {who} x{n}`, "hi world x3", "interpolated")
end)

check("tables", function()
    local t = {3, 1, 2}
    table.sort(t)
    expect(table.concat(t, ","), "1,2,3", "sort")
    expect(#t, 3, "length")
    table.insert(t, 4)
    expect(t[4], 4, "insert")
    expect(table.remove(t), 4, "remove returns value")
    local packed = table.pack(1, nil, 3)
    expect(packed.n, 3, "table.pack keeps n")
    expect(select("#", table.unpack({1, 2, 3})), 3, "unpack count")
    expect(table.find({"a", "b"}, "b"), 2, "table.find")
end)

check("metatables", function()
    local V = {}
    V.__index = V
    V.__add = function(a, b) return setmetatable({x = a.x + b.x}, V) end
    V.__tostring = function(self) return "V(" .. self.x .. ")" end
    local a = setmetatable({x = 1}, V)
    local b = setmetatable({x = 2}, V)
    expect((a + b).x, 3, "__add")
    expect(tostring(a), "V(1)", "__tostring")
end)

check("closures and upvalues", function()
    local function counter()
        local n = 0
        return function()
            n += 1
            return n
        end
    end
    local c = counter()
    c(); c()
    expect(c(), 3, "captured upvalue advances")
end)

check("varargs", function()
    local function sum(...)
        local total = 0
        for _, v in { ... } do
            total += v
        end
        return total, select("#", ...)
    end
    local total, count = sum(1, 2, 3, 4)
    expect(total, 10, "sum")
    expect(count, 4, "arg count")
end)

check("generalized iteration", function()
    local seen = 0
    for _, v in { 10, 20, 30 } do
        seen += v
    end
    expect(seen, 60, "array iteration without ipairs")
end)

check("continue statement", function()
    local kept = {}
    for i = 1, 6 do
        if i % 2 == 0 then
            continue
        end
        table.insert(kept, i)
    end
    expect(table.concat(kept, ","), "1,3,5", "odd values kept")
end)

check("coroutines", function()
    local co = coroutine.create(function(a)
        local b = coroutine.yield(a * 2)
        return a + b
    end)
    local _, first = coroutine.resume(co, 5)
    expect(first, 10, "first yield")
    local _, second = coroutine.resume(co, 1)
    expect(second, 6, "return value")
    expect(coroutine.status(co), "dead", "finished")
end)

check("pcall and error objects", function()
    local ok, err = pcall(function() error("boom", 0) end)
    expect(ok, false, "pcall reports failure")
    expect(err, "boom", "error message")
    local ok2, err2 = pcall(function() error({ code = 42 }) end)
    expect(ok2, false, "table error caught")
    expect(err2.code, 42, "table error preserved")
end)

check("math library", function()
    expect(math.floor(3.7), 3, "floor")
    expect(math.max(1, 9, 5), 9, "max")
    expect(math.clamp(15, 0, 10), 10, "clamp")
    expect(math.sign(-3), -1, "sign")
    expectNear(math.round(2.5), 3, 0.0001, "round")
end)

check("bit32", function()
    expect(bit32.band(0xF0, 0x3C), 0x30, "band")
    expect(bit32.bor(0x1, 0x2), 0x3, "bor")
    expect(bit32.lshift(1, 4), 16, "lshift")
    expect(bit32.extract(0xF0, 4, 4), 0xF, "extract")
end)

check("utf8", function()
    expect(utf8.len("h\u{00e9}llo"), 5, "len counts codepoints")
    expect(utf8.char(72, 105), "Hi", "char")
end)

check("typeof", function()
    expectType("s", "string", "string")
    expectType(1, "number", "number")
    expectType({}, "table", "table")
    expectType(print, "function", "function")
end)

check("type annotations compile", function()
    local function add(a: number, b: number): number
        return a + b
    end
    type Point = { x: number, y: number }
    local p: Point = { x = 1, y = 2 }
    expect(add(p.x, p.y), 3, "annotated function runs")
end)

check("os and time", function()
    expectType(os.time(), "number", "os.time")
    expectType(os.clock(), "number", "os.clock")
    expectType(os.date("%Y"), "string", "os.date")
end)


-- ------------------------------------------------------------- Roblox layer

if Instance ~= nil then
    banner("roblox")

    check("Instance.new and properties", function()
        local part = Instance.new("Part")
        part.Name = "SmokePart"
        part.Anchored = true
        expect(part.Name, "SmokePart", "Name")
        expect(part.Anchored, true, "Anchored")
        expect(part.ClassName, "Part", "ClassName")
    end)

    check("hierarchy", function()
        local folder = Instance.new("Folder")
        folder.Name = "SmokeFolder"
        folder.Parent = workspace
        local child = Instance.new("Part")
        child.Name = "Child"
        child.Parent = folder

        expect(folder.Parent, workspace, "Parent assignment")
        expect(folder:FindFirstChild("Child"), child, "FindFirstChild")
        expect(#folder:GetChildren(), 1, "GetChildren")
        expect(child:IsA("Part"), true, "IsA exact class")
        expect(child:IsA("Instance"), true, "IsA base class")
        expect(child:GetFullName():find("SmokeFolder") ~= nil, true, "GetFullName")

        child:Destroy()
        expect(folder:FindFirstChild("Child"), nil, "Destroy unparents")
    end)

    check("services", function()
        local players = game:GetService("Players")
        expect(players.ClassName, "Players", "Players service")
        expect(game:GetService("Players"), players, "service is a singleton")
        expectType(game:GetService("ReplicatedStorage"), "Instance", "ReplicatedStorage")
        expect(workspace.ClassName, "Workspace", "workspace global")
    end)

    check("Vector3", function()
        local a = Vector3.new(1, 2, 3)
        local b = Vector3.new(4, 5, 6)
        expect((a + b).X, 5, "add X")
        expect((b - a).Z, 3, "sub Z")
        expect((a * 2).Y, 4, "scalar multiply")
        expectNear(Vector3.new(3, 4, 0).Magnitude, 5, 0.0001, "magnitude")
        expectNear(a:Dot(b), 32, 0.0001, "dot product")
    end)

    check("CFrame", function()
        local cf = CFrame.new(1, 2, 3)
        expect(cf.Position.X, 1, "position X")
        local moved = cf * CFrame.new(0, 1, 0)
        expect(moved.Position.Y, 3, "composed translation")
    end)

    check("Color3 and UDim2", function()
        local c = Color3.fromRGB(255, 0, 128)
        expectNear(c.R, 1, 0.0001, "R channel")
        expectNear(c.G, 0, 0.0001, "G channel")
        local u = UDim2.new(0.5, 10, 0.25, 4)
        expectNear(u.X.Scale, 0.5, 0.0001, "X scale")
        expect(u.Y.Offset, 4, "Y offset")
        expect(UDim2.fromOffset(20, 30).X.Offset, 20, "fromOffset")
    end)

    check("Enum table values", function()
        expect(Enum.KeyCode.Space.Value, 32, "KeyCode.Space")
        expect(Enum.Material.Plastic.Value, 256, "Material.Plastic")
        expect(Enum.EasingStyle.Linear.Value, 0, "EasingStyle.Linear")
        expect(Enum.AccessoryType.Hat.Value, 1, "AccessoryType.Hat")
        expect(Enum.KeyCode.Space.Name, "Space", "EnumItem.Name")
    end)

    check("Enum identity and metadata", function()
        expect(Enum.Material.Plastic, Enum.Material.Plastic, "repeated index is equal")
        expect(Enum.Material.Plastic == Enum.Material.Wood, false, "distinct items differ")
        expect(tostring(Enum.KeyCode.Space):find("Space") ~= nil, true, "tostring names the item")
        local items = Enum.Material:GetEnumItems()
        expectType(items, "table", "GetEnumItems")
        if #items < 2 then
            error("GetEnumItems returned " .. #items .. " items", 0)
        end
        expect(items[1].EnumType, Enum.Material, "EnumType round trip")
    end)

    check("signals", function()
        local bindable = Instance.new("BindableEvent")
        local got = nil
        local connection = bindable.Event:Connect(function(value)
            got = value
        end)
        bindable:Fire("payload")
        expect(got, "payload", "handler received the argument")
        expectType(connection.Connected, "boolean", "Connected flag")
        connection:Disconnect()
        got = nil
        bindable:Fire("second")
        expect(got, nil, "disconnected handler is silent")
    end)

    check("task library", function()
        expectType(task.spawn, "function", "task.spawn")
        local ran = false
        task.spawn(function() ran = true end)
        expect(ran, true, "task.spawn ran the thread")
        expectType(tick(), "number", "tick")
    end)

    -- The scheduler: task.wait must really suspend, and threads must interleave
    -- the way Roblox interleaves them.
    check("task.wait suspends for real time", function()
        local before = time()
        local elapsed = task.wait(0.15)
        local observed = time() - before
        expectNear(elapsed, 0.15, 0.05, "returned elapsed")
        expectNear(observed, 0.15, 0.05, "clock actually advanced")
    end)

    check("time() is run time, not the epoch", function()
        -- tick() is the Unix epoch; time()/elapsedTime() count from startup.
        local now = time()
        if now < 0 or now > 3600 then
            error("time() returned " .. tostring(now) .. ", which is not a run time", 0)
        end
        if tick() < 1000000000 then
            error("tick() should be epoch seconds, got " .. tostring(tick()), 0)
        end
        expectNear(elapsedTime(), now, 1.0, "elapsedTime tracks time")
    end)

    check("threads interleave by deadline", function()
        local order = {}
        task.delay(0.12, function() table.insert(order, "c") end)
        task.delay(0.04, function() table.insert(order, "a") end)
        task.delay(0.08, function() table.insert(order, "b") end)
        task.wait(0.2)
        expect(table.concat(order, ""), "abc", "resumed in deadline order")
    end)

    check("task.spawn runs immediately, defer at end of cycle", function()
        local order = {}
        task.defer(function() table.insert(order, "deferred") end)
        task.spawn(function() table.insert(order, "spawned") end)
        table.insert(order, "caller")
        -- The spawned thread ran before control returned; the deferred one has
        -- not run yet at this point.
        expect(table.concat(order, ","), "spawned,caller", "spawn is synchronous, defer is not")
        task.wait(0.05)
        expect(table.concat(order, ","), "spawned,caller,deferred", "defer ran later")
    end)

    check("task.cancel stops a scheduled thread", function()
        local fired = false
        local thread = task.delay(0.05, function() fired = true end)
        expectType(thread, "thread", "task.delay returns a thread")
        task.cancel(thread)
        task.wait(0.12)
        expect(fired, false, "cancelled thread never ran")
    end)

    check("signal:Wait yields and returns fired arguments", function()
        local bindable = Instance.new("BindableEvent")
        local got = nil
        task.spawn(function()
            local a, b = bindable.Event:Wait()
            got = tostring(a) .. "/" .. tostring(b)
        end)
        expect(got, nil, "waiter is suspended before the fire")
        bindable:Fire("first", 2)
        expect(got, "first/2", "waiter resumed with the arguments")
    end)

    check("a yielding handler does not block the firer", function()
        local bindable = Instance.new("BindableEvent")
        local stage = "none"
        bindable.Event:Connect(function()
            stage = "entered"
            task.wait(0.05)
            stage = "finished"
        end)
        bindable:Fire()
        expect(stage, "entered", "Fire returned while the handler was waiting")
        task.wait(0.12)
        expect(stage, "finished", "handler resumed on its own thread")
    end)

    check("per-frame signals tick", function()
        local runService = game:GetService("RunService")
        local delta = runService.Heartbeat:Wait()
        expectType(delta, "number", "Heartbeat delta")
        if delta <= 0 then
            error("frame delta was " .. tostring(delta), 0)
        end
    end)
end

-- ----------------------------------------------------------- executor layer

if getgenv ~= nil then
    banner("executor")

    check("getfenv lists only what the script owns", function()
        local env = getfenv()
        expectType(env, "table", "getfenv()")

        local visible = {}
        for key in pairs(env) do
            visible[key] = true
        end
        expect(visible._G, true, "_G is visible")
        expect(visible.script, true, "script is visible")
        expect(visible.shared, true, "shared is visible")
        -- The host's own surface is reachable but not listed, so iterating the
        -- environment shows the script's world rather than the whole host.
        expect(visible.print, nil, "print must not be visible")
        expect(visible.game, nil, "game must not be visible")
        expect(visible.workspace, nil, "workspace must not be visible")

        expectType(env.print, "function", "print still resolves through __index")
        expectType(env.game, "Instance", "game still resolves through __index")

        -- A script's own assignment is its own, so it is visible.
        env.smokeEnvKey = 123
        local nowVisible = false
        for key in pairs(env) do
            if key == "smokeEnvKey" then nowVisible = true end
        end
        expect(nowVisible, true, "an assigned key becomes visible")
        expect(smokeEnvKey, 123, "and is reachable as a global")
    end)

    check("_G is a plain table, not the environment", function()
        expectType(_G, "table", "_G")
        -- Roblox's _G is a share point between scripts, not the globals table.
        expect(_G.print, nil, "_G must not resolve host globals")
        expect(_G.game, nil, "_G must not resolve game")

        local before = 0
        for _ in pairs(_G) do before += 1 end
        _G.smokeShared = "value"
        local after = 0
        for _ in pairs(_G) do after += 1 end
        expect(after, before + 1, "_G iterates as a normal table")
        expect(_G.smokeShared, "value", "and holds what was written")
    end)

    check("shared is its own table", function()
        expectType(shared, "table", "shared")
        expect(shared.print, nil, "shared must not resolve host globals")
        expect(shared == _G, false, "shared and _G are distinct")
        shared.smokeToken = "t"
        expect(shared.smokeToken, "t", "shared holds what was written")
    end)

    check("identity", function()
        expectType(identifyexecutor(), "string", "identifyexecutor")
        -- *** TWO RETURNS: the NAME and the VERSION separately. *** The type
        -- check above passes with either arity, so it never pinned this. The
        -- API reference described it as one string reading "Potassium 2.0",
        -- which a protector comparing against that literal would never match.
        expect(select("#", identifyexecutor()), 2, "identifyexecutor returns name AND version")
        expect((identifyexecutor()), "Potassium", "executor name")
        expect((select(2, identifyexecutor())), "2.0", "executor version")
        expect((getexecutorname()), (identifyexecutor()), "getexecutorname agrees")
        expectType(getgenv(), "table", "getgenv")
        getgenv().__smoke_marker = 7
        expect(__smoke_marker, 7, "getgenv writes reach the global scope")
    end)

    check("getnilinstances", function()
        local orphan = Instance.new("Part")
        orphan.Name = "OrphanedSmokePart"
        -- Deliberately never parented.
        local nils = getnilinstances()
        expectType(nils, "table", "getnilinstances returns a table")
        local found = false
        for _, instance in nils do
            if instance == orphan then
                found = true
                break
            end
        end
        expect(found, true, "the parentless instance is listed")
    end)

    check("setfpscap and frame delta", function()
        -- The cap takes effect from the NEXT frame, so the first Wait after
        -- changing it can still report the frame that was already in flight.
        -- This used to assert the very first delta, which only held while
        -- RenderStepped was the FIRST per-frame signal: a Wait issued mid-frame
        -- was resumed by the following frame. Roblox fires Heartbeat first
        -- (measured, RBX_42), so the same Wait is now resumed by the CURRENT
        -- frame and reports the pre-change delta once.
        --
        -- What is asserted here is the cap taking effect, which is the point of
        -- setfpscap. WHICH frame first reports it is NOT measured against
        -- Roblox -- if it ever is, tighten this back up.
        -- This is a WALL-CLOCK measurement, so a single frame cannot carry a
        -- tight tolerance: at the original +/-0.5 the band was +/-0.2% and it
        -- was observed failing at 236.0 purely because another process was
        -- busy. It would fail the same way on any CI box.
        --
        -- Widening the band does not work either, and the numbers say so: a
        -- median of nine frames still measured 209.8 against a 240 cap and 55.3
        -- against a 60 cap on a busy machine -- 12.6% and 7.8% low. Any
        -- symmetric tolerance loose enough to pass that is too loose to mean
        -- anything.
        --
        -- So assert the ACTUAL contract instead. setfpscap is a LIMITER: it
        -- bounds the rate from ABOVE. Load can only push the measured rate
        -- DOWN, never up, so "does not exceed the cap" is a one-sided invariant
        -- that is immune to how busy the machine is -- while still failing
        -- loudly if a cap is ignored, inverted, or applied to the wrong signal.
        -- The lower bound is kept deliberately coarse: it only has to separate
        -- the new cap from the previous one.
        local runService = game:GetService("RunService")
        local function measuredRate(samples)
            local rates = {}
            for _ = 1, samples do
                rates[#rates + 1] = 1 / runService.RenderStepped:Wait()
            end
            table.sort(rates)
            return rates[math.floor(#rates / 2) + 1]
        end
        setfpscap(240)
        local delta = runService.RenderStepped:Wait()
        expectType(delta, "number", "RenderStepped:Wait delta")
        local fast = measuredRate(9)
        expect(fast <= 240 * 1.05, true, "240 cap is not exceeded")
        setfpscap(60)
        runService.RenderStepped:Wait()
        local slow = measuredRate(9)
        expect(slow <= 60 * 1.05, true, "60 cap is not exceeded")
        expect(slow < fast, true, "lowering the cap lowered the rate")
    end)

    check("closure predicates", function()
        local function lua() return 1 end
        expect(islclosure(lua), true, "islclosure")
        expect(iscclosure(print), true, "iscclosure on a native function")
        local wrapped = newcclosure(lua)
        expect(iscclosure(wrapped), true, "newcclosure yields a C closure")
        expect(wrapped(), 1, "wrapped closure still runs")
        expect(isexecutorclosure(lua), true, "isexecutorclosure on our own function")
    end)

    check("clonefunction", function()
        local function original() return "same" end
        local copy = clonefunction(original)
        expect(copy(), "same", "clone behaves identically")
    end)

    check("hookfunction", function()
        local function target() return "before" end
        local old = hookfunction(target, function() return "after" end)
        expect(target(), "after", "hook took effect")
        expect(old(), "before", "original remains callable")
    end)

    check("debug introspection", function()
        local function sample(a, b)
            local localValue = 99
            expect(debug.getstack(1, 1) ~= nil, true, "getstack sees a live slot")
            return a + b + localValue - 99
        end
        expect(sample(1, 2), 3, "sample runs")
        local info = debug.getinfo(sample)
        expectType(info, "table", "debug.getinfo")
        expect(info.numparams, 2, "declared parameter count")
    end)

    check("debug.getlocal", function()
        local function target()
            local alpha = 11
            local beta = "two"
            local name, value = debug.getlocal(1, 1)
            expect(name, "alpha", "first local name")
            expect(value, 11, "first local value")
            local secondName, secondValue = debug.getlocal(1, 2)
            expect(secondName, "beta", "second local name")
            expect(secondValue, "two", "second local value")
            return alpha, beta
        end
        target()
    end)

    check("debug.getlocals returns the values themselves", function()
        local function target()
            local one = 1
            local two = "second"
            local locals = debug.getlocals(1)
            expectType(locals, "table", "getlocals")
            expect(locals.n, 2, "n reports the count")
            -- Positional, like every other plural getter, so a frame's locals
            -- can drive a call without being unpicked first.
            expect(locals[1], 1, "first value")
            expect(locals[2], "second", "second value")
            -- And reachable by name without counting slots.
            expect(locals.one, 1, "by name")
            expect(locals.two, "second", "by name")
            return one, two
        end
        target()
    end)

    check("getlocals survives a nil local", function()
        local function target()
            local present = "a"
            local absent = nil
            local after = "b"
            local locals = debug.getlocals(1)
            -- A nil in the middle leaves a hole `#` cannot see past, which is
            -- why the count is reported rather than inferred.
            expect(locals.n, 3, "n counts past the nil")
            expect(locals[1], "a", "before the hole")
            expect(locals[3], "b", "after the hole")
            return present, absent, after
        end
        target()
    end)

    check("level arguments also accept a function", function()
        -- Every debug call that takes a level accepts the function running at
        -- that level instead, resolved to its innermost live frame.
        local function target()
            local alpha = 11
            local beta = "two"

            -- Both in one statement: a local declared between the two calls
            -- would be in scope for the second and not the first.
            local byLevel, byFunction = debug.getlocals(1), debug.getlocals(target)
            expect(byFunction.n, byLevel.n, "getlocals(function) frame count")
            expect(byFunction[1], 11, "getlocals(function) first value")
            expect(byFunction[2], "two", "getlocals(function) second value")
            expect(byFunction.alpha, 11, "getlocals(function) by name")

            local name, value = debug.getlocal(target, 1)
            expect(name, "alpha", "getlocal(function) name")
            expect(value, 11, "getlocal(function) value")

            expectType(debug.getstack(target), "table", "getstack(function)")
            expect(#debug.getstack(target), #debug.getstack(1), "getstack frame agrees")

            debug.setstack(target, 1, 77)
            expect(alpha, 77, "setstack(function) wrote the frame")
            return beta
        end
        target()
    end)

    check("a function that has returned reports its declared locals", function()
        -- The common case: the function is not on the stack any more, so its
        -- values are gone, but the names it declares are still in its prototype.
        local function finished()
            local hi = "123"
            return hi
        end
        finished()

        -- No frame means no values, so the table is empty rather than full of
        -- nils; the declared names stay readable one at a time.
        local declared = debug.getlocals(finished)
        expectType(declared, "table", "getlocals on a returned function")
        expect(declared.n, 0, "no values without a frame")

        local name, value = debug.getlocal(finished, 1)
        expect(name, "hi", "getlocal name on a returned function")
        expect(value, nil, "getlocal value on a returned function")
        expect(debug.getlocal(finished, 99), nil, "out-of-range declared local")
    end)

    check("debug.setlocal", function()
        local function target()
            local alpha = 1
            local beta = "before"

            -- By level, from inside the frame being written.
            expect(debug.setlocal(1, 1, 99), "alpha", "setlocal returns the name")
            expect(alpha, 99, "setlocal wrote by level")

            -- By function reference, same frame.
            expect(debug.setlocal(target, 2, "after"), "beta", "setlocal by function")
            expect(beta, "after", "setlocal wrote by function")

            -- No such local: nil, not an error.
            expect(debug.setlocal(1, 99, 0), nil, "out-of-range index returns nil")
            return alpha, beta
        end
        target()
    end)

    check("debug.setlocal on a function that has returned", function()
        local function finished()
            local ghost = "gone"
            return ghost
        end
        finished()
        -- Readable by name, but there is no frame to write into.
        expect(debug.getlocal(finished, 1), "ghost", "name is still readable")
        expect(debug.setlocal(finished, 1, "x"), nil, "nothing to write into")
    end)

    check("getlocals by function reference", function()
        local function running()
            local alpha = 7
            -- One statement: a local declared between the two calls would be in
            -- scope for the second and not the first, and the counts would
            -- differ for that reason rather than a real one.
            local byFunction, byLevel = debug.getlocals(running), debug.getlocals(1)
            expect(byFunction.n, byLevel.n, "both forms agree on the count")
            expect(byFunction[1], 7, "value by function reference")
            expect(byFunction.alpha, 7, "name by function reference")
            return alpha
        end
        running()
    end)

    check("address identity is NOT in the guest environment", function()
        -- Object identity moved to xdebug.getaddress, which exists only when a
        -- debugger is attached. Roblox has no debug.addressof, no
        -- debug.getaddress and no global getaddress, so each of the three was a
        -- surface a script could fingerprint this host by. Asserting their
        -- ABSENCE is the point of this check now.
        expect(rawget(debug, "addressof"), nil, "debug.addressof is gone")
        expect(rawget(debug, "getaddress"), nil, "debug.getaddress is gone")
        expect(getaddress, nil, "global getaddress is gone")
    end)

    check("debug.getregistry", function()
        expectType(debug.getregistry(), "table", "registry table")
    end)

    check("debug.gethook and sethook", function()
        local hook, mask, count = debug.gethook()
        expect(hook, nil, "no hook by default")
        expect(mask, "", "empty mask by default")
        expect(count, 0, "zero count by default")

        local fired = 0
        local function myHook() fired += 1 end
        debug.sethook(myHook, "l")
        local installed, installedMask = debug.gethook()
        expect(installed, myHook, "gethook returns the installed function")
        expect(installedMask, "l", "gethook returns the mask")

        -- The hook engages at the next entry into the interpreter, so the work
        -- being traced has to cross a call boundary.
        pcall(function()
            for index = 1, 50 do
                local _ = index * 2
            end
        end)
        debug.sethook()
        expect(debug.gethook(), nil, "hook cleared")
        if fired == 0 then
            error("line hook never fired across a pcall boundary", 0)
        end
    end)

    check("debug.setproto is gated behind --unsafe", function()
        local function parent()
            local function child() return "original" end
            return child()
        end
        expectType(debug.setproto, "function", "setproto is present")
        expect(parent(), "original", "baseline")

        local replaced = function() return "replaced" end
        local ok, err = pcall(function() debug.setproto(parent, 1, replaced) end)

        if ok then
            -- Running with --unsafe: the swap must work and be reversible.
            expect(parent(), "replaced", "prototype was replaced")
            expectType(debug.getproto(parent, 1), "function", "getproto still reads it")
        else
            expect(tostring(err):find("unsafe") ~= nil, true,
                "refusal should name --unsafe, got: " .. tostring(err))
            expect(parent(), "original", "refused swap changed nothing")
        end
    end)

    check("base64 round trip", function()
        local encoded = crypt.base64encode("smoke test")
        expectType(encoded, "string", "encoded value")
        expect(crypt.base64decode(encoded), "smoke test", "decoded value")
        expect(base64_decode(base64_encode("abc")), "abc", "alias round trip")
    end)

    check("hashing and bytes", function()
        local hash = crypt.hash("smoke", "sha256")
        expectType(hash, "string", "hash string")
        expect(hash, crypt.hash("smoke", "sha256"), "hash is deterministic")
        expect(hash == crypt.hash("smoke2", "sha256"), false, "different input differs")
        expectType(crypt.generatebytes(8), "string", "generatebytes")
    end)

    check("lz4 round trip", function()
        local raw = string.rep("compress me ", 32)
        local packed = lz4compress(raw)
        expectType(packed, "string", "compressed value")
        expect(lz4decompress(packed, #raw), raw, "decompressed value")
    end)

    check("virtual filesystem", function()
        local path = "smoke_test_file.txt"
        if isfile(path) then
            delfile(path)
        end
        writefile(path, "line one")
        expect(isfile(path), true, "isfile after write")
        expect(readfile(path), "line one", "readfile")
        appendfile(path, "|line two")
        expect(readfile(path), "line one|line two", "appendfile")
        expectType(listfiles("."), "table", "listfiles")
        delfile(path)
        expect(isfile(path), false, "delfile removed it")

        makefolder("smoke_folder")
        expect(isfolder("smoke_folder"), true, "makefolder")
        delfolder("smoke_folder")
        expect(isfolder("smoke_folder"), false, "delfolder")
    end)

    check("metatable access", function()
        local t = setmetatable({}, { __index = function() return "meta" end })
        local mt = getrawmetatable(t)
        expectType(mt, "table", "getrawmetatable")
        expect(t.anything, "meta", "__index still fires")
        setreadonly(mt, true)
        expect(isreadonly(mt), true, "isreadonly after setreadonly")
        setreadonly(mt, false)
        expect(isreadonly(mt), false, "writable again")
    end)

    check("instance references", function()
        local part = Instance.new("Part")
        part.Parent = workspace
        local reference = cloneref(part)
        expect(compareinstances(part, reference), true, "cloneref compares equal")
        expectType(getinstances(), "table", "getinstances")
    end)

    check("script access", function()
        -- getscriptbytecode/dumpstring/getscripthash were removed: they were the
        -- only environment functions whose errors carried no file:line: prefix,
        -- which made them distinguishable from every other function present.
        expect(getscriptbytecode, nil, "getscriptbytecode is absent")
        expect(dumpstring, nil, "dumpstring is absent")
        expect(getscripthash, nil, "getscripthash is absent")
        expect(checkcaller(), true, "checkcaller inside our own thread")
    end)

    check("setfpscap paces the frame signals", function()
        local runService = game:GetService("RunService")
        setfpscap(120)
        runService.RenderStepped:Wait()
        local total = 0
        for _ = 1, 10 do
            total += runService.RenderStepped:Wait()
        end
        -- Upper bound only. This is wall-clock: load can push the measured rate
        -- arbitrarily far BELOW a cap and never above it, so a two-sided band
        -- fails on a busy machine while proving nothing extra. Observed at 34
        -- against a 120 cap purely from a concurrent build.
        expect(1 / (total / 10) <= 120 * 1.05, true, "frame rate does not exceed the cap")
        setfpscap(60)
    end)

    check("loadstring", function()
        local chunk = loadstring("return 6 * 7")
        expectType(chunk, "function", "compiled chunk")
        expect(chunk(), 42, "chunk result")
        local bad = loadstring("this is not luau")
        expect(bad, nil, "syntax error returns nil")
    end)
end

-- ------------------------------------------- Roblox libraries and services

if Instance ~= nil then
    banner("libraries")

    check("buffer", function()
        local b = buffer.create(8)
        buffer.writeu32(b, 0, 0x12345678)
        expect(buffer.readu32(b, 0), 0x12345678, "u32 round trip")
        expect(buffer.len(b), 8, "len")
        expect(buffer.tostring(buffer.fromstring("hi")), "hi", "string round trip")
        buffer.writef64(b, 0, 1.5)
        expect(buffer.readf64(b, 0), 1.5, "f64 round trip")
    end)

    check("vector", function()
        local v = vector.create(3, 4, 0)
        expectNear(vector.magnitude(v), 5, 0.0001, "magnitude")
        expectNear(vector.dot(vector.create(1, 2, 3), vector.create(4, 5, 6)), 32, 0.0001, "dot")
        -- Roblox's `vector` library yields real Vector3 values, so typeof
        -- reports "Vector3" rather than Luau's native "vector".
        expectType(vector.normalize(v), "Vector3", "normalize")
    end)

    check("table extensions", function()
        local t = table.create(3, 7)
        expect(#t, 3, "table.create length")
        expect(t[1], 7, "table.create fill")
        local clone = table.clone({a = 1})
        expect(clone.a, 1, "table.clone")
        table.freeze(clone)
        expect(table.isfrozen(clone), true, "table.freeze")
    end)

    check("utf8 with Roblox additions", function()
        expect(utf8.len("h\u{00e9}llo"), 5, "len")
        expectType(utf8.nfcnormalize, "function", "nfcnormalize present")
        expectType(utf8.nfdnormalize, "function", "nfdnormalize present")
        expect(utf8.nfcnormalize("abc"), "abc", "nfcnormalize passes text through")
    end)

    banner("services")

    check("HttpService encoding helpers", function()
        local http = game:GetService("HttpService")
        local encoded = http:JSONEncode({a = 1})
        expectType(encoded, "string", "JSONEncode")
        expect(http:JSONDecode(encoded).a, 1, "JSONDecode")
        expect(http:UrlEncode("a b"), "a%20b", "UrlEncode")
        expectType(http:GenerateGUID(false), "string", "GenerateGUID")
    end)

    check("HttpService request methods exist", function()
        local http = game:GetService("HttpService")
        -- Offline these answer from the emulator; with --online they go out to
        -- the network as "Roblox/WinInet".
        expectType(http:GetAsync("https://example.com"), "string", "GetAsync")
        local response = http:RequestAsync({Url = "https://example.com", Method = "GET"})
        expectType(response, "table", "RequestAsync")
        expectType(response.StatusCode, "number", "StatusCode")
        expectType(response.Success, "boolean", "Success")
        expectType(response.Headers, "table", "Headers")
    end)

    check("game:HttpGet", function()
        expectType(game:HttpGet("https://example.com"), "string", "HttpGet")
        expectType(game:HttpGetAsync("https://example.com"), "string", "HttpGetAsync")
    end)

    check("EncodingService base64", function()
        local service = game:GetService("EncodingService")
        expect(service.ClassName, "EncodingService", "ClassName")
        local encoded = service:Base64Encode(buffer.fromstring("hello world"))
        expectType(encoded, "buffer", "Base64Encode returns a buffer")
        expect(buffer.tostring(encoded), "aGVsbG8gd29ybGQ=", "encoded value")
        expect(buffer.tostring(service:Base64Decode(encoded)), "hello world", "decoded value")
    end)

    check("EncodingService hashes are real digests", function()
        local service = game:GetService("EncodingService")
        -- Published digests of "abc".
        expect(service:ComputeStringHash("abc", Enum.HashAlgorithm.Sha256),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256")
        expect(service:ComputeStringHash("abc", Enum.HashAlgorithm.Sha1),
            "a9993e364706816aba3e25717850c26c9cd0d89d", "sha1")
        expect(service:ComputeStringHash("abc", Enum.HashAlgorithm.Md5),
            "900150983cd24fb0d6963f7d28e17f72", "md5")
        expectType(service:ComputeBufferHash(buffer.fromstring("abc"), Enum.HashAlgorithm.Sha256),
            "buffer", "ComputeBufferHash returns a buffer")
    end)

    check("EncodingService compression round trip", function()
        local service = game:GetService("EncodingService")
        local original = string.rep("data", 40)
        local packed = service:CompressBuffer(
            buffer.fromstring(original), Enum.CompressionAlgorithm.Zstd, 3)
        expectType(packed, "buffer", "CompressBuffer")
        expect(service:GetDecompressedBufferSize(packed, Enum.CompressionAlgorithm.Zstd),
            #original, "GetDecompressedBufferSize")
        expect(buffer.tostring(service:DecompressBuffer(packed, Enum.CompressionAlgorithm.Zstd)),
            original, "DecompressBuffer")
    end)
end

-- ------------------------------------------------------------------ summary

print("")
print(string.format("passed %d, failed %d", passed, failed))

if failed > 0 then
    print("failures:")
    for _, line in failures do
        print("  " .. line)
    end
    error(string.format("%d smoke check(s) failed", failed), 0)
end

print("custom-luau-smoke-ok")
