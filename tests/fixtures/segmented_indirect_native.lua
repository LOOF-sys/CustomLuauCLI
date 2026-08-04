local environment = getfenv()
local hiddenPrint = environment["print"]
local hiddenSelect = environment["select"]

local function countValues(...)
    return hiddenSelect("#", ...)
end

hiddenPrint("segmented indirect native marker", 42, countValues(false, nil))
