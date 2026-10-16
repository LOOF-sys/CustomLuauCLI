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
| `debug.getregistry()` | The Luau registry, as a stable view without the debugger's entries. |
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

For **every** routine `--executor` adds -- 149 names, each with what it does
here and what it is for when debugging -- see
[docs/EXECUTOR_ENVIRONMENT.md](docs/EXECUTOR_ENVIRONMENT.md);
[docs/EXECUTOR_API.md](docs/EXECUTOR_API.md) tags each REAL, MODELLED or STUB
with its history. Read them before trusting `crypt.*` or `lz4compress`, which
are not what their names suggest.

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
and Instances; per-line and per-instruction execution; individual VM operations,
including every conditional jump (`jcc`); and monitors for calls, global
accesses and errors — including errors a `pcall` would swallow; and timers
(`xdebug.connect("timer", cb, "clock"|"count", n)`) that stop the program every
`n` milliseconds or guest instructions, to end a run that never would. The call and
global monitors are decoded from the instruction stream, so they install nothing
in the debugged environment and still see `-O1` fastcalled and imported
accesses. Handlers run at full privilege and see true line numbers even under
`--spoof-lines`. Nothing of the debugger is visible to the program: `xdebug`
lives outside its environment, the debugger's objects are hidden from `getgc`
and `debug.getregistry()`, and `xdebug.hookfunc` hooks cannot be detected. See
[docs/DEBUGGER.md](docs/DEBUGGER.md) for every routine, what it does inside, and
its part in staying invisible.

### Symbolic execution

The debugger's `symbolic` table devirtualizes VM-based obfuscation. Tell it
where the VM keeps its registers (`symbolic.profile` finds them), and it follows
every value read from them through every Luau instruction natively, emitting the
instructions that contributed to each virtual write, each call into C, each
branch and each return — and it runs the branches the program does not take,
restoring the program's state exactly afterwards. Each thread gets its own
engine state and its own output table, and nothing reaches it
until a concrete event (a write to the VM's registers, a C call with a symbolic
argument, a symbolic branch) seals the history that led there. That history is
every register, table and buffer write behind each value the event used, each an
indexed entry (`R3[2]`, `T3[13][2]`) back to where the value began; entries
nothing refers to are freed by reference count as soon as they are replaced:

```lua
local VM = { sizecode = 3099, params = 0, vararg = true }   -- from symbolic.profiled()
symbolic.vcontext(1, { "container", register = 10, proto = VM, name = "Stk" },  -- its register file
                  { "global", "game" })                                      -- a global it uses
symbolic.vpc(1, { "register", 4, proto = VM })
symbolic.jcc(1, 3000, 1, 1)         -- explore untaken branches, the branches and handlers on them
symbolic.callbacks(1, 3000, 1, 1)   -- run every function handed to C (handlers, hooks), on its own thread
symbolic.accelerate(1, true)
xdebug.fend(function()        -- once, when the run is over
    local sources, assemblies = symbolic.decompile(1)   -- one program per thread
    for thread, source in sources do
        writefile("devirtualized." .. thread .. ".lua", source)
        writefile("devirtualized." .. thread .. ".asm", assemblies[thread])
    end
end)
```

`symbolic.decompile(LX)` is the virtual program as Luau, one per thread, each
rebuilt from that thread's output alone -- and, as its second result, the same
reconstructions as Luau assembly before they were decompiled
(`local sources, assemblies = symbolic.decompile(1)`).
A VM has no call depth: a block of 20 or more instructions the run did
twice or more is a function its copies call, the same block back to back split
by a jcc is a loop on that jcc, the side a jcc did not take, when explored, is
`if not (<what the jcc evaluated to>) then ... end`, and each probed callback
a function in the call that received it -- run on a thread of its own, as
Roblox runs an event handler, with the arguments `symbolic.callbacks`' callback
gives it. `symbolic.vmexit(LX)`/`vmenter(LX)` mark where the VM leaves virtual
operation for code that is not virtualized: every instruction there is output
as it runs, and nothing it writes is linked into history.
`tests/symbolic_ironbrew_runtime.cmake` devirtualizes an IronBrew 2
build of `tests/fixtures/symbolic_ironbrew_source.lua` this way.

Every routine names a **VM level** first: `LX` is 1 for the outermost VM. A
VM nested inside another -- an interpreter that is itself virtualized -- is
level 2: `symbolic.vcontext(2, ...)` declares its context, typically from
inside level 1's C-symbolic callback (`symbolic.csymcb(1, cb)`), which is
handed each event level 1 C-symbolizes -- its instructions as text and bytes,
the container and slot a vwrite wrote, and the exact history pathway its walk
took -- before that history is let go. Each level is its own engine,
with its own T-sym, events and output, so `symbolic.decompile(2)` is the inner
program alone. `symbolic.tsym_remove(LX, ...)` takes junk out of a level's
T-sym, `symbolic.tsym_reset(LX)` clears the calling thread's (for the next
nested VM on a clean slate), `symbolic.history_void(...)` voids what a walk
surfaces past one history index and `symbolic.history_forget(LX, ...)` ends a
walk's branch there, and `symbolic.options(LX, { tsym_transfers = n,
tsym_csymlimit = n })` with `symbolic.tsym_status(LX, ...)` bound how far a
T-symbol spreads. `xdebug.set_readonly_property(instance, member, value)` sets
any member, `xdebug.add_method` / `add_property` / `add_class` add members and
classes, `xdebug.fire_signal(signal, ...)` fires a signal at the scheduler's
next step where the engine sees its handlers, instance tracing makes an
operation on an Instance an event by what it does to the DataModel (C-symbolic
in `game`, SC-symbolic -- output but left out of `decompile` until something
depends on it or it reaches `game` -- out of it), and
`xdebug.interrupt(thread | nil, cb)` stops one thread or all of them, wherever
each stands, once the calling callback returns.

A C-symbolic entry is stored as its instruction's bytes and its symbol
information -- where it ran, which entries fed it, the virtual register and
value it moved; its disassembly is made from those bytes when it is read.
Memory is bounded: register history keeps 1.4 GB in memory, free slots
included, writes stored history through a 100 MB write buffer and reads it back
through a 100 MB region, the C-symbolic output the same (50 MB segments, the
oldest to disk in batches past 1.4 GB, then its index), and past
`--buffer-memory` / `--heap-memory` (1.4 GB each) buffers and the rest of the
Luau heap -- tables, strings, closures, the guest's and the debugger's -- are
views of a file, the newest `--buffer-write` / `--heap-write` (100 MB) and
`--buffer-readin` / `--heap-readin` (100 MB) more of them held in memory.
The guest keeps Luau's call limits exactly whatever the debugger runs on its
threads: the debugger's own frames and C calls are counted apart (and limited
at 65,535). Set `CUSTOM_LUAU_CRASHDUMP=<file>` to have a crash write a minidump
there.
The debugger's own Lua garbage is collected apart from the guest's before the
guest is re-entered, so a callback per event costs no memory and never moves
the guest's collector. See
[Symbolic execution in docs/DEBUGGER.md](docs/DEBUGGER.md#symbolic-execution-the-symbolic-table).

### Debugger lifecycle

`xdebug["end"](cb [, thread])` (alias `xdebug.onend`) calls `cb(ok, err,
thread)` when a thread ends -- returned, raised, or left suspended when the run
was over. `xdebug.fend(cb)` calls `cb(ok, reason)` once, when the whole run is
over, after the scheduler has run everything it had. `xdebug.fexit(reason)`
ends the run from anywhere: every thread stops where it stands, the `fend`
callbacks run, and the script is unloaded.

## Decompiler

`--decompile <file>` prints a Luau file (compiled first, with the usual
compile flags) or a bytecode file decompiled back to Luau, and exits:

```powershell
.\custom-luau.exe --decompile .\script.luau
.\custom-luau.exe --decompile .\client.bin --decompile-key 203   # Roblox client bytecode
```

The decompiler is an embedded C++ port of [Medal](THIRD_PARTY_NOTICES.md#medal-decompiler),
with these additions: a function whose control flow does not collapse into
structured statements falls back to a dispatcher (a state machine over its
blocks) instead of failing, with only the locals carried between blocks
hoisted, and spilled into a table past 150 of them; a shared tail is
duplicated when collapsing stalls; virtual exits give post-dominators to loops
that never return; register chains are coalesced so obfuscated code stays
under Luau's 200-local limit; generalized iteration (`__iter`) and closures
capturing loop variables survive the fallback; and a function that cannot be
lifted at all is a stub, not an error. `CUSTOM_LUAU_DECOMPILE_TRACE=1` prints
each function's graph as it is restructured, and
`CUSTOM_LUAU_DECOMPILE_DISABLE=dup,vexit,...` turns individual additions off to
compare against.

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

`xdebug.getaddress(value)` gives the matching object identity from a debugger
handler, so a value seen there joins against the addresses in `samples.jsonl`,
`frames-N.json` and `heap.jsonl`. (It used to be the guest-visible
`debug.addressof`; Roblox has no such function, so it was a fingerprint.)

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

The suite covers CLI parsing, Roblox emulation, RBXM/RBXMX loading, the environment logger, the native execution sampler, the executor UNC surface, the debugger's stop, hook, function-exit and initialisation paths, the debugger's invisibility to an attacking executor script, the symbolic engine (its API, exact rollback of explored branches, nested exploration, callback inspection, and devirtualization of an IronBrew 2 build), the debugger lifecycle (`end`, `fend`, `fexit`), hooking a function while it runs, real mode (`vmexit`/`vmenter`), and decompiled programs behaving like their originals.

## Third-party components

- Luau 0.731, fetched unless a local checkout is supplied
- Medal (MIT), ported to C++ in `src/decompiler/`

See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
