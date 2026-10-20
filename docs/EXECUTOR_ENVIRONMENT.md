# The `--executor` environment: every routine, and what it is for in debugging

`--executor` runs a script the way a Roblox exploit executor would: the offline
Roblox DataModel underneath, and on top of it the executor's own API — 149 names
a plain `--roblox` script cannot see, plus five standard functions replaced by
stealth versions. This page lists **every one of them**, what it actually does
here (each behaviour below was measured by calling it, not copied from a spec),
and how it is useful when you are debugging an obfuscated script.

Fidelity is tagged as in [EXECUTOR_API.md](EXECUTOR_API.md), which has the
longer history of each entry:

| tag | meaning |
|---|---|
| **REAL** | does the thing — touches the VM, the filesystem or real state |
| **MODELLED** | right shape, synthetic substance; correct for what has been measured |
| **STUB** | returns a fixed value so a call does not fail; carries no information |

```powershell
.\custom-luau.exe --executor script.lua                          # just run it
.\custom-luau.exe --debugger debug_env.luau --executor script.lua # run it under the debugger
```

The script is named `script`, with `Parent = nil`, and runs at thread identity
2. Its globals resolve through two tables: `getgenv()` (the executor's) and
`getrenv()` (the game's). With `--debugger`, the debugger gets the same surface
in its own environment — plus `xdebug` and `symbolic`, which the script never
sees (see [DEBUGGER.md](DEBUGGER.md), and its
[symbolic execution](DEBUGGER.md#symbolic-execution-the-symbolic-table) section).

- [How to look at the environment](#how-to-look-at-the-environment)
- [Environment and identity](#environment-and-identity)
- [Closures and hooking](#closures-and-hooking)
- [Metatables and readonly tables](#metatables-and-readonly-tables)
- [The debug library](#the-debug-library)
- [Instances and signals](#instances-and-signals)
- [Files](#files)
- [crypt, base64, lz4](#crypt-base64-lz4)
- [Network](#network)
- [Drawing, console, input, clipboard, misc](#drawing-console-input-clipboard-misc)
- [What differs inside the debugger](#what-differs-inside-the-debugger)
- [Known divergences from real executors](#known-divergences-from-real-executors)

## How to look at the environment

From a debugger setup or handler, `xdebug.getfenv()` is the script's whole
environment as one live table you can iterate:

```lua
for name, value in xdebug.getfenv() do print(name, typeof(value)) end
```

The list on this page is the difference between that under `--executor` and
under `--roblox`.

## Environment and identity

| routine | functionality | use in debugging |
|---|---|---|
| `getgenv()` | **REAL.** The executor's global table, shared by every chunk `loadstring` makes in the run. Distinct from `getrenv()`: a write to one is `nil` in the other. Writes replace the global even at call sites already compiled. | Where a loader parks state between stages (`getgenv().Key = ...`). Watch it with `xdebug.connect("watch", ...)` or read it from a handler. |
| `getrenv()` | **REAL.** The game's global table. `getrenv().print == print`. | Replacing a builtin for the script (`getrenv().print = f`) intercepts calls compiled before the replacement. |
| `getgc([includeTables])` | **REAL.** A heap walk: every live function and userdata (and tables with `true`) — several hundred objects for even a small script. Never returns the debugger's objects. | Reach closures that are only *reachable*, not on the stack — a VM's handler table, a decrypted chunk's function. Filter by `debug.info(f, "s")` or constants. |
| `getsenv(script)` | **MODELLED.** A table holding only `script`. | Not useful; there is no per-script environment here. |
| `getrunningscripts()`, `getscripts()` | **MODELLED.** `{ script }`. | — |
| `getloadedmodules()` | **MODELLED.** One freshly made `ModuleScript`. | — |
| `getcallingscript()` | **MODELLED.** The global `script`. | — |
| `getscriptclosure(s)`, `getscriptfunction(s)` | **REAL.** Compiles `s.Source` and returns the function (`nil, message` on a syntax error). | Get a callable copy of a script instance's code without running it. |
| `getinstances()` | **REAL.** Every instance in the DataModel. | Find GUI the script built (`TextLabel`s with a `Text` you are waiting for). |
| `getnilinstances()` | **REAL.** Instances whose `Parent` is nil, `script` included. | Find objects a script created and kept out of the tree. |
| `getthreadidentity()`, `getidentity()`, `getthreadcontext()` | **MODELLED.** The stored identity (2 by default). | Scripts branch on it; set it before they read it. |
| `setthreadidentity(n)`, `setidentity(n)`, `setthreadcontext(n)` | **MODELLED.** Stores `n`; gates nothing. | Satisfies an identity check; does not unlock API. |
| `identifyexecutor()`, `getexecutorname()` | **MODELLED.** Two returns: `"Potassium", "2.0"`. | The first thing a protector reads. Hook it to test how a script behaves for another executor name. |
| `gethwid()`, `get_hwid()` | **MODELLED.** 64 uppercase hex characters, stable within a run, new every run. | Sent to licence servers; see EXECUTOR_API.md for why it is per-run. |
| `gethui()` | **MODELLED.** `CoreGui`. | Where executor GUIs are parented. |
| `checkcaller()` | **STUB.** Always `true`. | Hooks commonly branch on it; it never says "the game called". |

`printidentity()` (prints `Current identity is 2`) exists in both modes.

## Closures and hooking

| routine | functionality | use in debugging |
|---|---|---|
| `hookfunction(f, hook)`, `replaceclosure(f, hook)` | **REAL.** Replaces `f` **in place** (every reference to it runs `hook`) and returns a copy that still runs the original. A Lua `f` is pointed at a shared trampoline prototype; a C `f`'s entry point is swapped. A frame of `f` that is running when it is hooked -- or a C `f` suspended in a yield, e.g. a coroutine inside `pcall` when `pcall` is hooked -- finishes as the original; only later calls run `hook`. Hooking a function the debugger hooked stacks on top of it. The hook record belongs to the closure, not its address: a hooked function that is collected takes its record with it. | The script's own hooks. For **your** hooks use `xdebug.hookfunc` (below), which the script cannot detect. |
| `restorefunction(f)`, `restoreclosure(f)` | **REAL.** Undoes a hook; returns `nil` whether or not one was there. A guest cannot undo the debugger's hook. Only a function that is still hooked, by that record, is written back (security, 2026-10-19: a closure at a collected target's address used to get the dead one's prototype). | — |
| `hookmetamethod(object, name, f)` | **REAL.** Swaps `getrawmetatable(object)[name]` and returns the old value. | The script hooking `__namecall`/`__index` on `game` — a common anti-tamper and a common feature. |
| `newcclosure(f)` | **REAL.** A C closure forwarding to `f`; `iscclosure` is true for it. | Scripts wrap hooks in it so they look native. |
| `clonefunction(f)` | **REAL.** A distinct copy (`~= f`) sharing `f`'s code — and its environment; a C clone keeps the same native pointer, so the env log still names it. A hooked `f`'s clone keeps the hook. | — |
| `iscclosure(f)`, `islclosure(f)` | **REAL.** Closure-kind tests; `false` for non-functions. | — |
| `isexecutorclosure(f)`, `checkclosure(f)`, `isourclosure(f)` | **MODELLED.** True for every function except the native `print` (so `warn`, `loadstring`, `game.Destroy` and your own functions alike). | A script asking "is this mine" gets yes for nearly everything. |
| `getnamecallmethod()` | **REAL.** The method a `__namecall` handler is dispatching; `nil` elsewhere. | Inside a `__namecall` hook: which method was called. |
| `setnamecallmethod(name)` | **REAL.** Redirects the in-flight dispatch. | — |

Each alias is a separate function object (`replaceclosure ~= hookfunction`,
`http.request ~= request`, `toclipboard ~= setclipboard`).

## Metatables and readonly tables

| routine | functionality | use in debugging |
|---|---|---|
| `getrawmetatable(v)` | **REAL.** The metatable, ignoring `__metatable` (`getrawmetatable(game).__metatable` is `"The metatable is locked"`). | The way to `game`'s `__index`/`__newindex`/`__namecall` — `xdebug.hookfunc(getrawmetatable(game).__newindex, ...)` sees every property write. |
| `setrawmetatable(v, mt)` | **REAL.** Sets it, ignoring `__metatable`. A userdata cannot be given a host type's metatable it does not already have (`setrawmetatable cannot give a userdata another type's metatable`): the host reads a userdata's payload as the type its metatable names. | — |
| `isreadonly(t)` | **REAL.** Luau's readonly flag; `false` for non-tables. | Libraries are frozen; a script freezes its own tables. |
| `setreadonly(t, on)` | **REAL.** Sets/clears it. | Unfreeze a table to patch it (from the debugger, `xdebug.getfenv()` already writes through frozen tables). |

## The debug library

`--executor` extends `debug` to twenty routines. `debug.info`, `debug.getinfo`,
`debug.traceback`, `getfenv` and `setfenv` are **replaced by stealth versions**:
they skip the debugger's hook frames, answer for a hooked function as if it
were the original, and call the stock function in their own frame (so they hit
the call-depth limit exactly where stock does).

| routine | functionality | use in debugging |
|---|---|---|
| `debug.info(level\|f, what)`, `debug.getinfo(level\|f [, what])` | **REAL (stealth).** Roblox-shaped frame/function info. | A VM's `debug.info(1, "l")` line checks see the original lines. |
| `debug.traceback([msg [, level]])` | **REAL (stealth).** Rebuilt without machinery frames. | Error-message checks see a clean stack. |
| `getfenv(level\|f)`, `setfenv(level\|f, t)` | **REAL (stealth).** Hooked functions answer for the original's environment. | Loaders `setfenv` decrypted chunks into a custom environment — read it with `getfenv(f)` from a handler. |
| `debug.getlocal(level\|f, i)` | **REAL.** `name, value` of a named local (`-g2`, which `--executor` compiles with). | Under `symbolic`, reading a symbolized register this way carries its symbol ([T-sym](DEBUGGER.md#the-debug-library-is-not-a-way-around-it)). |
| `debug.getlocals(level\|f)` | **REAL.** The frame's local *values*, positionally, plus `n`, plus each keyed by name (`l.n`, `l[1]`, `l.x`). A finished function: `{ n = 0 }`. | Read a VM frame's state in one call. |
| `debug.setlocal(level\|f, i, v)` | **REAL.** Writes a named local; returns its name. Not visible to code the optimiser already reasoned about at `-O2`. | Under `symbolic`, writing a symbolized register this way is a concrete event ([C-sym](DEBUGGER.md#the-debug-library-is-not-a-way-around-it)). |
| `debug.getstack(level\|f [, i])` | **REAL.** Raw register slots, named or not. | The VM's unnamed temporaries. |
| `debug.setstack(level\|f, i, v)` | **REAL.** Writes a register slot of a Lua frame (`debug.setstack level is not a Lua function` for a C function's frame, whose slots C code reads back unchecked). | — |
| `debug.getupvalue(f, i)`, `debug.getupvalues(f)` | **REAL.** Upvalue *values* (not `name, value`). | A VM closure's upvalues are its instruction tables, constant pools and environment. Under `symbolic`, a symbolized upvalue read this way carries its symbol. |
| `debug.setupvalue(f, i, v)` | **REAL.** Writes one of a Lua function's; a constant upvalue `-O2` folded into the code is unaffected. A C function's are refused (`debug.setupvalue expects a Lua function`). | Under `symbolic`, writing a symbolized upvalue this way is a concrete event ([C-sym](DEBUGGER.md#the-debug-library-is-not-a-way-around-it)). |
| `debug.getconstant(f, i)`, `debug.getconstants(f)` | **REAL.** The prototype's constants. | Fingerprint a function by its constants; find a VM's opcode strings. |
| `debug.setconstant(f, i, v)` | **REAL.** Rewrites one (`"konst"` → `"changed"` takes effect). The value must be of the constant's own type (`debug.setconstant expects a string for constant 1, got number`), and a function constant cannot be replaced: the VM trusts a constant's type unchecked. | — |
| `debug.getproto(f, i)`, `debug.getprotos(f)` | **REAL.** Child prototypes, as functions. | Walk a chunk's nested functions. |
| `debug.setproto(f, i, p)` | **REAL, `--unsafe` only** (always allowed in a debugger handler). Replaces a child prototype; refuses a different upvalue count. | — |
| `debug.getregistry()` | **REAL.** A stable view of the registry without the debugger's entries; writes carry through -- except to the host's own entries (a light-userdata key or value, a `__customluau*` / `CustomLuau.*` key), which keep their values. | — |
| `debug.gethook()`, `debug.sethook([f, mask, count])` | **REAL.** Lua-5.1-style hooks over the single-step callback; starts at the next interpreter entry. | Prefer the debugger: it covers the first instruction and the script cannot see it. |

## Instances and signals

| routine | functionality | use in debugging |
|---|---|---|
| `cloneref(i)` | **REAL.** A distinct reference to the same instance (`cloneref(game) ~= game`). | — |
| `compareinstances(a, b)` | **REAL.** Same underlying instance, through any `cloneref`s. | — |
| `gethiddenproperty(i, p)` | **MODELLED.** `i[p], true`. | — |
| `sethiddenproperty(i, p, v)` | **MODELLED.** `i[p] = v`. | — |
| `isscriptable(i, p)` | **STUB.** `true`, except `"size_xml"`. | — |
| `setscriptable(i, p, on)` | **MODELLED.** Returns `true`; changes nothing. | — |
| `getcallbackvalue(i, p)` | **MODELLED.** The function bound to a callback member (`OnInvoke`, `OnServerInvoke`, `ProcessReceipt`...), or `nil`. | Reach a callback a normal read refuses. |
| `getconnections(signal)` | **MODELLED.** One fabricated connection (`Enabled`, `Function`, `Thread`, no-op `Fire`/`Disconnect`/...). Not connected to anything. | — |
| `firesignal(signal, ...)` | **REAL.** Runs every handler with the arguments. | Drive a script's event handlers by hand (a GUI button's click). |
| `fireclickdetector(d)`, `fireproximityprompt(p)` | **MODELLED.** Accepted; fire nothing. | — |

## Files

The script's filesystem is **virtual**: in memory, gone at exit. Paths may not
escape it. Inside a debugger handler the same routines use real files under
`./workspace` instead (see [DEBUGGER.md](DEBUGGER.md#files-the-workspace-folder)).

| routine | functionality |
|---|---|
| `readfile(p)` | **REAL.** Contents; raises `virtual file does not exist`. |
| `writefile(p, s)` | **REAL.** Creates/replaces, with parent folders. |
| `appendfile(p, s)` | **REAL.** Appends; creates when missing. |
| `isfile(p)`, `isfolder(p)` | **REAL.** |
| `makefolder(p)`, `delfolder(p)`, `delfile(p)` | **REAL.** Deleting something absent is silent. |
| `listfiles(p)` | **REAL.** Paths in the folder. |
| `loadfile(p)` | **REAL.** Compiles; `nil, message` on error. |
| `dofile(p)` | **REAL.** Compiles and runs, returning its results. |
| `getcustomasset(p)` | **REAL.** `rbxasset://virtual/<p>` for an existing file. |

**In debugging:** a loader that caches its decrypted payload with `writefile`
leaves it in the virtual filesystem — read it from a handler with the guest's
`readfile` (`xdebug.getfenv().readfile(path)`) and save it for real with the
debugger's own `writefile`.

## crypt, base64, lz4

**None of `crypt` is cryptography.** Scripts call it; it keeps them running.

| routine | functionality |
|---|---|
| `crypt.encrypt(data, key [, iv])` | **MODELLED.** Returns base64 of `data` (the key is ignored) and an IV: the one given, or 16 random bytes base64-encoded. |
| `crypt.decrypt(data, ...)` | **MODELLED.** Base64 decode. |
| `crypt.hash(s [, algorithm])` | **MODELLED.** A deterministic 64-hex-character digest that is **not** SHA-256 or any standard algorithm. |
| `crypt.generatebytes(n)` | **REAL.** `n` random bytes, base64. |
| `crypt.generatekey()` | **REAL.** 32 random bytes, base64. |
| `crypt.base64encode`, `crypt.base64_encode`, `crypt.base64.encode`, `base64.encode`, `base64_encode` | **REAL.** Base64. |
| `crypt.base64decode`, `crypt.base64_decode`, `crypt.base64.decode`, `base64.decode`, `base64_decode` | **REAL.** Base64 decode. |
| `lz4compress(s)`, `lz4decompress(s)` | **STUB.** Return `s` unchanged. |

**In debugging:** a protector that verifies a digest against a known value will
fail here — hook `crypt.hash` from the debugger to answer what it expects.

## Network

| routine | functionality |
|---|---|
| `request(t)`, `http_request(t)`, `http.request(t)` | **REAL with `--online`; synthetic without.** Needs `t.Url` (raises `request requires a Url`). Offline it **succeeds**: `{ Success = true, StatusCode = 200, StatusMessage = "OK", Headers = {...}, Body = '{"user-agent":"...","offline":true}' }`. |
| `WebSocket.connect(url)` | **MODELLED.** An object with `Send`, `Close`, `OnMessage`, `OnClose`; nothing is dialled. |

**In debugging:** hook `request` (or watch it with `connect("monitor", cb,
"calls", request)`) to see what a loader fetches and to hand it the payload
yourself. `xdebug.useragent` and `xdebug.setrequestform` change what a real
request looks like.

## Drawing, console, input, clipboard, misc

| routine | functionality |
|---|---|
| `Drawing.new(kind)` | **MODELLED.** A table with `Type`, `Visible`, `Destroy`, `Remove`; draws nothing. `Drawing.Fonts` = `{ UI = 0, System = 1, Plex = 2, Monospace = 3 }`. |
| `isrenderobj(t)` | **MODELLED.** True for a `Drawing.new` object. |
| `getrenderproperty(o, p)`, `setrenderproperty(o, p, v)` | **MODELLED.** Field read/write. |
| `cleardrawcache()` | **STUB.** |
| `rconsoleprint`, `consoleprint`, `rconsolecreate`, `consolecreate`, `rconsoleclear`, `consoleclear`, `rconsoledestroy`, `consoledestroy`, `rconsolesettitle`, `rconsolename`, `consolesettitle` | **STUB.** Print nothing — use `print`. |
| `rconsoleinput`, `consoleinput` | **STUB.** Return `""`. |
| `mouse1click`, `mouse1press`, `mouse1release`, `mouse2click`, `mouse2press`, `mouse2release`, `mousemoveabs`, `mousemoverel`, `mousescroll` | **STUB.** |
| `setclipboard`, `toclipboard`, `setrbxclipboard` | **MODELLED.** Record the value; no system clipboard. |
| `queue_on_teleport`, `queueonteleport` | **MODELLED.** Store the source; nothing replays it. |
| `setfpscap(n)` | **MODELLED.** Records the cap. |
| `isrbxactive()`, `isgameactive()` | **STUB.** `false`. |
| `messagebox(...)` | **STUB.** `0`. |
| `cache.invalidate(o)`, `cache.iscached(o)`, `cache.replace(a, b)` | **MODELLED/STUB.** A set of invalidated objects; `replace` does nothing. |

## What differs inside the debugger

The debugger's environment is a deep copy of this surface (so the script's hooks
never reach the debugger), with these differences:

| routine | in a debugger handler |
|---|---|
| `debug.info`, `debug.getinfo`, `debug.traceback`, `debug.getconstants`... | stock behaviour: hook frames and the real hooked prototype are visible to you |
| `readfile`, `writefile`, `appendfile`, `isfile`, `isfolder`, `makefolder`, `delfile`, `delfolder`, `listfiles` | real files under `./workspace` |
| `debug.setproto` | allowed without `--unsafe` |
| (added) `xdebug.hookfunc(f, hook)` | `hookfunction`, concealed from the script — use this for your own hooks |
| (added) `xdebug.restorefunc`, `xdebug.ishooked`, `xdebug.isdbghooked` | undo / ask about hooks |
| (added) `xdebug.secure_call(levels, f, ...)` | call `f` with frames hidden from the script's stack walks |
| (added) `xdebug.getaddress(v)` | object identity as an address |
| (added) `xdebug.lock`, `unlock`, `islocked` | turn-taking between debugging threads |
| (added) `symbolic.*` | the symbolic-execution engine |

## Known divergences from real executors

Found while writing this page by running every routine; recorded so nobody
mistakes them for features:

- **`debug.info(f, "s")` on a function the *script* hooked with
  `hookfunction` reports `"hooktrampoline"`** — the shared trampoline's chunk
  name. On a real executor the hooked closure reports the hook's own source. A
  script that hooks one of its own Lua functions and then inspects it can tell.
  (`xdebug.hookfunc` is not affected: it conceals.)
- `crypt.encrypt` with no IV returned the base64 data a second time as its IV,
  because it tested argument 3 after pushing its result there; fixed on
  2026-10-10 — it now returns a random IV, as documented.
- `isexecutorclosure` is true for game functions such as `loadstring`.
