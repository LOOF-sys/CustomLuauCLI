# Custom Luau CLI 1.10.0

Custom Luau CLI is a C++20 host for Luau 0.731. It executes Luau, provides an offline Roblox-style compatibility environment, and instruments a run through the environment logger, the sampler and a scriptable debugger.

The Roblox and executor modes are local emulations. They do not attach to, inject into, or modify a Roblox client.

## Build

Requirements:

- Visual Studio 2022 with Desktop development with C++
- CMake 3.25 or newer
- Git when CMake needs to fetch Luau

From Developer PowerShell:

```powershell
cmake --preset vs2022-x64
cmake --build --preset vs2022-release
ctest --test-dir .\out\build\vs2022-x64 -C Release --output-on-failure
```

The Release executable is written to `out\build\vs2022-x64\Release\custom-luau.exe`. The private-VM tracer is pinned to Luau 0.731; a local checkout can be selected with `-DLUAU_SOURCE_DIR=C:\path\to\luau`.

## Basic use

```powershell
.\custom-luau.exe .\script.luau
.\custom-luau.exe -e "print('hello')"
.\custom-luau.exe --interactive
```

Use `--sandbox` for untrusted scripts. Reserve `--no-sandbox` for trusted input.

## Networking

HTTP is offline by default. `HttpService:GetAsync`, `HttpService:PostAsync`,
`HttpService:RequestAsync`, `game:HttpGet`, `game:HttpGetAsync`, and the
executor's `request` all answer from the emulator and touch no network, because
the scripts this host is built to run routinely fetch a remote payload the
moment they are allowed to.

`--online` sends those calls for real. Requests go out as `Roblox/WinInet`,
matching the User-Agent Roblox itself uses, unless the script sets its own
header.

```powershell
.\custom-luau.exe --executor --online .\script.luau
```

## Executor debug routines

`--executor` adds these to the UNC debug surface:

| Call | Result |
|---|---|
| `debug.getlocal(level, index)` | `name, value` for a named local, Lua 5.1 style. Unlike `debug.getstack`, which reads raw register slots, this answers only for locals that kept a debug name. |
| `debug.getlocals(level)` | Every local of a frame as a plain table of values plus `n`, each also keyed by name — the same shape `getupvalues`, `getconstants`, `getprotos` and `getstack` return, so a frame's locals can drive a call directly. |
| `debug.setlocal(level, index, value)` | Write a named local; returns the name written, or `nil` when there is no such local. |
| `debug.gethook()` | `hook, mask, count`. |
| `debug.sethook(hook, mask, count)` | Masks `l` (line), `c` (call), `r` (return), plus an instruction `count`. No arguments clears it. |
| `debug.getregistry()` | The Luau registry table. |
| `debug.setproto(func, index, replacement)` | **`--unsafe` only.** See below. |

Anywhere a level selects a frame — `debug.getlocal`, `debug.getlocals`,
`debug.setlocal`, `debug.getstack`, `debug.setstack`, alongside `debug.getinfo`,
which already did — the function running in that frame can be passed instead,
resolved to its innermost live invocation:

```lua
local function target()
    local alpha = 11
    print(debug.getlocal(target, 1))   --> alpha  11
    debug.setstack(target, 1, 77)      -- alpha is now 77
end
```

A function that has already returned has no frame, so `debug.getlocals` gives an
empty table (`n = 0`) — there are no values to give. The names it declares live
in its prototype and stay readable one at a time through `debug.getlocal`, which
returns the name with a `nil` value. `debug.getstack` and `debug.setstack` need
real register slots and so require a live frame outright.

Full reference, including the `sethook` caveat: [docs/DEBUGGER.md](docs/DEBUGGER.md#the-debug-library-additions).

For **every** global `--executor` adds -- all 104 of them, each tagged REAL,
MODELLED or STUB so you can tell a real implementation from a stub that only
exists to stop a nil call -- see
[docs/EXECUTOR_API.md](docs/EXECUTOR_API.md). Read it before trusting
`crypt.*` or `lz4compress`, which are not what their names suggest.

`debug.sethook` is emulated on the Luau VM's single-step callback, which has one
consequence worth knowing: `luau_execute` picks its stepping dispatch loop when
it is entered, so a hook starts firing at the next entry into the interpreter —
a `pcall`, a coroutine resume, or a scheduler resume — not on the next
instruction of the frame that called `sethook`. Any previously installed
single-step callback is chained, so setting a hook does not blind the env logger or
the debugger.

### The debugger

`--roblox` and `--executor` both carry a breakpoint, watchpoint and monitor
engine. `--debugger` names a **setup script** that runs once, before the debugged
program, and registers handlers with `xdebug.connect`:

```powershell
.\custom-luau.exe --debugger setup.luau --roblox local ReplicatedFirst target.luau
.\custom-luau.exe --executor --debugger setup.luau target.luau
```

```lua
-- setup.luau
xdebug.connect("watch", function(context, reason)
    print(reason, context.name, context.value)
    context.resume()
end, "config", "access")
```

Each handler is `function(context, reason, ...)`. `context` is a live, writable
view of the stopped frame — registers, locals, upvalues, constants, the running
env, the instruction — so writing through it changes what the program does next;
`reason` says what happened (`"read"`, `"write"`, `"call"`, `"step"`,
`"breakpoint"`, `"add"`, …). Control flow is `context.resume`, `context.step`,
`context.exit` (unwind this thread) and `context.fexit` (tear down the run).

Registrations cover read/write watchpoints on tables, locals, globals, buffers
and Instances; per-line and per-instruction execution; individual VM operations;
and monitors for calls, global accesses and errors — including errors a `pcall`
would swallow. The call and global monitors are decoded from the instruction
stream, so they install nothing in the debugged environment and still see `-O1`
fastcalled and imported accesses. Handlers run at full privilege and see true
line numbers even under `--spoof-lines`. See
[docs/DEBUGGER.md](docs/DEBUGGER.md) for the full API and `context` reference.

### `--unsafe` and `debug.setproto`

`debug.setproto(func, index, replacement)` rewrites one entry of a function's
child-prototype table — the table `debug.getproto` and `debug.getprotos` read —
and returns the prototype it displaced, so the swap can be undone:

```lua
local previous = debug.setproto(parent, 1, replacement)
-- parent's first inner function is now `replacement`
debug.setproto(parent, 1, previous)  -- and back
```

This is gated behind `--unsafe` because the parent's `CLOSURE` instructions
capture upvalues positionally for the prototype that was there at compile time.
A replacement with a different upvalue count is refused outright, since that
would have the VM read upvalues that do not exist; every other way of getting it
wrong is the caller's responsibility.

```powershell
.\custom-luau.exe --executor --unsafe .\script.luau
```

## Native execution sampling

`--capture-sample N` snapshots the running program every `N` interrupts, writing
the pc, stack depth, registers and active local names of each sampled frame to
`samples.jsonl` — with no Lua callback in the loop:

```powershell
.\custom-luau.exe --executor --capture-sample 50000 --capture-dir .\work .\sample.lua
```

Probing an obfuscated build from Lua means hooking whichever primitive that build
happens to lean on, which changes per build and, for the primitives worth
hooking, fires tens of millions of times — where the hook cost swamps what is
being measured. Sampling natively works the same on any build and costs nothing
on instructions it does not sample.

`debug.addressof(value)` gives the matching object identity from Lua, so a value
seen in a script joins against the addresses in `samples.jsonl`, `frames-N.json`
and `heap.jsonl`.

`--envdump` is the call-level counterpart: every call into the
environment -- `print`, `Instance.new`, `game:GetService`, everything the
environment exports -- goes to `log.txt` with its call site, arguments,
results and a running total, alongside every error raised under `pcall`
or `xpcall`.

See [docs/SAMPLING.md](docs/SAMPLING.md) for the sampler's record format and
[docs/ENV_LOG.md](docs/ENV_LOG.md) for the environment log.

## Task scheduler

`--roblox` and `--executor` run scripts on a cooperative scheduler modelled on
Roblox's. `task.wait`, `task.delay`, and `signal:Wait()` genuinely suspend the
calling coroutine and resume it on a later frame, `task.spawn` runs its thread
immediately and returns when that thread yields, `task.defer` runs at the end of
the resumption cycle, and `task.cancel` drops a scheduled thread. Every signal
connection runs on its own thread, so a handler that waits does not block the
code that fired the signal.

Waiting costs real time, as it does in Roblox: `task.wait(1)` takes a second.
Per-frame `RunService` signals are paced by `setfpscap`. `time()` and
`elapsedTime()` report seconds since the session started; `tick()` remains Unix
epoch seconds.

Threads are coroutines on one OS thread, which is how Roblox runs scripts.
Parallel Luau actors are not emulated, so `task.synchronize` and
`task.desynchronize` remain no-ops — this host has the single execution domain
those calls guarantee on arrival.

Every other field of `Luau::CompileOptions` has a flag too -- `--coverage`, `--type-info`, `--vector-lib`, `--vector-ctor`, `--vector-type`, `--vector-precision`, `--mutable-globals`, `--userdata-types`, `--disable-builtins` -- defaulting to `-O2 -g1`, matching what Roblox compiles with. See [COMPILATION.md](docs/COMPILATION.md), which also covers why the vector options are a trap here.

## Tests

```powershell
ctest --test-dir .\out\build\vs2022-x64 -C Release --output-on-failure
```

The suite covers CLI parsing, Roblox emulation, RBXM/RBXMX loading, the environment logger, the native execution sampler, the executor UNC surface, and the debugger's stop, hook, function-exit and initialisation paths.

## Third-party components

- Luau 0.731, fetched unless a local checkout is supplied

See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
