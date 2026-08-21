local function resolve(path)
    local value = getgenv()
    for name in string.gmatch(path, "[^.]+") do
        value = value and value[name]
    end
    return value
end

local required = {
    "cache.invalidate", "cache.iscached", "cache.replace", "cloneref",
    "compareinstances", "checkcaller", "clonefunction", "getcallingscript",
    "getscriptclosure", "getscriptfunction", "hookfunction", "replaceclosure",
    "iscclosure", "islclosure", "isexecutorclosure", "checkclosure",
    "isourclosure", "loadstring", "newcclosure", "rconsoleclear",
    "consoleclear", "rconsolecreate", "consolecreate", "rconsoledestroy",
    "consoledestroy", "rconsoleinput", "consoleinput", "rconsoleprint",
    "consoleprint", "rconsolesettitle", "rconsolename", "consolesettitle",
    "crypt.base64encode", "crypt.base64.encode", "crypt.base64_encode",
    "base64.encode", "base64_encode", "crypt.base64decode",
    "crypt.base64.decode", "crypt.base64_decode", "base64.decode",
    "base64_decode", "crypt.encrypt", "crypt.decrypt", "crypt.generatebytes",
    "crypt.generatekey", "crypt.hash", "debug.getconstant",
    "debug.getconstants", "debug.getinfo", "debug.getproto", "debug.getprotos",
    "debug.getstack", "debug.getupvalue", "debug.getupvalues",
    "debug.setconstant", "debug.setstack", "debug.setupvalue", "readfile",
    "listfiles", "writefile", "makefolder", "appendfile", "isfile",
    "isfolder", "delfolder", "delfile", "loadfile", "dofile",
    "isrbxactive", "isgameactive", "mouse1click", "mouse1press",
    "mouse1release", "mouse2click", "mouse2press", "mouse2release",
    "mousemoveabs", "mousemoverel", "mousescroll", "fireclickdetector",
    "getcallbackvalue", "getconnections", "getcustomasset",
    "gethiddenproperty", "sethiddenproperty", "gethui", "getinstances",
    "getnilinstances", "isscriptable", "setscriptable", "setrbxclipboard",
    "getrawmetatable", "hookmetamethod", "getnamecallmethod", "isreadonly",
    "setrawmetatable", "setreadonly", "identifyexecutor", "getexecutorname",
    "lz4compress", "lz4decompress", "messagebox", "queue_on_teleport",
    "queueonteleport", "request", "http.request", "http_request",
    "setclipboard", "toclipboard", "setfpscap", "getgc", "getgenv",
    "getloadedmodules", "getrenv", "getrunningscripts",
    "getscripts", "getsenv",
    "getthreadidentity", "getidentity", "getthreadcontext",
    "setthreadidentity", "setidentity", "setthreadcontext", "Drawing",
    "Drawing.new", "Drawing.Fonts", "isrenderobj", "getrenderproperty",
    "setrenderproperty", "cleardrawcache", "WebSocket", "WebSocket.connect",
}

for _, path in ipairs(required) do
    assert(resolve(path) ~= nil, "missing UNC compatibility path: " .. path)
end

assert(script.Name == "script", "executor script Name must be 'script'")
assert(script.Parent == nil, "executor script Parent must be nil")
-- getgenv() and getrenv() are the two halves of the default environment: the
-- executor surface and the Roblox surface. They are distinct tables, they do
-- not overlap, and both are live -- _G and shared belong to the Roblox half.
local genv, renv = getgenv(), getrenv()
assert(genv ~= renv, "Roblox and executor environments must be distinct")
-- The executor has its own _G. Roblox's is reachable only as getrenv()._G,
-- and the two must not be the same table.
assert(genv._G == _G, "the plain _G must be the executor's")
assert(renv._G ~= _G, "Roblox's _G must not be the plain _G")
assert(renv._G ~= genv._G, "the two _G tables must be distinct")
assert(renv.shared == shared, "getrenv() must expose the real shared")
assert(renv.print == print, "getrenv() must expose the real print")
assert(genv.hookfunction == hookfunction, "getgenv() must expose the executor surface")
assert(rawget(renv, "hookfunction") == nil, "executor names must not be in the Roblox half")
assert(rawget(genv, "print") == nil, "Roblox names must not be in the executor half")

makefolder(".tests")
writefile(".tests/value.txt", "safe")
appendfile(".tests/value.txt", "-virtual")
assert(readfile(".tests/value.txt") == "safe-virtual")
assert(isfile(".tests/value.txt") and isfolder(".tests"))
assert(crypt.base64decode(crypt.base64encode("test")) == "test")

local original = function(value)
    return value + 1
end
local cloned = clonefunction(original)
assert(cloned ~= original and cloned(4) == 5)
local wrapped = newcclosure(original)
assert(iscclosure(wrapped) and wrapped(8) == 9)

local instance = Instance.new("Folder")
local clonedReference = cloneref(instance)
assert(instance ~= clonedReference)
assert(compareinstances(instance, clonedReference))
clonedReference.Name = "SharedBackingInstance"
assert(instance.Name == "SharedBackingInstance")

local drawing = Drawing.new("Square")
assert(isrenderobj(drawing))
setrenderproperty(drawing, "Visible", true)
assert(getrenderproperty(drawing, "Visible") == true)
drawing:Destroy()

local response = request({Url = "https://example.invalid", Method = "GET"})
assert(response.StatusCode == 200 and response.Success == true)

print("executor-unc-surface-ok", #required)
