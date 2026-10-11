# The executor environment

Everything `--executor` adds to the Luau globals, what each one actually does,
and — the part that matters most — **how faithful each one is**.

For a shorter, agent-oriented list of every routine with what it is for in
debugging, see [EXECUTOR_ENVIRONMENT.md](EXECUTOR_ENVIRONMENT.md); this page
keeps the longer history of each entry.

This host is an offline emulation. Some of these functions are real
implementations that manipulate the VM; some are models that behave correctly
for the cases that have been measured; and some are stubs that exist only so a
script gets a value instead of a nil call. Mistaking one for another is the
single most expensive error you can make with this tool, so every entry below is
tagged.

| tag | meaning |
|---|---|
| **REAL** | Does the thing. Touches the VM, the filesystem, or real state. |
| **MODELLED** | Behaves correctly for what has been measured; the shape is right, the substance may be synthetic. |
| **STUB** | Returns a fixed value. Present so a call does not fail; carries no information. |

If you are looking for `xdebug.*` — the debugger surface — that is
[DEBUGGER.md](DEBUGGER.md). It is a separate table with fourteen functions. The
table is created whenever the executor environment is, but it lives in the
registry and is placed only into the **debugger's** environment: a script never
sees it, under `--executor` or anywhere else (this page used to say it was
present under plain `--executor`; it has not been since it moved out of the
globals):

```
xdebug fields: connect disconnect getaddress getfenv hookfunc isdbghooked
               ishooked islocked lock restorefunc secure_call setrequestform
               unlock useragent
```

**None of this exists under `--roblox`.** Verified on 2026-10-10 by diffing
the whole environment of both modes through `xdebug.getfenv()`: `--executor`
adds 149 names (library members such as `debug.getconstants` and
`crypt.hash` included) that `--roblox` does not have; `printidentity` is the one
executor-flavoured global both modes share. That is the point — a script running
in Roblox mode must not be able to see the executor surface, because a real
LocalScript cannot.

Run `custom-luau --executor script.luau`. The script is named `script` with
`Parent = nil`.

---

## Contents

- [Reading the environment](#reading-the-environment)
- [Executor identity](#executor-identity)
- [Instance helpers](#instance-helpers)
- [Closures and hooking](#closures-and-hooking)
- [Metatables and readonly](#metatables-and-readonly)
- [Thread identity](#thread-identity)
- [Instances and properties](#instances-and-properties)
- [The filesystem](#the-filesystem)
- [crypt](#crypt)
- [HTTP](#http)
- [base64](#base64)
- [WebSocket](#websocket)
- [Console (`rconsole*` / `console*`)](#console-rconsole--console)
- [Mouse and input](#mouse-and-input)
- [Internal machinery that is visible](#internal-machinery-that-is-visible)
- [cache](#cache)
- [Drawing and render objects](#drawing-and-render-objects)
- [Clipboard, system, misc](#clipboard-system-misc)
- [The `debug` library additions](#the-debug-library-additions)
- [What is deliberately absent](#what-is-deliberately-absent)

---

## Reading the environment

### `getgenv()` → table — **REAL**

The executor's own global table, persistent across `loadstring` chunks within a
run. Writes to it are visible to every subsequent chunk. This is a genuinely
separate table from the game's globals; see `getrenv`.

### `getrenv()` → table — **REAL**

The game's global table. Distinct from `getgenv()`. A script that writes to one
and reads the other gets nil, which is the behaviour real executors have and
which several samples check.

Writing through either half REPLACES the global for code that is already
running, including call sites compiled before the write -- `getrenv().print = f`
makes an existing `print(...)` call `f`. Getting that right means retiring
Luau's import cache when the table is handed out; the mechanism, and the wrong
diagnosis it survived for a while, are in
[ROBLOX_EMULATION.md](ROBLOX_EMULATION.md#getgenv-and-getrenv).

> The two-`_G` distinction is modelled deliberately and is documented at length
> in [ROBLOX_EMULATION.md](ROBLOX_EMULATION.md#_g-and-shared).

### `getgc([includeTables])` → table — **REAL**

Walks the Luau heap through `luaM_visitgco` and returns every live collectable
object: functions and userdata by default, tables as well when
`includeTables` is true. Dead objects (`isdead`) are skipped, and the GC
threshold is pinned for the duration of the walk so collection cannot run
underneath it.

This is a real heap enumeration. It previously returned a one-element table
holding `_G`, which is the *present-but-dead* failure — every caller that walked
the result found one object and concluded the heap was empty.

```lua
local objects = getgc()          -- functions + userdata
local all     = getgc(true)      -- + tables
```

Reaching a closure that is merely *reachable* (not on the stack) is what this is
for; for closure state on live frames the sampler's `"u"` array is cheaper.

It never returns the debugger's own objects (they are allocated in a separate
memory category), and the registry it lists is the same view
`debug.getregistry()` returns -- see
[DEBUGGER.md](DEBUGGER.md#invisibility).

### `getsenv(script)` → table — **MODELLED**

Returns a table containing `script` and nothing else. Real Roblox returns the
script's actual environment; this host has no per-script environment to hand
back, so the shape is right and the contents are not. Treat a lookup of anything
other than `script` in the result as meaningless.

### `getrunningscripts()` / `getscripts()` → table — **MODELLED**

A one-element array holding the global `script`, or empty when there is none.
There is no script registry here to enumerate.

### `getloadedmodules()` → table — **MODELLED**

A one-element array holding a freshly constructed `ModuleScript`. Nothing is
actually loaded; the object is fabricated per call.

### `getcallingscript()` → Instance — **MODELLED**

Returns the global `script`. There is no call-site attribution, so this is the
same answer regardless of who calls it.

### `getscriptclosure(script)` / `getscriptfunction(script)` → function — **REAL**

Compiles the script's `.Source` and returns the resulting closure. Genuinely
compiles: a syntax error comes back as `nil, message` rather than raising.
Returns `nil, "script has no readable Source"` when `.Source` is not a string.

### `getnamecallmethod()` → string? — **REAL**

Reads `L->namecall` via `lua_namecallatom` — the method name a `__namecall` is
currently dispatching. Only meaningful inside a `__namecall` handler; `nil`
elsewhere.

### `setnamecallmethod(name)` — **REAL**

Rewrites `L->namecall`, redirecting the in-flight dispatch. Read `"New"`, write
`"Destroy"`, and the original handler runs `Destroy`. The string is interned and
the GC marks `L->namecall`, so it stays alive for the rest of the dispatch.

### `getconnections(signal)` → table — **MODELLED**

Returns one fabricated connection object with the fields a script expects —
`Enabled = true`, `ForeignState = false`, `LuaConnection = true`, a no-op
`Function`, a fresh `Thread`, and no-op `Fire` / `Defer` / `Disconnect` /
`Disable` / `Enable`. It is **not** connected to anything: firing it does
nothing and disconnecting it disconnects nothing.

### `getcallbackvalue(instance, property)` — **MODELLED**

Returns the callback bound to a callback member -- `BindableFunction.OnInvoke`,
`RemoteFunction.OnServerInvoke` / `.OnClientInvoke`,
`MarketplaceService.ProcessReceipt` -- or `nil` when nothing is bound. The
function that comes back is the one that was assigned, not a copy, and calling
it runs the callback.

This is the only way to read those members: a normal read RAISES (`you can only
set the callback value, get is not available`), which is what a client does to a
script. Until 2026-09-03 this was a plain field read of `instance[property]`, so
it raised for exactly the members it exists for and answered only ordinary
properties, where it is redundant with a normal read.

An ordinary property still answers its value, so the function is safe to point
at anything.

---

## Executor identity

These are registered as plain globals and exist **only** in executor mode.
A sample that fingerprints its host reads these first.

### `identifyexecutor()` / `getexecutorname()` → string, string — **MODELLED**

*** TWO RETURNS, NOT ONE: the NAME and the VERSION separately. *** Both
functions answer the same pair. This host reports:

```lua
local name, version = identifyexecutor()
-- name    == "Potassium"
-- version == "2.0"

identifyexecutor() == "Potassium"        --> true
identifyexecutor() == "Potassium 2.0"    --> FALSE
```

This entry used to be written `-> string` with a code block reading
`Potassium 2.0`, which reads as one combined string. A protector comparing
against `"Potassium 2.0"` would never match, and the mistake is invisible --
a single-value comparison against the name alone still works.

Change it only if you understand what reads it — a protector that whitelists
executor names will branch on this string.

### `gethwid()` / `get_hwid()` → string — **MODELLED**

A 64-character uppercase hex hardware id. Executor-only: a protector reads it
and sends it to its license server, and with the function absent the request
goes out with an empty hwid, which is itself a tell.

**It is stable within a run and DIFFERENT on every run.** This paragraph used to
claim it was "stable across runs on the same machine"; it is not, and the code
says so deliberately (`cliRandomHexUpper`, `lGetHwid` in
`src/RobloxEnvironment.cpp`: "stable within a run but different every
execution").

*** WHICH BEHAVIOUR IS RIGHT IS AN OPEN QUESTION, NOT A SETTLED ONE. *** A real
hardware id is stable per machine — that is what the name means, and a licence
server watching one user register a new machine on every run sees something no
real client does. Against that, making it genuinely machine-stable means
deriving it from real hardware identifiers and handing those to a third party's
licence server over `--online`, which is a decision about the operator's machine
rather than a correctness detail.

Both concerns are satisfiable at once — a per-MACHINE value is stable across runs
AND is not a constant shipped by every copy — which is the same distinction the
`Roblox-Game-Id` fix turned on, pointing the other way: that one had to become
per-RUN, this one would have to become per-MACHINE. Until it is decided, the
documented behaviour is what the binary does.

`custom-luau-executor-coverage-runtime` pins only what holds under either
answer: 64 characters, uppercase hex, stable within a run, and `get_hwid`
agreeing with `gethwid`.

### `gethui()` → Instance — **MODELLED**

Returns `CoreGui`. Real executors return a hidden protected container; this
host has no such container, so the nearest real thing is handed back.

### `printidentity()` — **MODELLED**

Prints `Current identity is <n>` and returns nothing. The number is the same
value `getthreadidentity()` reports.

---

## Instance helpers

### `getinstances()` → table — **REAL**

Every instance in the DataModel. A real walk — on a bare executor start it
returns on the order of 44 objects, and it grows as you create more.

### `getnilinstances()` → table — **REAL**

Instances whose `Parent` is nil, including the running `script`.

### `cloneref(instance)` → Instance — **REAL**

Returns a **distinct reference object** wrapping the same underlying instance:

```lua
local c = cloneref(part)
c == part                     --> false   (distinct references)
compareinstances(part, c)     --> true    (same underlying instance)
```

That pair of answers is the whole point of the function, and both are
reproduced. A script that stores a cloneref to dodge equality checks behaves
here as it does on a real executor.

### `compareinstances(a, b)` → boolean — **REAL**

True when both references point at the same underlying instance, regardless of
how many `cloneref` layers are between them.

### `fireclickdetector(detector [, distance])` — **MODELLED**

Accepted; returns nothing. There is no input system to drive, so nothing is
actually fired.

### `fireproximityprompt(prompt)` — **MODELLED**

Accepted; returns nothing.

### `firesignal(signal, ...)` — **REAL**

Fires the signal: every connected handler runs, and the extra arguments are
forwarded to each of them. Returns nothing. A first argument that is not an
`RBXScriptSignal` raises.

```lua
local b = Instance.new("BindableEvent")
b.Event:Connect(function(...) print(...) end)
firesignal(b.Event, "alpha", 42, true)   --> alpha 42 true
```

*** THIS ENTRY USED TO SAY THE OPPOSITE. *** It was marked MODELLED with "does
**not** invoke connected handlers", which is what a stub would do and is not
what the code does -- `lFireSignal` calls `fireSignal` with the arguments
forwarded, and it has presumably worked for as long as that has been true.
Found by auditing the documentation against the behaviour rather than the other
way round. A doc that understates a working feature costs a reader the feature.

---

## Closures and hooking

### `hookfunction(target, hook)` / `replaceclosure(...)` → function — **REAL**

Replaces the target closure **in place**, so every existing reference to it runs
the hook, and returns a copy that still runs the original. That is the contract
worth stating precisely:

```lua
local ref = hookfunction(test, function() return false end)
test() == false     -- the hook
ref()  == true      -- the original, still reachable
test ~= ref         -- distinct objects
```

*** THAT EXAMPLE NEEDS `-O0` TO HOLD AT EVERY CALL SITE. *** The hook really is
installed on the closure -- `test` is the same object afterwards, and calling it
through a table or any expression the compiler cannot resolve runs the hook. But
at the DEFAULT `-O2`, a call the compiler has already resolved to a known local
closure may not observe it:

```
custom-luau --executor        f.lua   ->  A   (the original; the default is -O2)
custom-luau --executor -O2    f.lua   ->  A
custom-luau --executor -O1    f.lua   ->  B   (the hook)
custom-luau --executor -O0    f.lua   ->  B
```

Only `-O2` folds the call; `-O1` and `-O0` both observe the hook. The default is
`-O2` (see [COMPILATION.md](COMPILATION.md)), which is why the example above
appears to fail out of the box.

That is a legal Luau optimisation rather than a broken hook, and it is the same
reason `tests/cli_smoke_runtime.cmake` pins `-O0`: the `debug.setstack` and
`debug.setlocal` write-then-observe pairs cannot work at `-O2` either. The reads
all still pass at `-O2`; only observing your own write at a resolved call site
does not.

**If you are hooking to observe a call, pass `-O0`.** Following the example
above at the default optimisation level will show it failing, and the hook is
not what is wrong.

The mechanism matters if you are debugging it: the *proto pointer* is what gets
replaced. Copying the hook's own proto into the target is not sufficient,
because a hook that captures anything — the usual
`local old; old = hookfunction(f, function(...) return old(...) end)` — has more
upvalues than the target has slots, and a Luau `Closure` allocates its upvalue
array inline so it cannot grow. Instead the target is pointed at one shared
trampoline proto that takes no upvalues and asks the dispatcher which hook
belongs to the closure now running.

**A known divergence.** After `hookfunction` on a *Lua* function,
`debug.info(f, "s")` reports `"hooktrampoline"` — the chunk name of the shared
trampoline — where a real executor reports the hook's own source. A script that
hooks one of its own functions and then inspects it can tell. `xdebug.hookfunc`
conceals this; the guest-visible `hookfunction` does not.

### `restorefunction(f)` / `restoreclosure(f)` — **REAL**

Puts a hooked function back. **Always returns nil**, deliberately: a caller
learns nothing from the return value about whether a hook was there.
`xdebug.ishooked` answers that question instead — see [DEBUGGER.md](DEBUGGER.md).

### `hookmetamethod(object, name, replacement)` → function — **REAL**

Fetches `object`'s metatable, swaps `metatable[name]` for `replacement`, and
returns the previous value. Raises when the object has no metatable, or when the
replacement is not a function.

### `newcclosure(f)` → function — **REAL**

Wraps `f` in a C closure that forwards its arguments and returns. The result
reports as a C closure to `iscclosure`.

### `clonefunction(f)` → function — **REAL**

`lua_clonefunction` for a Lua closure. For a C function it builds a genuinely
distinct closure carrying the same innards, so `clonefunction(f) ~= f` holds for
both kinds. The clone deliberately SHARES the underlying `lua_CFunction` pointer:
that is what makes it behave like the original and what keeps a cloned call
attributable in the environment log, which names an unrecognised C closure by
falling back to that pointer.

If `f` is currently hooked, the clone inherits that hook and dispatches to it.
Restoring either the original or the clone leaves the other's hook intact.

### `iscclosure(f)` / `islclosure(f)` → boolean — **REAL**

Genuine closure-kind tests via `lua_iscfunction`. Both answer `false` for a
non-function rather than raising.

### `isexecutorclosure(f)` / `checkclosure(f)` / `isourclosure(f)` → boolean — **MODELLED**

True for any function that is not the native `print`. The test is a single
identity comparison against `print`, so it is a coarse approximation of "did we
create this": a Roblox-native function other than `print` will be reported as an
executor closure.

### `checkcaller()` → boolean — **STUB**

Always `true`.

---

## Metatables and readonly

### `getrawmetatable(object)` → table? — **REAL**

`lua_getmetatable`, bypassing `__metatable`. Returns nil when there is none.

### `setrawmetatable(object, metatable)` — **REAL**

Sets the metatable directly, bypassing `__metatable` protection.

### `isreadonly(t)` → boolean — **REAL**

`lua_getreadonly`. Returns `false` for a non-table rather than raising.

### `setreadonly(t, state)` — **REAL**

Sets or clears Luau's readonly flag on a table.

---

## Thread identity

### `getthreadidentity()` / `getidentity()` / `getthreadcontext()` → number — **MODELLED**

Returns the stored identity value. It is a plain number this host tracks; it
does not gate anything, because there is no real security context to gate
against.

### `setthreadidentity(n)` / `setidentity(n)` / `setthreadcontext(n)` — **MODELLED**

Stores the value. Changing it does **not** change what the script can reach —
nothing in this host consults it for permission decisions. If a sample sets
identity 8 and expects previously-refused API to start working, it will be
disappointed, and that is a genuine emulation boundary rather than a bug.

---

## Instances and properties

### `gethiddenproperty(instance, property)` → value, boolean — **MODELLED**

Returns `instance[property]` and `true`. The second return is a constant, not a
real "is hidden" determination, and the read is an ordinary field access — it
cannot reach a property the environment does not model.

### `sethiddenproperty(instance, property, value)` — **MODELLED**

An ordinary field write.

### `isscriptable(instance, property)` → boolean — **STUB**

`true` for every property except the literal string `"size_xml"`.

### `setscriptable(instance, property, state)` — **MODELLED**

Accepts and records the call. Does not change what the property system permits.

### `getrenderproperty(object, property)` / `setrenderproperty(...)` — **MODELLED**

Plain field read and write on the object.

### `getcustomasset(path)` → string — **REAL** (within the virtual filesystem)

Returns `rbxasset://virtual/<path>` for a file that exists in the virtual
filesystem, and raises when it does not. The returned URL is only meaningful to
this host.

---

## The filesystem

Two modes. By default the executor filesystem is **virtual** — an in-memory map
of paths to contents that vanishes when the process exits. With real files
enabled, calls are routed to a sandboxed workspace directory on disk.

Paths are constrained in both modes. A path that escapes the root raises, and
the message tells you which root and how to opt out:

```
appendfile path must stay inside <workspace> -- pass --no-sandbox to write outside it
```

| function | fidelity | behaviour |
|---|---|---|
| `readfile(path)` | **REAL** | Contents as a string; raises when missing. |
| `writefile(path, contents)` | **REAL** | Creates or replaces. Creates parent folders in virtual mode. |
| `appendfile(path, contents)` | **REAL** | Appends; creates when missing. |
| `isfile(path)` | **REAL** | Regular-file test. |
| `isfolder(path)` | **REAL** | Directory test. |
| `makefolder(path)` | **REAL** | Creates the folder and its parents. |
| `delfile(path)` | **REAL** | Removes a file. Silent when absent. |
| `delfolder(path)` | **REAL** | Removes a folder and everything under it. Silent when absent. |
| `listfiles(path)` | **REAL** | Array of paths in the folder. Empty for an unknown path. |
| `loadfile(path)` | **REAL** | Compiles the file; returns `nil, message` on error. Virtual filesystem only. |
| `dofile(path)` | **REAL** | Compiles and calls, returning all results. Virtual filesystem only. |

Note the asymmetry: `loadfile` and `dofile` read the **virtual** filesystem even
when real files are enabled.

---

## crypt

**Read this section before trusting any of it.** These are the least faithful
functions in the environment. They exist so that a sample which calls them keeps
running; they are not cryptography.

### `crypt.encrypt(data, key, iv?)` → string, string — **MODELLED (base64, NOT encryption)**

Returns **base64 of the input** and an IV. The key is ignored. When no IV is
supplied, 16 random bytes are generated and returned base64-encoded; when one is
supplied it is returned unchanged. Nothing is encrypted.

### `crypt.decrypt(data, ...)` → string — **MODELLED (base64 decode)**

Base64-decodes its input. Symmetric with `crypt.encrypt` and equally not
cryptography.

### `crypt.hash(value, algorithm?)` → string — **MODELLED (NOT the named algorithm)**

Returns a 64-character hex string built from an internal `stableHash`, iterated
four times. The `algorithm` argument (default `"sha256"`) is folded into the
seed but **the output is not SHA-256 or any other standard digest**. It is
deterministic for a given input, which is enough for a sample that only checks
that hashing is stable — and wrong for anything that checks the digest against a
known value.

### `crypt.generatebytes(n)` → string — **REAL (random, base64)**

`n` random bytes, base64-encoded. Range-checked to 16 MiB.

### `crypt.generatekey()` → string — **REAL (random, base64)**

32 random bytes, base64-encoded.

### `lz4compress(s)` / `lz4decompress(s)` → string — **STUB (identity)**

**Both return their input unchanged.** There is no compression. A round trip
works; a check that the compressed form is shorter, or that it matches a real
LZ4 frame, does not.

---

## HTTP

### `request(options)` / `http.request(...)` / `http_request(...)` → table — **REAL with `--online`, SYNTHETIC without**

Requires a table with a `Url`; `Method` and `Body` are optional. Raises
`request requires a Url` when absent.

**Without `--online` the call does not fail — it returns a synthetic success.**
This is the single most important thing to know about it:

```json
{"user-agent":"<the current agent>","offline":true}
```

in a response table `{ Success = true, StatusCode = 200, StatusMessage = "OK",
Headers = {...}, Body = ... }` (capitalized), with
`Content-Type: application/json`. A script that only checks `Success` or the
status code will believe it reached the network. The `"offline":true` marker in
the body is how you tell the difference.

With `--online` a real request goes out. The request *shape* — headers, user
agent — is switchable, so a guest that fingerprints the request form sees the
form you select:

- `xdebug.useragent("studio" | "player")` — the product token.
- `xdebug.setrequestform("roblox" | "executor")` — the overall header shape.

Both live on the debugger table; see [DEBUGGER.md](DEBUGGER.md).

> Sending a request reaches the network. Nothing else in this environment does.

---

## cache

### `cache.invalidate(object)` — **MODELLED**

Records the object's pointer in an invalidated set.

### `cache.iscached(object)` → boolean — **MODELLED**

`true` unless the object was passed to `cache.invalidate`. There is no real
instance cache; this is a set membership test and nothing more.

### `cache.replace(a, b)` — **STUB**

No-op.

---

## Drawing and render objects

### `isrenderobj(t)` → boolean — **MODELLED**

`true` when the table carries an internal `__executor_drawing` marker. Non-tables
answer `false`.

### `cleardrawcache()` — **STUB**

No-op.

---

## Clipboard, system, misc

| function | fidelity | behaviour |
|---|---|---|
| `setclipboard(s)` / `toclipboard(s)` / `setrbxclipboard(s)` | **MODELLED** | Records the value; there is no system clipboard. |
| `queueonteleport(src)` / `queue_on_teleport(src)` | **MODELLED** | Stores the source string. Nothing replays it — there is no teleport. |
| `setfpscap(n)` | **MODELLED** | Records the cap. Does not affect scheduling. |
| `isrbxactive()` / `isgameactive()` | **STUB** | Always `false`. |
| `messagebox(...)` | **STUB** | Returns `0`. Displays nothing. |

---

## base64

### `base64_encode(s)` / `base64_decode(s)` → string — **REAL**

Genuine base64. Unlike `crypt.encrypt`, these are named for what they do.

---

## WebSocket

### `WebSocket.connect(url)` — **MODELLED**

`WebSocket` is a table whose only field is `connect`. There is no socket
implementation behind it; nothing is dialled and no traffic flows.

---

## Console (`rconsole*` / `console*`)

Every one of these is accepted and **produces no output whatsoever** — verified
by calling them with a marker string and finding nothing on stdout or stderr.

| function | behaviour |
|---|---|
| `rconsoleprint(s)` / `consoleprint(s)` | **STUB.** Discards the string. |
| `rconsolecreate()` / `consolecreate()` | **STUB.** No window. |
| `rconsoleclear()` / `consoleclear()` | **STUB.** |
| `rconsoledestroy()` / `consoledestroy()` | **STUB.** |
| `rconsoleinput()` / `consoleinput()` | **STUB.** |
| `rconsolename(s)` / `rconsolesettitle(s)` / `consolesettitle(s)` | **STUB.** |

> The `console*` and `rconsole*` names are **distinct function objects** — 
> `consoleprint == rconsoleprint` is `false`. They behave identically, but a
> script comparing them can tell they are separate registrations.

If you want output, use `print`.

---

## Mouse and input

All **STUB**: accepted, return nothing, drive nothing. There is no input system
and no window.

`mouse1click()`, `mouse1press()`, `mouse1release()`, `mouse2click()`,
`mouse2press()`, `mouse2release()`, `mousemoveabs(x, y)`, `mousemoverel(x, y)`,
`mousescroll(n)`

---

## Internal machinery that is visible

### `__hook_dispatch` — **removed**

This used to be a global function -- the dispatcher every hooked Lua closure's
trampoline looked up -- and so a name in `getfenv()`/`getgenv()` that no real
executor has. It now lives in a private table the hooked closure is pointed at;
`getfenv`/`setfenv` on a hooked function answer for the original's environment,
so nothing about the arrangement is visible.

---

## The `debug` library additions

Roblox and executors both extend `debug`. This host implements twenty entries.
The read side is broadly **REAL** — it reads the actual VM structures — and the
write side is real but sharp-edged.

### Reading

| function | fidelity | notes |
|---|---|---|
| `debug.getinfo(f \| level [, what])` | **REAL** | Roblox-shaped info table. |
| `debug.info(...)` | **REAL** | The Roblox variadic form. |
| `debug.traceback([msg [, level]])` | **REAL** | Rebuilt frame by frame, **skipping machinery**, so the text a guest scans matches an unhooked stack. |
| `debug.getlocal([level,] index)` | **REAL** | → `name, value`. Only locals the compiler kept a debug name for — the Lua 5.1 contract. |
| `debug.getlocals(level)` | **REAL** | → the local **values**, positionally, plus `n`, each also keyed by name (positional entries keep every shadowed binding; the name key holds the innermost). This row used to describe `{index=, name=, value=}` records, which the function has never returned. |
| `debug.getstack(level [, index])` | **REAL** | Reads **raw register slots**, not named locals. This is the difference that matters: `debug.getstack(1, 1)` answers the value in the first slot even when the compiler kept no name for it. |
| `debug.getupvalue(f, i)` | **REAL** | Returns the value directly (not `name, value`). |
| `debug.getupvalues(f)` | **REAL** | All upvalues. |
| `debug.getconstant(f, i)` / `debug.getconstants(f)` | **REAL** | Prototype constant table. |
| `debug.getproto(f, i)` / `debug.getprotos(f)` | **REAL** | Child prototypes. |
| `debug.getregistry()` | **REAL** | The registry, minus the debugger's entries (a stable view; writes carry through). |
| `debug.gethook()` | **REAL** | → `hook, mask, count`. |

### Writing

| function | fidelity | notes |
|---|---|---|
| `debug.setlocal(level \| f, index, value)` | **REAL** | → the name written, or `nil` when there is no such local. Reaches only *named* locals, and only while in scope at the frame's current pc. |
| `debug.setstack(level, index, value)` | **REAL** | Raw register slot — the counterpart to `getstack`. |
| `debug.setupvalue(f, i, value)` | **REAL** | |
| `debug.setconstant(f, i, value)` | **REAL** | Rewrites a prototype constant. |
| `debug.sethook([hook, mask, count])` | **REAL** | No arguments clears it. |
| `debug.setproto(f, index, replacement)` | **REAL, `--unsafe` only** | See below. |

#### `debug.setproto` is gated for a reason

It rewrites one entry of a function's child-prototype table. The parent's
`CLOSURE` instructions capture upvalues **positionally** for the proto that was
there at compile time, so a replacement whose upvalue count differs leaves the
VM reading upvalues that do not exist. That single check *is* enforced;
everything else about the call is the caller's problem, which is why it needs
`--unsafe`.

The function is always present, so a script gets a clear error rather than a nil
call — it simply refuses to run without the flag.

---

## What is deliberately absent

Some things are missing on purpose, and adding them would make this host *less*
faithful:

- **Object identity for guests.** There is no `debug.addressof`, no
  `debug.getaddress`, and no bare `getaddress`. Roblox has none of them, so each
  would be a surface a script could fingerprint the emulator by. Identity is a
  debugger capability: `xdebug.getaddress`, which exists only when a debugger is
  attached.
- **Members a real client refuses.** The environment deliberately does not
  answer for members that raise on a real client — answering where Roblox
  refuses is a tamper tell, and strictly worse than a missing member. See
  [ROBLOX_EMULATION.md](ROBLOX_EMULATION.md#finding-members-this-host-is-missing).
- **Datatypes that are not modelled.** `BrickColor`, `Content`, `Font` and
  `SecurityCapabilities` have no representation here, so properties typed with
  them stay absent rather than being faked.

---

## See also

- [DEBUGGER.md](DEBUGGER.md) — the `xdebug` surface, stepping, hooks and stealth.
- [ROBLOX_EMULATION.md](ROBLOX_EMULATION.md) — the DataModel, datatypes, and
  fidelity rules.
- [ENV_LOG.md](ENV_LOG.md) — `--envdump`, the call log.
- [SAMPLING.md](SAMPLING.md) — `--capture-sample` and `--capture-heap`.
