-- Every level-taking function -- introspection, error, assert -- called one and two levels
-- deep. hook_forward_runtime.cmake runs this plain and then with each of them
-- under a concealed hook that forwards `orig(...)`; the output must not move.
marker = 123

local function inner()
	return getfenv(2).marker, getfenv(1).marker
end
print("getfenv", getfenv().marker, getfenv(1).marker, inner())

local function setter()
	local e = setmetatable({ marker = 456 }, { __index = getfenv(1) })
	setfenv(2, e)
end
local function victim()
	setter()
	return marker
end
print("setfenv", victim(), marker)

local function who()
	return debug.info(1, "n"), debug.info(2, "n"), (debug.info(1, "l"))
end
local function caller()
	return who()
end
print("debug.info", caller())

local function getinfo()
	local here, above = debug.getinfo(1, "n"), debug.getinfo(2, "n")
	return here and here.name, above and above.name
end
local function getinfoCaller()
	return getinfo()
end
print("debug.getinfo", getinfoCaller())

local function trace()
	return debug.traceback("one"), debug.traceback("two", 2)
end
local function traceCaller()
	return trace()
end
print("debug.traceback", traceCaller())

local function fails()
	error("boom")
end
local function failsUp()
	error("up", 2)
end
local function failsUpCaller()
	failsUp()
end
local function asserts()
	assert(false, "asserted")
end
local function assertsDefault()
	assert(nil)
end
print("error", pcall(fails))
print("error level 2", pcall(failsUpCaller))
print("assert", pcall(asserts))
print("assert default", pcall(assertsDefault))
