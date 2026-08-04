local output = print
local library = { resume = coroutine.resume }
local worker = coroutine.create(function()
    coroutine.yield()
end)

local firstWidth = select("#", library.resume(worker))
local secondWidth = select("#", library.resume(worker))
output("native-call-widths", firstWidth, secondWidth)
assert(firstWidth == 1 and secondWidth == 1)
