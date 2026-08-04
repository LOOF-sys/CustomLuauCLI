local function outer(left, right)
    local function inner(value)
        if value > 3 then
            print("closure-structure", left + right + value)
        end
    end

    return inner
end

local function neverCalled(unused)
    print("unselected-closure-body", unused)
end

local callback = outer(2, 4)
callback(5)

local function tableWorker(value)
    print("closure-table", value * 2)
end

local callbacks = {tableWorker}
callbacks[1](7)

local nativeCallbacks = {math.abs}
print("closure-native", nativeCallbacks[1](-8))

local wrapped = coroutine.wrap(function(value)
    print("closure-wrapped", value)
end)
wrapped(9)

local function sharedWorker(value)
    print("closure-shared", value)
end

local function loopOwner(value)
    local selected = sharedWorker
    for index = 1, 2 do
        if index == 2 then
            selected(value + index)
        end
    end
end

loopOwner(10)
sharedWorker(20)

local function scopedWorker(value)
    do
        local adjusted = value + 1
        print("closure-scoped", adjusted)
    end
end

scopedWorker(30)
