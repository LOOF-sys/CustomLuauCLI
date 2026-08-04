-- Event-driven task scheduler

local _VERSION_TAG = "scheduler-v0.1"
local MAX_TASKS = 50
local DEBUG = true
local PI_APPROX = 3.14159

-- Nested config table
local config = {
    tick_rate = 0.05,
    priorities = { "critical", "high", "normal", "low" },
    thresholds = {
        cpu_warn = 0.75,
        cpu_halt = 0.95,
        memory_cap = 1024 * 1024,
    },
    flags = { verbose = true, dry_run = false },
}

-- Closure-based ID generator
local makeIdGenerator = function(prefix)
    local counter = 0
    return function()
        counter = counter + 1
        return prefix .. "-" .. string.rep("0", 4 - #tostring(counter)) .. tostring(counter)
    end
end

local nextTaskId = makeIdGenerator("TASK")
local nextEventId = makeIdGenerator("EVT")

-- Queue implemented as a ring buffer
local function createQueue(capacity)
    local buf = {}
    local head, tail, size = 1, 1, 0

    local q = {}

    function q.push(item)
        if size >= capacity then
            return nil, "queue full"
        end
        buf[tail] = item
        tail = (tail % capacity) + 1
        size = size + 1
        return true
    end

    function q.pop()
        if size == 0 then
            return nil, "queue empty"
        end
        local item = buf[head]
        buf[head] = nil
        head = (head % capacity) + 1
        size = size - 1
        return item
    end

    function q.peek()
        if size == 0 then return nil end
        return buf[head]
    end

    function q.count()
        return size
    end

    function q.isEmpty()
        return size == 0
    end

    return q
end

-- Vararg logging
local function log(level, fmt, ...)
    if not DEBUG and level == "DEBUG" then return end
    local timestamp = os.clock()
    local msg = string.format(fmt, ...)
    print(string.format("[%08.3f] [%-8s] %s", timestamp, level, msg))
end

-- Coroutine-based worker
local function workerRoutine(name, steps)
    return coroutine.create(function()
        for i, step in ipairs(steps) do
            log("DEBUG", "Worker '%s' executing step %d/%d: %s", name, i, #steps, step.label)
            local result = step.fn()
            coroutine.yield({ step = i, label = step.label, result = result })
        end
        return { done = true, worker = name }
    end)
end

-- Table manipulation: deep copy
local function deepCopy(orig, seen)
    seen = seen or {}
    if type(orig) ~= "table" then return orig end
    if seen[orig] then return seen[orig] end
    local copy = {}
    seen[orig] = copy
    for k, v in pairs(orig) do
        copy[deepCopy(k, seen)] = deepCopy(v, seen)
    end
    return setmetatable(copy, getmetatable(orig))
end

-- Multi-return + unpacking
local function parseCommand(raw)
    local parts = {}
    for token in string.gmatch(raw, "%S+") do
        parts[#parts + 1] = token
    end
    local cmd = table.remove(parts, 1)
    return cmd, parts, #parts
end

-- Numeric processing with mixed types
local function computeStats(data)
    local n = #data
    if n == 0 then return nil end

    local sum = 0
    local min_val, max_val = math.huge, -math.huge

    for i = 1, n do
        local v = tonumber(data[i])
        if v then
            sum = sum + v
            if v < min_val then min_val = v end
            if v > max_val then max_val = v end
        end
    end

    local mean = sum / n
    local variance = 0
    for i = 1, n do
        local v = tonumber(data[i]) or 0
        variance = variance + (v - mean) ^ 2
    end
    variance = variance / n

    return {
        count = n,
        sum = sum,
        mean = mean,
        variance = variance,
        stddev = math.sqrt(variance),
        min = min_val,
        max = max_val,
        range = max_val - min_val,
    }
end

-- String building with table.concat
local function formatTable(tbl, indent)
    indent = indent or 0
    local pad = string.rep("  ", indent)
    local lines = {}
    for k, v in pairs(tbl) do
        if type(v) == "table" then
            lines[#lines + 1] = pad .. tostring(k) .. ":"
            lines[#lines + 1] = formatTable(v, indent + 1)
        else
            lines[#lines + 1] = pad .. tostring(k) .. " = " .. tostring(v)
        end
    end
    return table.concat(lines, "\n")
end

-- Boolean/nil handling
local function coalesce(...)
    local args = { ... }
    for i = 1, select("#", ...) do
        if args[i] ~= nil then
            return args[i]
        end
    end
    return nil
end

-- Pattern matching on strings
local function extractEmails(text)
    local emails = {}
    for addr in string.gmatch(text, "[%w%.%-_]+@[%w%.%-]+%.%a+") do
        emails[#emails + 1] = string.lower(addr)
    end
    return emails
end

-- pcall / error handling
local function safeDivide(a, b)
    local ok, result = pcall(function()
        if b == 0 then error("division by zero", 2) end
        return a / b
    end)
    if ok then
        return result, nil
    else
        return nil, result
    end
end

-----------
-- Main  --
-----------

log("INFO", "Starting %s", _VERSION_TAG)
log("INFO", "Max tasks: %d | Tick rate: %.3f", MAX_TASKS, config.tick_rate)

-- Queue demo
local taskQueue = createQueue(8)
for i = 1, 6 do
    local id = nextTaskId()
    local ok, err = taskQueue.push({ id = id, priority = config.priorities[(i % 4) + 1] })
    if ok then
        log("INFO", "Queued %s", id)
    else
        log("WARN", "Failed to queue: %s", err)
    end
end

log("INFO", "Queue depth: %d", taskQueue.count())

-- Coroutine demo
local steps = {
    { label = "init",    fn = function() return math.random(1, 100) end },
    { label = "process", fn = function() return os.clock() end },
    { label = "cleanup", fn = function() return true end },
}

local worker = workerRoutine("alpha", steps)
while coroutine.status(worker) ~= "dead" do
    local alive, payload = coroutine.resume(worker)
    if alive and payload and payload.step then
        log("INFO", "Worker yielded step %d (%s): %s", payload.step, payload.label, tostring(payload.result))
    elseif alive and payload and payload.done then
        log("INFO", "Worker '%s' completed", payload.worker)
    end
end

-- Stats demo
local readings = { 12, 15, 9, 22, 18, 31, 7, 14, 26, 20 }
local stats = computeStats(readings)
log("INFO", "Stats computed:\n%s", formatTable(stats))

-- Multi-return demo
local cmd, args, argc = parseCommand("deploy --env production --force")
log("INFO", "Command: '%s' with %d args", cmd, argc)

-- Deep copy demo
local original = deepCopy(config)
original.flags.verbose = false
log("INFO", "Original verbose: %s | Copy verbose: %s",
    tostring(original.flags.verbose), tostring(config.flags.verbose))

-- Error handling demo
local val, err = safeDivide(100, 0)
log("INFO", "Safe divide result: %s, error: %s", tostring(val), tostring(err))

-- Email extraction demo
local blob = "Contact us at admin@example.com or support@test.org for help"
local found = extractEmails(blob)
log("INFO", "Found %d email(s): %s", #found, table.concat(found, ", "))

-- Coalesce demo
local setting = coalesce(nil, nil, false, "default")
log("INFO", "Coalesced value: %s (type: %s)", tostring(setting), type(setting))

-- Threshold check using nested config
local fakeCpu = math.random() * 0.4 + 0.6
if fakeCpu >= config.thresholds.cpu_halt then
    log("CRITICAL", "CPU at %.1f%% — halting!", fakeCpu * 100)
elseif fakeCpu >= config.thresholds.cpu_warn then
    log("WARN", "CPU at %.1f%% — throttling", fakeCpu * 100)
else
    log("INFO", "CPU at %.1f%% — nominal", fakeCpu * 100)
end

log("INFO", "Scheduler finished. PI ≈ %f", PI_APPROX)