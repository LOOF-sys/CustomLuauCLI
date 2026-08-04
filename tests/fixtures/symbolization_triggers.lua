local stringSlots = {}
stringSlots[1] = "concat-left"
stringSlots[2] = "concat-right"

local left = stringSlots[1]
local right = stringSlots[2]
local joined = left .. right

local numberSlots = {}
numberSlots[1] = 37

local number = numberSlots[1]
local total = number + 5
local rounded = math.floor(number + 0.75)

local creationMarker = "variable-creation-marker"
local creationCopy = creationMarker

print(joined, total, rounded, creationCopy)
