# Offline Roblox-style environment

`--roblox <script-parent>` enables a local DataModel and creates the input source as a server-side `Script` beneath the requested parent. `--executor` instead creates a client-side `LocalScript` named `script` with `Parent == nil` and enables the safe executor-flavored helper globals. Executor mode does not accept a script-parent argument.

Neither mode communicates with a Roblox process.

## DataModel and instances

The object model provides stable instance IDs, class names and inheritance, parent/child ancestry, path lookup, properties, attributes, cloning, destruction, common defaults, services, a local player, character, and camera.

Instances are exposed to Luau as userdata with locked metatables. `__index`, `__newindex`, and `__namecall` route property access, child lookup, methods, signals, and service behavior through the local object graph.

When symbolization is enabled, the environment supplies that exact Instance-metatable identity to the tracer. Instance-valued global loads and register writes are therefore recognized without calling metamethods from the debug hook. Property/child indexing, colon namecalls, explicit-self calls such as `game.GetService(game, "Players")`, Instance-valued function parameters, and Instance-valued results retain their full symbolic path and are analyzed like native Luau environment calls.

The compatibility layer includes common methods such as child/ancestor searches, `IsA`, clone/destroy, attribute APIs, pivot/bounds helpers, player queries, humanoid/tween/sound operations, and common service-specific calls. Unsupported members fail locally rather than falling through to a Roblox client.

## Datatypes and globals

Implemented value userdata includes `Vector2`, `Vector3`, `Color3`, `UDim`, `UDim2`, `CFrame`, `Rect`, `NumberRange`, and lazy `EnumItem` values. Common constructors, arithmetic, indexing, string conversion, and selected methods are provided.

The environment registers `game`, `workspace`, `script`, services, `Instance`, Roblox datatype constructors, `Enum`, signals/connections, `require` for local ModuleScripts, `task`, `wait`, `warn`, and JSON/GUID helpers. `--executor` additionally registers the function and alias surface exercised by the upstream [UNC environment check](https://raw.githubusercontent.com/unified-naming-convention/NamingStandard/refs/heads/main/UNCCheckEnv.lua), including closure/debug helpers, virtual files, crypt/base64 names, request aliases, Drawing, and WebSocket.

Executor compatibility remains an analysis sandbox: file APIs use an in-memory virtual filesystem, request/WebSocket/input/clipboard/console operations are deterministic local stand-ins, and no helper attaches to a client, injects input, performs arbitrary host I/O, or grants host process access.

`task.wait`, `task.delay`, `task.defer`, `task.spawn`, `task.cancel` and
`signal:Wait()` run on a cooperative scheduler modelled on Roblox's: they
genuinely suspend the calling coroutine and resume it on a later frame, and
waiting costs real time. Parallel Luau actors are not emulated, so
`task.synchronize`/`task.desynchronize` remain no-ops. Several service actions
are still deterministic local approximations. See the task scheduler section of
the README.

## The script environment

A script runs in its own environment table, reached with `getfenv()`. Iterating
it lists only what the script owns:

```lua
for key in pairs(getfenv()) do print(key) end
--> _G
--> script
--> shared
```

Everything else the host provides -- `print`, `game`, `workspace`, the standard
libraries, the executor surface -- is reachable through that table but is not
listed by it:

```lua
getfenv().print      --> function
getfenv().game       --> game
```

This is the Roblox shape. An environment that enumerated the whole host would
tell a script far more about where it is running than a real one does, and a
build that walks its own environment looking for the unexpected would find it.

Assignments a script makes are its own, so they are listed:

```lua
getfenv().hi = true
for key in pairs(getfenv()) do print(key) end
--> _G, hi, script, shared
```

### `_G` and `shared`

Both are plain tables for passing values between scripts, and **neither is the
global environment**:

```lua
_G.print        --> nil
shared.print    --> nil
_G == shared    --> false
```

They start empty and iterate as ordinary tables. Luau's base library normally
points `_G` at the globals table, which would make `_G.print` resolve and
iterating `_G` walk the entire host environment; that is replaced here so both
behave the way a Roblox script expects.

Each is created per thread after the sandbox is applied -- creating them earlier
would have `luaL_sandbox` freeze them read-only, and a `_G` that cannot be
written to is useless -- and both are shared across threads, which is the point
of them.

Under `--executor` there are two `_G` tables rather than one: the executor's own,
which is what a script reads as `_G`, and Roblox's, reachable as `getrenv()._G`.
See [`getgenv()` and `getrenv()`](#getgenv-and-getrenv) below. `shared` is not
split.

### `getgenv()` and `getrenv()`

Under `--executor` the default environment is split in two, and between them the
halves hold all of it. `getgenv()` owns everything the executor adds;
`getrenv()` owns everything that was there before it -- the Roblox globals,
classes, and the standard libraries:

```lua
local genv, renv = getgenv(), getrenv()

renv.print == print                  --> true
renv.game, renv.Instance, renv.Enum  --> the real ones
genv.hookfunction == hookfunction    --> true

rawget(renv, "hookfunction")         --> nil   -- no overlap, either direction
rawget(genv, "print")                --> nil
```

Both are ordinary filled tables. `pairs` lists every entry -- nothing is hidden
behind `__index` the way `getfenv()` hides the host -- so a script can walk
either half and see exactly what it holds.

Both are live. They are not snapshots of the environment; they *are* the
environment, so editing one changes what running code sees:

```lua
getgenv().hookfunction = nil
hookfunction(f, g)   --> attempt to call a nil value

getrenv().print = function(...) warn("PATCHED:", ...) end
print("hello")       --> [Roblox warning] PATCHED: hello

getgenv().myFlag = 42
print(myFlag)        --> 42
```

The globals table itself is emptied and resolves through both halves in turn,
which is what makes a removal a real removal rather than a table edit nothing
reads. The links are plain tables rather than an `__index` function, so anything
that walks an `__index` chain -- the debugger's environment snapshot, the
`--env-log` collector -- still sees the whole environment.

#### Two `_G` tables

The executor has its own `_G`, listed in `getgenv()`. Roblox's is reachable only
as `getrenv()._G`, and the two never mix:

```lua
_G == getgenv()._G     --> true
_G == getrenv()._G     --> false

_G.mine = "exec"
getrenv()._G.theirs = "roblox"

_G.mine, _G.theirs                       --> exec, nil
getrenv()._G.mine, getrenv()._G.theirs   --> nil, roblox
```

`shared` is not split: there is one table, on the Roblox side, listed in
`getrenv()`. Neither `_G` nor `shared` has a metatable, matching Roblox.

Without `--executor` there is no split, and both functions answer with the one
global table.

### `loadstring`

Present under `--executor`, absent under `--roblox` -- matching Roblox, where
`loadstring` is disabled unless a place enables it.

It accepts **source** or **Luau bytecode**. The two are unambiguous: Luau
bytecode starts with a version byte, and a leading control character is never
valid source, so no flag or hint is needed.

```lua
loadstring("return 1 + 1")   --> function
loadstring(luauBytecode)     --> function
loadstring("\1")             --> nil, "loadstring: bytecode version mismatch (expected [3..12], got 1)"
```

Malformed bytecode is rejected by the VM's own validation rather than crashing;
the error is returned in the usual `nil, message` form or raised where the VM
raises, and a `pcall` contains it.

**Lua 5.1 bytecode is deliberately not accepted.** `"\27Lua..."` is a different
VM's signature, and a script handing it over gets the syntax error a
source-only compiler would give:

```lua
loadstring("\27LuaP")  --> nil, "loadstring:1: Expected identifier when parsing expression, got ''"
```

That matters because probing `loadstring` with `"\27LuaP"` is a known way to ask
"is this a real Lua host rather than Roblox". Accepting it would answer wrongly.

Note the remaining asymmetry, which is deliberate but worth knowing: real Roblox
will not load bytecode at all, so a probe carrying *valid Luau* bytecode
succeeds here and fails there. That is executor behaviour rather than Roblox
behaviour, and it applies only under `--executor`.

## Model loading

`--datamodel <file> <parent>` is repeatable. Every model is parsed before the script is created and its roots are attached beneath the resolved parent.

Supported inputs:

- Binary `.rbxm` chunks with INST, PROP, PRNT, and SSTR handling.
- XML `.rbxmx` item/property trees.
- Raw LZ4-compressed binary chunks.
- Zstandard-compressed chunks when a compatible Zstandard runtime DLL/shared library is available.
- Common scalar, string, vector, color, dimension, frame, range, rectangle, enum/token, and instance-reference properties.

Parsing is bounded by configurable file, chunk, string, and instance limits. Unknown property types are skipped or preserved with warnings where possible.

## Compatibility boundary

The implementation aims to run and inspect many ordinary Roblox-style scripts in a deterministic local sandbox. It cannot promise every Roblox class, property, function, security identity, scheduler edge case, or engine side effect. Code should check for the specific APIs it needs, and model-loader warnings should be reviewed when fidelity matters.
