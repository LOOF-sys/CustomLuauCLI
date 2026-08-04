local slots = {}

slots[1] = math.floor(3.9)

local value = slots[1]
local plusOne = value + 1
local plusTwo = value + 2
local secondRead = slots[1]

slots[1] = math.ceil(4.1)

local resetRead = slots[1]
local resetCopy = resetRead

print(plusOne, plusTwo, secondRead, resetCopy)
