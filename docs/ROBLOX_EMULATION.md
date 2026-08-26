# Offline Roblox-style environment

`--roblox [local|server] <script-parent>` enables a local DataModel and creates the input source beneath the requested parent: `server` (the default) as a `Script`, `local` as a `LocalScript`. Either way the script is a real child of that parent, so `script.Parent` is an Instance and `script:GetFullName()` agrees with the chunk name. `--executor` instead creates a *detached* client-side `LocalScript` named `script` with `Parent == nil` -- which is what an executor actually presents -- and enables the safe executor-flavored helper globals. Executor mode does not accept a script-parent argument.

Neither mode communicates with a Roblox process.

## DataModel and instances

The object model provides stable instance IDs, class names and inheritance, parent/child ancestry, path lookup, properties, attributes, cloning, destruction, common defaults, services, a local player, character, and camera.

Instances are exposed to Luau as userdata with locked metatables. `__index`, `__newindex`, and `__namecall` route property access, child lookup, methods, signals, and service behavior through the local object graph.

The environment exposes that exact Instance-metatable identity to its debug-hook consumers, so Instance-valued loads and register writes are recognised without calling metamethods from the hook. Property/child indexing, colon namecalls, explicit-self calls such as `game.GetService(game, "Players")`, Instance-valued function parameters, and Instance-valued results retain their full symbolic path and are analyzed like native Luau environment calls.

The compatibility layer includes common methods such as child/ancestor searches, `IsA`, clone/destroy, attribute APIs, pivot/bounds helpers, player queries, humanoid/tween/sound operations, and common service-specific calls. Unsupported members fail locally rather than falling through to a Roblox client.

## Datatypes and globals

Implemented value userdata includes `Vector2`, `Vector3`, `Color3`, `UDim`, `UDim2`, `CFrame`, `Rect`, `NumberRange`, and interned `EnumItem` values. Common constructors, arithmetic, indexing, string conversion, and selected methods are provided.

`Ray`, `Region3`, `TweenInfo` and `Path2DControlPoint` are record datatypes with
their real members: `Ray` has `Origin`/`Direction`/`Unit` plus `ClosestPoint` and
`Distance`, `Region3` has `CFrame`/`Size` plus `ExpandToGrid`, `TweenInfo` has
all six members with Roblox's defaults (`1`, `Quad`, `Out`, `0`, `false`, `0`),
and `Path2DControlPoint` has `Position`/`LeftTangent`/`RightTangent` across all
three documented constructor overloads. `NumberSequence`, `ColorSequence`,
`PhysicalProperties`, `Region3int16`, `Axes`, `Faces`, `DateTime`, `Font`,
`PathWaypoint` and the two keypoint types are still placeholders that keep their
constructor arguments readable by index -- but they are userdata carrying a
`__type`, so `typeof` and `type` answer as they do on Roblox rather than
reporting `table`.

`tostring` matches Roblox's formatting, which is `%g` per component rather than
`%f`: `Vector3.new(1, 2, 3)` is `1, 2, 3`, not `1.000000, 2.000000, 3.000000`.
A `CFrame` prints twelve components (position then the rotation matrix in
row-major order), `Region3` prints `<cframe>; <size>`, and `Path2DControlPoint`
prints its members by name. Datatype equality compares those full renderings, so
two `CFrame`s that differ only in rotation are correctly unequal.

`Vector2` and `Vector3` implement their full documented surface, including
`Abs`, `Ceil`, `Floor`, `Sign`, `Angle`, `Max`/`Min` (which take a tuple), and
for `Vector3` the `FromNormalId` and `FromAxis` constructors. `Vector2:Cross`
returns the scalar z of the 3D cross product, and its `Angle(other, isSigned)`
is unsigned unless asked, matching the documented difference from
`Vector3:Angle(other, axis)`.

`Random` is a stateful userdata with `NextInteger`, both `NextNumber` forms,
`NextUnitVector`, `Clone` and `Shuffle`. It reproduces **Roblox's own stream**:
PCG32 with multiplier `6364136223846793005` and increment `105`, seeded by
`state = 0`, step, `state += seed`, step. `NextInteger(lo, hi)` consumes one
draw and scales it by the span width; `NextNumber` consumes two, the second
being the high word, and rounds the full 64-bit value to nearest. Seeds truncate
through `int64`, so `Random.new(1.5)` equals `Random.new(1)`.

This was verified against a live client: 100 consecutive outputs of
`Random.new(12345):NextInteger(1, 1000000)` reproduce exactly. A script that
seeds a `Random` and compares against hardcoded values -- an obfuscator's
environment check -- now agrees.

`Enum` and each enum type are userdata, as they are on Roblox: `type(Enum.Material)`
is `"userdata"`, `typeof(Enum.Material)` is `"Enum"` (the enum's own name is *not*
the type), and `tostring` renders `Enums`, `Enum.Material` and
`Enum.Material.Plastic` respectively. None of them print a heap address, so an
enum's string form is stable across runs. `item.EnumType` returns the same object
as `Enum.<name>`, so identity comparison works.

`Secret` is created by `HttpService:GetSecret(name)` and supports the
documented `AddPrefix`/`AddSuffix` chaining. Its contents never surface --
`tostring` reports `Secret(<hidden>)` whatever has been added. Roblox does not
document its own placeholder text, so that exact string is a guess.

### Roblox's library additions

Roblox adds members to two stock Luau libraries, and this host adds the same
ones.

`utf8` gains `nfcnormalize`, `nfdnormalize` and `graphemes`. The normalisers are
real canonical normalisation, not stubs: full decomposition, canonical ordering
of combining marks by combining class, and canonical composition for NFC.
Hangul composes and decomposes arithmetically; everything else uses the tables
generated into `src/UnicodeNormTable.hpp` by `tools/gen_unicode_norm_table.py`
from the Unicode Character Database. So `utf8.nfcnormalize("é")` is
`"é"`, `utf8.nfdnormalize("é")` is `"é"`, and the singleton
`U+212B` normalises to `U+00C5`.

This matters more than it looks. A pass-through implementation returns its input
unchanged, which is correct only for already-normalised text -- and obfuscators
specifically feed decomposed text through these functions because a host that
passes it through is caught by a single length check. Verified against Python's
`unicodedata` over 14,426 strings in both directions.

`graphemes` iterates grapheme clusters, yielding each cluster's start and end
byte offsets. Full UAX #29 segmentation needs data this host does not carry, so
clusters break at every codepoint except combining marks, variation selectors
and ZWJ sequences, which stay attached: exact for Latin and accented text,
conservative for emoji.

`debug` gains `profilebegin`, `profileend`, `getmemorycategory`,
`setmemorycategory`, `resetmemorycategory` and `dumpcodesize`. The profiling and
memory-category calls are accepted and recorded but have no offline effect.

### Strictness

The environment is as unforgiving as Roblox is, because leniency is itself
detectable:

- **Unknown member reads throw.** `part.NoSuchProperty` raises
  `NoSuchProperty is not a valid member of Part "Part"` and
  `vector.NoSuchField` raises `NoSuchField is not a valid member of Vector3`,
  rather than answering `nil`. This is worth knowing before writing code against
  the environment: `if obj.SomeOptionalThing then` is an error, not a nil test.
  Use `obj:FindFirstChild(name)` or a `pcall` for speculative reads.
- **Datatypes are immutable.** `vector.X = 5` raises `X cannot be assigned to`.
- **`Instance.new` validates the class name**, raising
  `Unable to create an Instance of type "NoSuchClass"`. The accepted set is
  every class the Roblox API dump does not tag `NotCreatable`, generated into
  `src/RobloxClassTable.hpp` by `tools/gen_class_table.py`; services are absent
  by construction, so `Instance.new("Workspace")` fails as it does on Roblox.
- **Constructor coercion follows Roblox's split.** `Vector3`, `Vector2`, `UDim`,
  `UDim2` and `Color3` coerce a non-number argument to `0`, while `Random` and
  `NumberRange` raise. `NumberRange.new()` with no argument raises.
- **Unknown members throw on every Roblox object**, not just Instances and
  datatypes: `RBXScriptSignal` and `RBXScriptConnection` included.
- **Argument errors omit the function name.** Roblox reports
  `invalid argument #2 (Vector3 expected, got string)` with no `to '<fn>'`
  clause, so the emulator does too -- naming the closure would leak internal
  names that do not exist on Roblox.

The environment registers `game`, `workspace`, `script`, services, `Instance`, Roblox datatype constructors, `Enum`, signals/connections, `require` for local ModuleScripts, `task`, `wait`, `warn`, and JSON/GUID helpers. `--executor` additionally registers the function and alias surface exercised by the upstream [UNC environment check](https://raw.githubusercontent.com/unified-naming-convention/NamingStandard/refs/heads/main/UNCCheckEnv.lua), including closure/debug helpers, virtual files, crypt/base64 names, request aliases, Drawing, and WebSocket.

Executor compatibility remains an analysis sandbox: file APIs use an in-memory virtual filesystem, request/WebSocket/input/clipboard/console operations are deterministic local stand-ins, and no helper attaches to a client, injects input, performs arbitrary host I/O, or grants host process access.

### Wait timing and `--slow-wait`

Offline, `wait()` and `task.wait()` resume as soon as the scheduler comes round,
which is microseconds. On Roblox they are tied to different signals and take
measurably different amounts of time: about **34.2 ms** for `wait()` and about
half that, **17.1 ms**, for `task.wait()`.

That difference is observable. A script that times its own waits, or compares
the two against each other, can tell this host from Roblox with one loop --
and the ratio is as much a tell as the absolute value.

`--slow-wait` applies the measured durations as a floor, including for
`wait(0)` and `task.wait(0)`, which still cost a full quantum on Roblox:

```text
                default        --slow-wait     Roblox
wait()          ~0.0000039 s   0.0342 s        0.0342 s
task.wait()     ~0.0000008 s   0.0171 s        0.0171 s
ratio           varies         2.000           ~2.0
```

An explicit longer wait is unaffected: `wait(0.5)` is 0.5 s either way, since
the floor only raises a request below the quantum.

It is opt-in because it makes any wait-driven loop run at real speed. That is
exactly what you want when timing is being measured, and exactly what you do not
want when replaying a script that waits thousands of times.

`task.wait`, `task.delay`, `task.defer`, `task.spawn`, `task.cancel` and
`signal:Wait()` run on a cooperative scheduler modelled on Roblox's: they
genuinely suspend the calling coroutine and resume it on a later frame, and
waiting costs real time. Parallel Luau actors are not emulated, so
`task.synchronize`/`task.desynchronize` remain no-ops. Several service actions
are still deterministic local approximations. See the task scheduler section of
the README.

A run does not end the moment the main body returns. Pending scheduled work is
drained first, and it genuinely runs: a script whose last statement is
`task.delay(3, fn)` prints its own final line, waits three seconds, runs `fn`,
and only then exits. That matches Roblox, where a script returning does not
cancel what it scheduled -- the game is still there to fire the timer. The cost
is that a script scheduling a long delay holds the process for that long, so a
harness timing how long a script takes to "finish" is timing the timer rather
than the script. `task.cancel` on the handle releases it immediately.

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
`--envdump` collector -- still sees the whole environment.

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

### Locked metatables

The string metatable is locked, as on Roblox:

```lua
getmetatable("")     --> "The metatable is locked"
("x"):rep(3)         --> "xxx"        -- __index is untouched
getrawmetatable("")  --> the real table (executor only)
```

Note that `setmetatable("", {})` reports `invalid argument #1 to 'setmetatable'
(table expected, got string)` rather than a protected-metatable error: Luau
rejects the string argument before it ever consults the metatable, so that
message is unreachable by this path. Roblox behaves the same way, for the same
reason.

Instance metatables carry the same lock.

### RobloxGlobals

The globals documented at
[RobloxGlobals](https://create.roblox.com/docs/reference/engine/globals/RobloxGlobals)
are all present in both `--roblox` and `--executor`:

| | |
|---|---|
| Scheduling | `delay`, `spawn`, `wait`, `tick`, `time`, `elapsedTime` |
| Values | `typeof`, `warn`, `ypcall`, `version`, `printidentity` |
| Singletons | `settings()`, `stats()`, `UserSettings()`, `DebuggerManager()`, `PluginManager()` |
| Properties | `Enum`, `game`, `script`, `shared`, `workspace` |

Each singleton getter returns the **same object** on every call, as on Roblox:

```lua
settings() == settings()   --> true
settings().ClassName       --> GlobalSettings
stats().ClassName          --> Stats
```

### EnumItems are interned

Every route to an enum item returns the **same object**, as on Roblox:

```lua
local z = Enum.Axis.Z
rawequal(z, Enum.Axis:GetEnumItems()[3])  --> true
rawequal(z, Enum.Axis:FromValue(2))       --> true
rawequal(z, Enum.Axis:FromName("Z"))      --> true

local t = {}
t[Enum.Axis.Z] = "hit"
t[Enum.Axis:FromValue(2)]                 --> "hit"
```

This is load-bearing rather than cosmetic. A table keyed by an EnumItem is
looked up by **raw identity**, not `__eq`, so minting a fresh object per
accessor made such a lookup miss while `==`, `tostring` and `typeof` all still
agreed. No value-level comparison can see that difference; only `rawequal` or a
table round trip can. It was the root cause of a whole-program divergence
against Studio.

The **array** `GetEnumItems()` returns is freshly built per call and is
deliberately *not* interned -- that matches Roblox too. It is the items inside
that are shared. Interned items are immutable: `Name`, `Value`, `EnumType` and
new fields all refuse assignment, so one script cannot corrupt the object a
later reader sees.

Note this does **not** extend to constructed values, and the two kinds behave
differently:

| Constructed twice with equal arguments | `rawequal` | Why |
|---|---|---|
| `CFrame`, `Color3`, `BrickColor`, `Vector2`, `UDim2` | `false` | boxed userdata -- distinct objects, as on Roblox |
| `Vector3` | `true` | the **native Luau vector**, a value type, so identity is by value -- also true on Roblox, where `Vector3` is likewise native |

`==` is `true` for every row. Interning the boxed types would introduce a
divergence rather than remove one; `Vector3` needs no interning because it was
never a reference to begin with.

`ypcall` is bound to the same function object as `pcall`, not a wrapper, so
`ypcall == pcall` is true and it cannot alter error positions.

`printidentity(prefix)` prints `prefix .. " " .. identity`, defaulting to
`"Current identity is"`. The identity is 2, matching a normal script.

Two deliberate exceptions:

- **`plugin` is nil.** It is documented as a global, but Roblox binds it only
  inside a plugin; a Script or LocalScript sees `nil`. Defining it would be the
  divergence.
- **`version()` returns a fixed string**, shaped like a real client version but
  not tied to anything. A build that compares it against a threshold will branch
  on that constant.

### `loadstring`

Defined in every mode, as on Roblox -- where `loadstring` always exists and
simply refuses to run on a client. It compiles **source only**; bytecode is not
accepted in any mode, which is also what Roblox does.

| mode | `script.ClassName` | `loadstring` |
|---|---|---|
| `--roblox <parent>` | `Script` | works |
| `--roblox server <parent>` | `Script` | works |
| `--roblox local <parent>` | `LocalScript` | raises `loadstring() is not available` |
| `--executor` | `LocalScript` | unrestricted |

```lua
-- under --roblox local
loadstring("return 1")   --> script.lua:2: loadstring() is not available

-- any mode: a binary chunk is compiled as source and fails there
loadstring("LuaP")
--> nil, [string "LuaP"]:1: Expected identifier when parsing expression, got ''
```

The chunk name defaults to the source, which Luau renders as `[string "..."]`,
matching Roblox. Passing a second argument overrides it.

Source is handled byte-for-byte: UTF-8 literals and identifiers compile and
render correctly in chunk names and error text, and embedded NULs do not
truncate the source, because the whole buffer is compiled by length.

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
