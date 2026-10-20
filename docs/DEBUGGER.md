# The executor debugger

A breakpoint, watchpoint, and monitor engine for `--executor` and `--roblox`.
The `--debugger` script is a one-shot **setup** program: it runs once, before
the debugged program (the *guest*), and registers handlers with
`xdebug.connect`. Each handler is a `function(context, reason, ...)` invoked when
its event fires, and drives execution with `context.resume()` / `context.step()`
/ `context.exit()` / `context.fexit()`.

```powershell
.\custom-luau.exe --debugger setup.luau --roblox local ReplicatedFirst target.luau
.\custom-luau.exe --executor --debugger setup.luau target.luau
```

`--debugger` requires a setup script. Everything the engine exposes lives on two
names in the debugger's own environment: `xdebug` (this page) and `symbolic`,
the symbolic-execution engine ([Symbolic execution](#symbolic-execution-the-symbolic-table)). The executor surface
the debugger and the guest both have is listed routine by routine in
[EXECUTOR_ENVIRONMENT.md](EXECUTOR_ENVIRONMENT.md).

**The guest can never see it, in any mode.** `xdebug` is not a global: the table
is held in the Lua *registry* and is placed into the debugger's callback
environment explicitly. The setup script, its handlers, and the hooks they
create get it; the program being debugged does not.

The registry alone was not enough, and for a long time this section said it
was. An executor script HAS `debug.getregistry()` and `getgc()`, and with them
it could read the `xdebug` table -- and call `xdebug.connect` -- in every
`--executor` run, find the setup script's closures by their source name, and
count the debugger's objects. Everything the debugger allocates now goes into a
dedicated Luau memory category; `getgc` skips it and `debug.getregistry()`
returns a view of the registry without it. See [Invisibility](#invisibility)
for the whole list, and `tests/debugger_stealth_runtime.cmake` for the attacker
that checks it.

This was not always true. `xdebug` used to be installed with `lua_setglobal`, and
under `--executor` the guest shared that environment -- so the whole debugger API
sat in the globals of the program under inspection. Two things were wrong with
it, and both are the same mistake:

- A guest could **read and call** the debugger's own surface: hook functions,
  unlock what the host locked, inspect the thing inspecting it. A program that
  can reach the observer can disarm it.
- No real Roblox client has a global named `xdebug`, so its mere presence was a
  one-index tamper tell for any sample that bothers to look.

A debugger whose purpose is to watch a program that must not know it is there
cannot advertise itself in that program's environment, and there is no mode in
which doing so is the right default. `--roblox` is no longer the way to hide the
tooling; it is hidden everywhere.

The two environments are separate in the other direction too: the debugger's is
a *snapshot* taken when the session starts, so a guest that replaces `print` or
clears a library does not change what the debugger sees. See
[Hooking](#hooking).

- [Setup and lifecycle](#setup-and-lifecycle)
- [connect and disconnect](#connect-and-disconnect), and [Timers](#timers)
- [The context](#the-context)
- [Control flow](#control-flow)
- [Threads](#threads)
- [The environment, hooks, and concealment](#the-scripts-environment-hooks-and-ordering)
- [Invisibility](#invisibility)
- [The `xdebug` surface](#the-xdebug-surface), and
  [every routine in full](#every-routine-in-the-debugger-environment-in-full)
- [The `debug` library additions](#the-debug-library-additions)
- [Symbolic execution: the `symbolic` table](#symbolic-execution-the-symbolic-table) — the devirtualization engine, in full

## Setup and lifecycle

The setup script runs **once**, on the first instruction of the guest, before
the guest has done anything. It runs at debugger elevation -- so `hookfunc` and
the rest of the surface behave as the operator's, transparent to the guest --
and its whole job is to register handlers:

```lua
-- setup.luau
xdebug.connect("execution", function(context, reason)
    print(reason, context.line)
    context.resume()
end, "line")
```

There is no per-stop callback and no `init` event: the setup script is not
re-entered. Handlers it registers fire on their own, each with its own callback.

## connect and disconnect

```lua
local registration = xdebug.connect(kind, callback, ...)
xdebug.disconnect(registration)   -- returns true if it was found
```

`connect` returns an opaque registration handle; `disconnect` takes it back.
`callback` is `function(context, reason, ...)`.

| Call | Fires on | `reason` |
|---|---|---|
| `connect("watch", cb, name, "read"\|"write"\|"access"[, fn\|level])` | a read/write/both of the named variable, table, global or buffer | `"read"` / `"write"` |
| `connect("execution", cb, "line")` | every line | `"breakpoint"` |
| `connect("execution", cb, "instruction")` | every instruction | `"step"` |
| `connect("operation", cb, op[, fn\|level][, ...])` | the VM operation `op` (e.g. `"add"`, `"sub"`, `"concat"`, `"index"`, `"eq"`); extra args forward to the callback | the operation name |
| `connect("monitor", cb, "calls"[, ...fns])` | a call to any listed function, or every environment function if none is listed | `"call"` |
| `connect("monitor", cb, "globals", "invalid"\|"baseglobals"\|"nested"[, ...names])` | a global read: `"invalid"` = reads resolving to nil, `"baseglobals"` = every global read, `"nested"` = also members of global tables | `"read"` |
| `connect("monitor", cb, "error")` | any error, including one a `pcall` would swallow | `"error"` |
| `connect("timer", cb, "clock"\|"count", amount)` | every `amount` milliseconds, or every `amount` guest instructions, after everything else for the instruction — see [Timers](#timers) | `"timer"` |

The `watch` and `operation` target may be restricted to a single function (by
identity) or a stack level; omit it for the whole environment. `monitor calls`
and `monitor globals` are decoded straight from the instruction stream
(`CALL`, `NAMECALL`, `GETGLOBAL`, `GETIMPORT`), so nothing is installed in the
guest.

`monitor calls` reports method calls as well as plain ones.

A method call is a call: `obj:Method(x)` invokes the same function `obj.Method`
hands back, with the receiver passed as the first argument, so it is reported
the same way -- one `"call"` event either way, with a flag for how it was
written at the call site.

| field | meaning |
|---|---|
| `context.callee` | the function being called |
| `context.calleename` | its own name, as `debug.info` reports it (`new`) |
| `context.calleepath` | the path the environment knows it by (`Instance.new`) |
| `context.args` | the arguments in order; for a method call `args[1]` is the receiver |
| `context.namecall` | `true` if written `obj:Method()`, `false` if `f(...)` |

So a registration naming one function matches both call forms:
`connect("monitor", cb, "calls", game.Destroy)` fires for `game.Destroy(game)`
and for `game:Destroy()` alike. `calleepath` is what separates the three
different `new` functions -- `Instance.new`, `UDim2.new` and `Vector3.new` all
report `calleename == "new"`.

`"all"` means the environment's own functions, not the guest's Lua closures: a
program calling its own code is not an environment interaction. A loop calling a
local function a thousand times therefore reports nothing, while a loop calling
`tostring` reports a thousand times. Name a function explicitly to watch a guest
closure.

**Calls the debugger itself makes are not reported.** A call whose caller is a
debugger-environment closure is the operator's own traffic, not the program's.
But a guest function *invoked by* the debugger is still the program: it is
stepped, and everything it touches is reported, because by then the running
closure is the guest's. So `xdebug.getfenv().someGuestFunction()` from a handler
logs nothing for the call itself and everything for what it goes on to do.
Stops may therefore nest, up to a fixed depth, after which further stops are
skipped rather than recursing.
Debugger-environment functions are disallowed as `monitor calls` targets and
raise. A library function reached from the setup's own environment -- `rawlen`,
`math.floor` -- is the debugger's **copy** of the guest's (see
[isolation](#the-executor-surface-as-the-debugger-sees-it)); naming it registers the guest's
original, which is what the guest calls. (It used to register the copy, which
nothing ever calls, so the monitor silently never fired.)

Because they read the instruction stream, they can only see what the compiler
actually emitted -- and at the default optimization level a call to a library
builtin is lowered to a *fastcall* that runs it inline, with no `CALL`
instruction, no frame and no dispatch through the closure, for as long as the
environment is `safeenv` (unmodified). The debugger compiles the guest exactly
as without it and leaves `safeenv` alone. Instead, when a `monitor calls`
registration would match a builtin (it names it, or names nothing) or a hook the
debugger installed is on it, **that one FASTCALL is made to bail** into the
ordinary `GETIMPORT`+`CALL` the compiler emitted after it: the call is reported
like any other, with `callee` and editable `args` (and `skip` works), and the
hook runs. The frames of a call made to bail are left out of the guest's
call-frame count, since the inline call had none (see
[Call limits](#call-limits-the-hosts-frames-are-left-out)). A builtin nothing
watches or hooks runs inline as it would without the debugger; one the debugger
cannot resolve to a function is still reported to an all-functions monitor,
after it ran, with `builtin = true` and no callee. Constant folding is
untouched, so an operation that the compiler evaluated outright -- `1 + 2` --
still has no instruction to stop on.

### Timers

```lua
local registration = xdebug.connect("timer", callback, "clock", milliseconds)
local registration = xdebug.connect("timer", callback, "count", instructions)
```

A timer fires on its own schedule rather than on something the program does:
`"count"` after every `instructions` guest instructions, `"clock"` every
`milliseconds` of wall time. It exists for runs that would not end on their own
— an infinite loop, an anti-tamper spin, a VM stuck on a fixed point — so the run
can be ended and what was collected (a [symbolic](#symbolic-execution-the-symbolic-table)
listing, a log) still written:

```lua
xdebug.connect("timer", function(context)
    context.fexit(string.format("stopped after %d instructions", context.instructions))
end, "count", 100e6)
```

When it fires:

- **On the instruction running at that moment**, as a stop like any other: the
  handler gets a full [context](#the-context) (line, function, registers,
  locals) and the same [control](#control-flow) methods, `fexit` included.
- **Last.** A timer is checked only after every other event for that
  instruction has been delivered and has completed: every registration's
  handler has run, and any `symbolic.jcc` or `autojcc` exploration of it has
  finished. A timer handler never interrupts another handler and never sees half
  of an instruction's events.
- **On guest instructions only.** Handler code, hook bodies and other debugger
  code, instructions run on an exploration, and time inside C functions do not
  count. `"count"` is the guest's own instruction count. A `"clock"` timer reads
  the clock every 64 guest instructions, so it cannot fire while the guest runs
  none — asleep in `task.wait`, or inside one long C call — and fires on the
  first instruction after.
- **Periodically.** Both kinds restart when they fire: `"count"` counts from
  zero again, `"clock"` measures from the moment it fired (so the handler's own
  time counts toward the next period). A timer keeps firing until
  `xdebug.disconnect(registration)`.
- **Across every thread.** Like every registration (see [Threads](#threads)),
  a timer is every thread's: every guest thread's instructions count toward one
  shared period, and it fires on whichever thread is running. Registering one
  turns single-stepping on for every thread, since it is checked from the step
  hook.

| context field | meaning |
|---|---|
| `event`, `kind` | `"timer"` (also the callback's `reason`) |
| `mode`, `name` | `"clock"` or `"count"` |
| `amount` | the period it was registered with |
| `elapsed` | milliseconds since it last fired, or since it was registered |
| `instructions` | guest instructions counted over the same span |
| `hits` | how many times it has fired, this time included |

Arguments are checked: `xdebug.connect timer: expected 'clock' or 'count'`,
`xdebug.connect timer: the milliseconds must be greater than 0`,
`xdebug.connect timer: the instruction count must be greater than 0`.
`tests/symbolic_timer_runtime.cmake` stops an endless guest with each kind and
checks the symbolic listing is still written.

## Operation names

The full set `connect("operation", cb, op)` accepts:

```
add  sub  mul  div  idiv  mod  pow  unm  len  concat  not  and  or
index  newindex  namecall
eq  lt  le  noteq  notlt  notle  if  ifnot  eqk
jcc  symjcc
```

`jcc` and `symjcc` are not opcodes: `jcc` fires on **every** conditional change
of control flow — the fifteen jump forms above, `FORNPREP`/`FORNLOOP`,
`FORGLOOP` and `CMPPROTO` — and `symjcc` only on those whose condition is a value
the [symbolic engine](#symbolic-execution-the-symbolic-table) is tracking (the virtual program's own
branches, not the VM's dispatch). Both stops carry `context.jcc =
{ pc, target, fallthrough, taken, symbolic }`, where `taken` is the outcome the
jump is about to have (absent when a metamethod or a generator decides it), and
a handler may call `symbolic.jcc(LX, limit)` to run the other side first.

### The branch names are inverted relative to the source

Luau emits the branch that **skips** the body, so the opcode is usually the
negation of what the source says. Measured -- each row is one statement, and the
named operation is the only one that fired:

| Source | Fires |
|---|---|
| `if a < b then` | `notlt` |
| `if a <= b then` | `notle` |
| `if a == b then` | `noteq` |
| `if a ~= b then` | `eq` |
| `if x then` | `ifnot` |
| `if not x then` | `if` |
| `if s == "lit" then` | `eqk` |

In that test `lt` and `le` fired **zero** times. So a high `notle` count does not
mean the program is full of `not (a <= b)` -- it means it is full of `if a <= b`.
Reading it the other way inverts the sense of every branch.

The four `JUMPXEQK*` forms share the single name `eqk`, because what differs
between them is the constant's type rather than the operation; see the `aux`
decoding above, which is **not** uniform across those four.

## The context

The first callback argument is `context`, a live, **writable** view of the
stopped frame. Writing through it reaches the running guest -- rewriting
`context.value` on a write watch changes what is stored, and `context.setlocal`
changes a live local.

| Field | What |
|---|---|
| `line`, `source`, `func`, `what` | where the stop is, `-1` line when unknown |
| `event`, `kind`, `name`, `hits`, `id` | the reason, and the registration that fired |
| `value`, `old`, `key`, `target` | the value being written, the previous one, the member touched, the table (per kind) |
| `constants` | the stopped prototype's constants (writable) |
| `instruction` | the raw instruction word |
| `a`, `b`, `c` | the instruction's A, B and C operand bytes |
| `aux` | the following AUX word, only on two-word instructions, else `nil` |
| `env` | the running closure's environment (writable) |
| `fn`, `stacklevel`, `depth` | the stopped function, the level raw `debug.info` needs for it, its absolute depth |
| `frames`, `locals`, `upvalues`, `registers` | the frame, numbered from the stopped frame; each local names its register and each register the local it holds (see [Locals and registers](#locals-and-registers)) |
| `getlocals(fn)`, `setlocal(fn, i, v)` | read/write locals, live or from a prototype |
| `globals`, `registry`, `thread`, `traceback`, `report` | the surrounding state; `report` is what the last `resume(t)` passed |
| `callee`, `calleename`, `calleepath`, `args`, `namecall` | call stops |
| `jcc` | `jcc`/`symjcc` operation stops |
| `mode`, `amount`, `elapsed`, `instructions` | timer stops |

Every field, with its exact meaning, is in
[The context's fields](#the-contexts-fields).

Child prototypes are reachable as `debug.getprotos(context.fn)`.

### Decoding `a`, `b`, `c` and `aux`

These are the **raw operand bytes**, not resolved values, because what they mean
depends on the opcode -- resolving them here would mean guessing which forms a
caller cares about, and a wrong guess is invisible. Read the opcode first with
`context.instruction % 256`, then:

| Opcode | Form | Where the key is |
|---|---|---|
| `LOP_GETTABLE` / `LOP_SETTABLE` | `R[B][R[C]]` | register `C` |
| `LOP_GETTABLEN` / `LOP_SETTABLEN` | `R[B][C+1]` | the operand itself, **plus one** |
| `LOP_GETTABLEKS` / `LOP_SETTABLEKS` | `R[B][K[aux]]` | constant `aux`; `C` is unused |

Applying the `SETTABLEN` rule to a `KS` instruction yields small, stable,
entirely plausible integers -- an observed `c` of 165 reads as "key 166" for a
write whose real key was a string. Nothing raises and nothing is `nil`.

Two further traps, both of which have cost real time here:

* **`registers` and `constants` are 1-based, and their entries are records.**
  Register `N` is `registers[N + 1]` (its `register` field is `N`), and the
  value is its `value` field.
  Indexing with the raw operand returns an unrelated entry rather than an error.
* **The watch fires *before* the instruction executes.** On a write that is what
  you want -- `R[a]` already holds the value about to be stored. On a **read**
  it is not: `R[a]` is the destination and still holds whatever was there
  before, so reconstruct the loaded value from the table and key instead.

The four `JUMPXEQK*` forms all put the negation flag in **bit 31** of `aux`, but
they do **not** all carry a constant index, and reading them as if they did
yields a real constant that has nothing to do with the comparison:

| Opcode | Low bits of `aux` |
|---|---|
| `LOP_JUMPXEQKN`, `LOP_JUMPXEQKS` | constant index, low **24** bits -- resolve against `constants` |
| `LOP_JUMPXEQKB` | the boolean **value itself**, low **1** bit -- there is no index |
| `LOP_JUMPXEQKNIL` | nothing; the comparand is `nil` |

Observed: a `JUMPXEQKB` with `aux = 0x80000001` resolved as an index gives
`constants[2]`, which in one test was the string `"print"` -- a plausible value,
from a real constant, with no connection to the branch being taken.

### `context.locals` is not `debug.getlocals`

They return **different shapes**, and assuming the second when you have the
first reads as "this program has no local debug info":

| | Shape |
|---|---|
| `context.locals`, `context.getlocals(level)` | an **array of records**: `name`, `index`, `register`, `level`, `depth`, `value`, `live` |
| `debug.getlocals(level or fn)` | the values, plus `n`, **also keyed by name** |

So a context local is `ctx.locals[i].name` and `ctx.locals[i].__value` -- not
`ctx.locals[name]`. Iterating the context form with `pairs` and printing the key
gives `1, 2, 3, ...` and printing the entry gives a table address, neither of
which is an error and both of which look like missing names.

`context.getlocals(n)` takes a **frame level** counted from the stopped frame,
so `getlocals(1)` is the caller. That is the cheap way to walk outward: the
callback fires once and reads several frames, rather than watching more events.

### Locals and registers

(The owner, 2026-10-12.) Code is written in locals; an instruction names
registers (`context.a`, `b`, `c`, `aux`). Every context -- an `xdebug` stop, a
`symbolic` callback's -- says which register each local is in:

| record | fields |
|---|---|
| `context.locals[i]` | `name`, `index` (= `i`, the number `lua_getlocal` and `context.setlocal` use), `register` (its register: `registers[register + 1]` is the same slot), `value` |
| `context.registers[N + 1]` | `register` (= `N`), `value`, and when a local lives in it at this instruction, `name` and `localindex` (`locals[localindex]` is that local) |

```lua
for _, l in ipairs(context.locals) do
    if l.name == "key" then l.value = 0 end          -- the register it lives in
end
local r = context.registers[context.a + 1]           -- what this instruction writes
print(r.name or "a temporary", r.value)
```

- **A local's number is neither its register nor its declaration order.**
  `lua_getlocal` numbers the locals active at the instruction in the order the
  compiler listed them, which is the order their scopes **end**: inside
  `do local z = ... end`, `z` is local 1 and the function's first parameter
  local 2, while `z` is in R4. Find a local by `name`, never by position.
- **A local appears from the instruction after its initializer.** On the
  instruction that computes `local x = a + b`, the register it writes has no
  name yet; on the next, it is `x`.
- **One slot, every view.** While the stop is open, a record's `value` is read
  from the frame, so a write through any view shows in all of them: a local and
  its register, and a write stop's `context.value` and its source register
  (`MARK = y` stores register `y`, so rewriting its `value` rewrites `y`). A
  write reaches the stopped thread's frame whichever thread the handler writes
  from (a coroutine of its own included).
- **After the stop.** A record kept past its stop keeps the value it last read
  or wrote; writing it changes only the record. The frame is gone by then, or
  another call is at that depth. (Before 2026-10-12 a kept local record wrote
  into whatever frame was at its depth.)
- **Only the frame's registers.** `registers` has the prototype's
  `maxstacksize` entries. (A step hook sets the frame's top `LUA_MINSTACK`
  past the stack's -- 29 slots for a function of 7 registers -- and the
  slots above the frame's were listed too, holding whatever was last there,
  the handler's own strings from earlier stops among them.)

`tests/debugger_registers_runtime.cmake` checks the pairing at every
instruction of a function and in a callbacks probe's context, and writes
through each view.


## Control flow

Every callback ends by choosing what happens next, through methods on `context`:

| Call | Effect |
|---|---|
| `context.resume(t)` | continue; `t` becomes the next stop's `context.report` |
| `context.step(t)` | continue, then re-invoke **this** callback at the next line |
| `context.skip()` | do not perform the call stopped on; continue after it |
| `context.exit(s)` | print `s` and unwind the stopped thread |
| `context.fexit(s)` | print `s` and tear the whole run down |

A callback that returns without calling any of these simply continues.

`skip` applies to a **call** stop only. A step hook cannot move the program
counter -- Luau advances the saved one before calling out and never reads it
back, which is why every stepped instruction is not already skipped -- so a
call is skipped by giving it a callee that does nothing, and a non-call stop
reports that it cannot be skipped rather than silently continuing.

Editing `context.args` changes what the callee receives. Only entries that
actually differ from the argument registers are written back, so an argument
the callback left alone is never rewritten. That covers a method call too:
`args[1]` of an `obj:Method(x)` stop is the receiver and `args[2..]` are the
arguments, and all of them write through.

Count arguments with `args.n`, not `#args`. A call whose argument list contains
`nil` -- `f(a, nil, c)` -- leaves a hole that the length operator stops at,
while `n` is the count the callee actually receives. Variadic call sites,
`f(...)` and `f(g())`, carry no static count in the bytecode; `n` reports what
the VM is about to pass.

### More than one handler on the same event

`connect` never replaces a registration. Register as many handlers as you like
for the same event -- the same watched name, the same operation, the same
`"line"` -- and every one of them fires, in registration order.

Because one interrupt can reach several handlers, they resolve as a group:

- **All of them run before the program resumes.** Each handler in turn calls
  `resume` or simply returns; execution continues only once the last has
  finished. No handler can cut the others out of a stop by resuming early.
- **`skip` and `step` outrank `resume`.** If any handler steps, the stop steps, even
  though another handler asked to resume -- and regardless of which ran first.
  Each handler that stepped is re-invoked at the next line; a handler that only
  resumed is not.
- **`exit` and `fexit` end it immediately.** They unwind at once, so handlers
  later in the order do not run at all.

```lua
xdebug.connect("watch", function(context) log(context) context.resume() end, "cfg", "write")
xdebug.connect("watch", function(context) audit(context) context.step() end, "cfg", "write")
-- both run on every write to cfg; the stop steps, because the second asked to.
```


## Threads

**One set of registrations, every thread.** (owner, 2026-10-18) Everything
`xdebug.connect` registers applies on every thread the guest runs — the main
thread, every coroutine (`coroutine.create`/`resume`, `coroutine.wrap`
generators, coroutines nested in coroutines), every scheduler task
(`task.spawn`, `task.defer`, `task.delay`, signal handlers) — exactly as on the
thread that registered it, from each thread's first instruction. Nothing is
registered again per thread, and an event inside a coroutine cannot be missed.
The same as the [symbolic engine](#symbolic-execution-the-symbolic-table),
whose callbacks are likewise one set across threads; there each thread also has
an engine state and an output table of its own, so `symbolic.decompile(LX)`
returns one program per thread (see [Output](#output)).

A callback that wants one thread only says so itself: a stop runs on the
thread it stopped, so `context.thread` and `coroutine.running()` are that
thread.

```lua
local MAIN = coroutine.running()        -- the setup runs on the main thread
xdebug.connect("operation", function(context)
    if context.thread ~= MAIN then      -- or coroutine.running() ~= MAIN
        print("add inside a coroutine or task", context.line)
    end
    context.resume()
end, "add")
```

What *is* per thread is execution state: the line a thread is on (`"line"`
stops fire per line change of that thread), a `context.step()` a stop asked
for (the next line of the thread that asked), the call a thread is stopped in
(`skip`, `args`), and `exit()` (it unwinds the thread that stopped). A watch
that bound to a **local variable** is the one registration tied to a thread:
a local is a frame of one thread's stack, so it is watched on that stack.

A registration connected from inside a handler — on whichever thread — is
live on every thread from the next event; one disconnected from any thread is
gone from all of them. The debugger's own code is never reported, wherever it
runs: a handler that creates and resumes a coroutine of its own runs debugger
code on that coroutine, and nothing it does there is an event.
(`tests/debugger_threads_runtime.cmake`)

## The script's environment, hooks, and ordering

### `xdebug.useragent(mode)`

Switches the product token the emulator sends on `--online` requests, between
the player and Studio builds. Everything after the token is the same either
way.

```lua
xdebug.useragent()          --> "Roblox/WinInet RobloxApp/...", "player"
xdebug.useragent("studio")  --> "RobloxStudio/WinInet RobloxApp/...", "studio"
xdebug.useragent("player")  --> "Roblox/WinInet RobloxApp/...", "player"
```

It returns the full header value and the mode, so a handler can log what the
request is about to look like. With no argument it only reports. Any other
argument is an error rather than a silent no-op. The default is `"player"`.

The value is read when a request is sent, so a change applies from the next
request on -- there is no need to set it before the run starts.

It does **not** touch `RunService:IsStudio()`, which answers `false`
unconditionally. They are separate knobs, so a check that reads both sees them
disagree while this is set to `"studio"`.

### `xdebug.setrequestform(form)`

Switches the shape of every `--online` request between the Roblox client's and
an executor's. Not a variation on one set of headers -- a different set, in a
different order, with `Host` in the middle rather than first, several
deliberately **empty** values, and `Connection: close`.

```lua
xdebug.setrequestform()            --> "executor"  under --executor
xdebug.setrequestform()            --> "roblox"    under --roblox
xdebug.setrequestform("executor")  --> "executor"
```

The default follows the MODE, not a fixed value: `--executor` starts in the
executor form and `--roblox` starts in the Roblox one, which is what each mode
is emulating. Both were measured. Set it explicitly whenever the shape matters
to what you are capturing, rather than relying on the default being either.

Returns the form now in effect; with no argument it only reports. Any other
argument is an error rather than a silent no-op.

`Exploit-Guid` and `Fingerprint` carry the same value and are **stable** across
requests -- they identify an install, so unlike `traceparent` they are not
regenerated per request. An empty `Accept-Encoding` is how that form asks for no
compression, which is not the same as omitting the header.

### `xdebug.getfenv()`

A full-access reference to the **debugged** script's environment. Plain
`getfenv()` inside a callback answers for the callback's own environment,
because the callback runs on the same thread with its environment swapped in;
`xdebug.getfenv()` reaches past that to the program under inspection.

Everything the script can reach is visible in one place -- Roblox globals, the
executor surface, the libraries, `_G` -- rather than only the handful of names
the script's own `getfenv()` lists:

```lua
for key, value in xdebug.getfenv() do
    print(key)              -- print, game, string, hookfunction, _G, ...
end
```

Reads resolve through the real chain, and writes reach the table that actually
owns the name, so a name can be replaced *or removed*:

```lua
local env = xdebug.getfenv()

env.print = function(...) end   -- replace
env.newName = 123               -- define
env.print = nil                 -- remove: the script's print is now gone
```

Read-only environment tables are unfrozen for the write and frozen again after,
so `env.string` and `env.debug` can be edited directly. A name nothing owns is
defined on the thread's own environment.

**Iterate with `for key, value in env`, not `pairs(env)`.** This is a live view,
not a copy: it holds no keys of its own, so writes always reach `__newindex`.
Luau's `pairs` consults neither `__iter` nor `__pairs`, and an assignment to a
key that is present raw bypasses `__newindex` entirely -- so a table can be
walkable by `pairs` or writable through, but not both. The live view is the more
useful half.

The script's own `getfenv()` is unchanged and still lists only `_G`, `script`
and `shared`; the full view exists only under `xdebug`.

Because the environment is the live one, a global the script has not assigned
yet is simply absent. A callback that stops on the first instruction and looks
for something the script defines on line 10 has to `step()` until it appears,
not `resume()` -- resuming turns stepping off.

### Hooking

**Which environment you are hooking.** The setup script and the guest do not
share a globals table -- `_G` in the setup script is not the guest's `_G`, and
indexing it will not find the guest's globals. They do share the *function
objects* for the environment's own libraries, so `xdebug.hookfunc(tostring, ...)`
from the setup script hooks the same closure the guest calls. Anything the guest
defines itself exists only in the guest, so reach it through `xdebug.getfenv()`:

```lua
local env = xdebug.getfenv()
xdebug.hookfunc(env.someGuestFunction, hook)   -- guest-defined: must go via getfenv
xdebug.hookfunc(tostring, hook)                -- shared library object: either way works
```

A guest function usually does not exist yet when the setup script runs, which is
why hooks on guest code are installed from a handler (once the name is there)
rather than at setup time.


| Call | Result |
|---|---|
| `xdebug.hookfunc(f, hook)` | Like `hookfunction`, but concealed **from the guest**: to the program under inspection, `debug.getproto`, `debug.getconstant`, `debug.getupvalue`, `debug.getlocal` and their plural forms keep answering for the **original** function, and `debug.info` / `debug.traceback` never show the hook's frames. |
| `restorefunction(f)` | Put a hooked function back. Always returns `nil`. Also spelled `restoreclosure`, and `xdebug.restorefunc`. |
| `xdebug.ishooked(f)` | Whether `f` is hooked at all. |
| `xdebug.isdbghooked(f)` | Whether `f` was hooked from debugger level. |

#### Who sees what

The concealment is one-sided on purpose. The **guest** -- the program being
deobfuscated -- must not be able to detect the tooling's hooks, so its own
`debug.*` are the concealing wrappers: a hooked function reports as the original,
and hook frames are skipped in every `debug.info` / `debug.traceback`. This holds
under both `--executor` and `--roblox`.

The **debugger** is the operator, and sees the truth. Inside a callback the same
`debug.*` behave like stock Luau -- no concealment, no frame-skipping -- so
`debug.getconstants(hookedFn)` reports the real (dispatch) proto and
`debug.traceback` includes the hook frames. The switch is automatic: it keys on
whether a debugger callback is on the stack, so a hook body running in the
guest's own flow still gets the concealed view.

```lua
-- in a debugger callback (operator's view -- stock):
local target = xdebug.getfenv().probe
xdebug.hookfunc(target, function() return "replaced" end)
xdebug.ishooked(target)     --> true
debug.getconstants(target)  --> the real dispatch proto (the hook is visible)

-- in the guest (deceived view -- concealed):
debug.getconstants(target)  --> the original's constants, hook invisible
target()                    --> "replaced" (the hook still runs)
```

A hook installed from the debugger is the debugger's to undo. A plain script
calling `restorefunction` on one does nothing -- and because the return is
always `nil`, it cannot tell that from having restored something.

### `secure_call`

```lua
secure_call(lvl, func, ...) -> func's results
```

Calls `func` with the `lvl` call frames directly below the call hidden from the
guest's own `debug.info` / `debug.traceback` for the duration of the call, then
revealed again on return. Frame 1 is the function that called `secure_call`;
`lvl` 2 also hides its caller, and so on. `secure_call`'s own frame is hidden
too. It is the standalone form of a hook's outbound-call stealth: use it to
invoke a function so that neither it nor anything it calls can see the frames
that led to it.

It is a spoof, not a stack edit -- the frames stay physically on the callstack,
so the call returns normally and cannot corrupt the VM, and only the stealth
walkers skip them. It therefore composes with `hookfunc`: a hook body may call
`secure_call`, and both layers hide together. Like the hook concealment, it is
one-sided -- a debugger callback still sees every frame. Arguments after `lvl`
are forwarded to `func`; errors propagate with the frames already restored.

### `xdebug.lock()` / `unlock()` / `islocked()`

One mutex, for ordering turns between debugging threads. Every thread here is a
coroutine on one OS thread, so this orders execution rather than guarding
memory from concurrent access.

| Call | Result |
|---|---|
| `xdebug.lock()` | Take it. Returns `true`. Re-locking from the holder is not an error. |
| `xdebug.unlock()` | Release it. Returns `true` if this thread held it, `false` otherwise -- only the holder may release. |
| `xdebug.islocked()` | Whether **another** thread holds it. The holder never sees its own lock reported back. |

There is no recursion count, so one `unlock` releases however many times it was
locked. `islocked()` answering `false` in the holder is what makes
`while xdebug.islocked() do ... end` mean "wait for somebody else" rather than
deadlocking on yourself.

### Files: the `workspace` folder

A debugged script's `readfile`/`writefile` go to a virtual, in-memory filesystem
that never touches the disk. Inside a callback they do not: the debugger gets
real files, rooted at a `workspace` folder in the working directory, created the
first time one is needed.

```lua
writefile("notes/a.txt", "hello")
appendfile("notes/a.txt", "-more")
readfile("notes/a.txt")     --> "hello-more"
listfiles("")               --> the workspace root
```

```
./workspace/notes/a.txt
```

Nine routines are re-rooted: `readfile`, `writefile`, `appendfile`, `isfile`,
`isfolder`, `makefolder`, `delfile`, `delfolder` and `listfiles`. `""`, `"."`
and `"/"` name the workspace root itself.

Files cannot exist anywhere else. Paths are normalised by the same rules the
virtual filesystem uses -- an absolute path, a drive letter, or a `..` segment
is refused -- so what reaches the disk is always inside the folder:

```lua
-- both raise the same message, which names the ABSOLUTE folder and the escape
-- hatch, so don't match on a short prefix:
writefile("../escape.txt", "x")
writefile("C:/tmp/escape.txt", "x")
--> writefile path must stay inside <cwd>\workspace
    -- pass --no-sandbox to write outside it
```

This is scoped to callbacks, not to the debugger being enabled: the program
being debugged still gets the virtual filesystem, and a `--debugger` run writes
nothing to disk unless a callback asks it to. The two are told apart by the same
check that excludes the debugger from the environment log, so "inside a
callback" means one thing throughout.

### Errors: `connect("monitor", cb, "error")`

Stop on **every** error, including the ones a `pcall` is about to swallow:

```lua
xdebug.connect("monitor", function(context, reason)
    print(context.operation, context.cause, context.error)
    for index = 1, context.parameters.n do
        print("  operand", index, context.parameters[index])
    end
    context.resume()
end, "error")
```

Registering this is what turns the interception on; there is no flag for it.
(`--errlog` used to, and is gone -- `--envdump`'s fourth argument writes errors
to a file, and this stops on them.)

The callback receives `reason == "error"`, and the context describes the
operation that failed, not just the message:

| field | meaning |
|---|---|
| `context.error` | the error message |
| `context.protected` | `true` for an error a protected call is about to catch -- a `pcall`, or the `coroutine.resume` of a coroutine it ends; `false` for the one that ends the run |
| `context.threadended` | `true` when the error ends a coroutine (nothing inside it caught it); absent otherwise |
| `context.cause` | the object the operation was applied to |
| `context.parameters` | the operands, an array with `n` |
| `context.operation` | `settable`, `gettable`, `call`, `namecall`, `arith`, `unary` |
| `context.pc`, `context.opcode` | where it failed |

```
t[123] = false   -> settable  cause=<the table>   parameters=[123, false]
n.field          -> gettable  cause=nil           parameters=["field"]
(nil)(1, 2)      -> call      cause=nil           parameters=[1, 2]
{} + 5           -> arith     cause=<the table>   parameters=[5]
```

So a readonly-table store hands you the table, the index, and the value it
tried to write; a failed call hands you the callee and its arguments. The
frame is live at the stop, so `context.locals` and the registers are readable
alongside.

Errors raised inside a debugger callback are not caught -- otherwise a mistake
in the callback would re-enter it.

**An error that ends a coroutine.** (owner, 2026-10-18) Nothing inside the
coroutine caught it, so the coroutine dies and its resumer gets `false, error`
(or, through `coroutine.wrap`, has it raised again). It stops the monitor on
the dying coroutine, frames still in place, with `context.threadended = true`
and `context.protected = true`: `coroutine.resume` runs a coroutine in
protected mode and is what catches it, and the run goes on — so a handler
waiting for the run's end (`protected == false`) is not fooled by it. That holds for a coroutine whose body is a C
function too (`coroutine.create(error)`), which never runs a Lua instruction.
Luau hands its error hook only errors a `pcall` on the raising thread is about
to swallow, so these never reached the monitor before; a patched copy of its
`ldo.cpp` hands them over. Through `coroutine.wrap` the same error is raised
again in the caller, and that raise is reported in its own right if a `pcall`
there catches it.

**Every error the guest raises, none the host does.** (owner, 2026-10-12) That
includes an error raised where the thread could not yield -- in a metamethod:
an Instance's `__index` or `__newindex`, so the environment's missing members
(`NoSuchMember is not a valid member of DataModel`) and refused assignments
(`Unable to assign property ClassName. Property is read only`). Luau hands
only the yieldable ones to its error hook; a patched copy of its `ldo.cpp`
hands the rest to the monitor too. An error raised *under the host* -- by the
debugger's or the engine's own code: a hook body, a handler, a library
function either called -- is not reported, whether or not a callback is
running. (`tests/debugger_errorkinds_runtime.cmake`)

**A handler may do anything to the thread it stopped.** A callback runs on the
stopped thread, and one that goes deep grows that thread's call-frame array.
Luau found a caught error's handler frame by its address before it called the
error hook, so the thread's running frame then pointed into the freed array,
and the next walk of its frames crashed (the `strlen`/`lua_getinfo` crash under
Infinite Yield's chat commands). The frame is kept by its place in the array
now. (`tests/debugger_errmon_frames_runtime.cmake`)

## Call limits: the host's frames are left out

(owner, 2026-10-12) Luau limits a thread to 20,000 call frames and to 200
nested C calls (each with an eighth more for handling the overflow error). A
handler, a hook body, an interrupt callback or an error monitor runs on the
guest's own thread, so its frames used to count against the guest's limits: a
monitor that stopped at the bottom of a deep guest stack overflowed itself, or
made the guest overflow sooner than it does on a client -- which is exactly
what a loader that recurses to the limit measures.

A patched copy of Luau's `ldo.cpp`, `lvmexecute.cpp` and `lvmutils.cpp` (see
`src/luau_patch/CustomLuauHost.h`) counts the host's apart:

- **The host** is a C function the debugger made and a Lua function built from
  a debugger prototype. A C call is the host's when what it calls is, or when
  the code making it is (the running frame, or for a library function the
  host called, the frame that called it).
- **The guest** keeps Luau's limits exactly, counted over its own frames and
  C calls alone: it overflows at the same depth with the debugger as without
  it, hooks and handlers included.
- **The host** is limited at 65,535 frames and 65,503 nested C calls (the
  counter's own maximum, less room to handle the error). The native stack is
  512 MB (reserved, not committed) so the host's depth fits.
- **Two kinds of the debugger's C function stand for something else**: the
  stealth `error`, `assert`, `getfenv`, `setfenv`, `debug.info`,
  `debug.getinfo` and `debug.traceback` wrappers replace the guest's own and
  count as the guest's; the C hook trampoline, swapped into a hooked C
  function, counts as the host's (as the Lua hook trampoline's prototype does).
- **A hooked function costs the guest one frame, as unhooked.** A hooked Lua
  function's one frame is the original's, which the hook body calls. A C
  function hooked by the debugger has a body and a copy of the original that
  are both the host's, so its one frame is the trampoline's: the trampoline
  counts itself as the guest's when its hook is the debugger's (until
  2026-10-13 it did not, and a hooked C function cost the guest no frame at
  all -- a loader recursing to the limit went one level deeper).
- **A builtin made to bail costs no frame, as inline.** A FASTCALL builtin
  runs in no frame of its own. When a `calls` monitor or a debugger hook makes
  one bail into a real call (see [connect and disconnect](#connect-and-disconnect)), everything that call
  runs is left out of the guest's count until it returns. It is left out, not
  made the host's: an error the builtin raises is still the guest's, and an
  error monitor still sees it. (What cannot be reproduced: a builtin whose
  inline path would have failed anyway -- `math.floor("x")` -- has a frame
  without the debugger, so at exactly the depth limit it errors for its
  argument where it would have overflowed.)

`tests/debugger_hostlimits_runtime.cmake` recurses to the limit and calls a Lua
function, `math.floor`, `getfenv`, `debug.info`, `error` and `newproxy` at the
bottom, with no debugger, with the stealth wrappers, with the Lua function,
`math.floor` and `newproxy` hooked, with a `calls` monitor naming `math.floor`
and with a 500-frame-deep error monitor: the depth each overflows at must not
move, and the hooks and the monitor must each have run.

## Invisibility

An executor script with the full executor surface must not be able to tell that
a debugger is attached, by any route other than timing.
`tests/debugger_stealth_runtime.cmake` runs an attacker
(`tests/fixtures/debugger_stealth_attacker.luau`) with no debugger, with an
empty setup, and with a setup that registers every callback kind and installs
concealed hooks, and requires every observation to be identical. What makes
that hold:

| Route | How it is closed |
|---|---|
| `getgc()` | Every object the debugger allocates -- setup prototypes, callback contexts, the `xdebug` table, hook machinery -- is in its own Luau memory category (`kDebuggerMemoryCategory`), and `getgc` skips that category. A closure a hook body builds at guest time is skipped by its prototype's category. |
| `debug.getregistry()` | Returns one stable table holding every registry entry that is not the debugger's. Guest writes to it are carried into the real registry; the debugger's entries can be neither overwritten nor removed through it. |
| Registry slot numbers | The debugger keeps its refs in a private table (`debuggerRef`), not the registry's ref slots, so the guest's refs land on the same indices as in a run without it. |
| `collectgarbage("count")`, `gcinfo()` | Report the heap without the debugger's category. A callback that deepens the guest thread's call chain gives the grown stack back on leaving the stop, since Luau charges stack growth to the thread's -- the guest's -- category. |
| GC pacing | Debugger allocations do not advance the guest's collector: steps are held off while debugger code runs, the debugger's own garbage is collected apart before the guest is re-entered (below), and the threshold moves by exactly what the debugger's allocation, net of that, changed. |
| Hooked Lua functions | `debug.info`, `debug.getinfo`, `getfenv`, `setfenv` and `getconstants`/`getupvalues`/`getprotos` all answer for the original, and a frame running the hidden original shows as the hooked function. The trampoline's dispatcher lives in a private environment: there is no `__hook_dispatch` global. |
| Hook stacking | A guest hooking a function the debugger hooked gets an `original` that runs the debugger's hook; restoring its own hook puts the debugger's back. |
| Wrapper depth | The stealth `getfenv`/`setfenv`/`debug.info` invoke the stock C function in their own frame, never through a nested call, so they hit the engine's call-depth limit exactly where stock does. A Luraph build probes that limit. |
| `buffer.*` | Watching buffers swaps the stock closure's C entry point in place: same object, no upvalues. |

**The host's garbage is collected apart from the guest's.** (The owner,
2026-10-11.) The *guest* is the debugged script; the *host* is the debugger and
the debugger's script. They share one Luau heap. While the host runs, the
guest's collector does nothing; before the guest is re-entered — at the end of
the outermost debugger scope — the host's own collection
(`src/HostCollector.cpp`) frees every object in the debugger's memory category
that nothing reaches; then the guest's collector resumes where it was.

Before this the host's garbage waited for the guest's collector, which runs at
the pace of the *guest's* allocation. A callback per event — `csymcb`, the jcc
callback, a timer paging `symbolized()` — left its context and data tables
behind, and a guest that allocated little never finished a cycle: 40,000
`csymcb` calls on a loop that allocates nothing held 760 MB, and one Luraph run
reached 9.9 GB with the engine's own stores at 430 MB. Now the same 40,000 calls
end at the memory of a run without a callback (113 MB against 111), with the
host's part of the heap at 1 MB.

- **Nothing of the guest's is touched.** Every guest object, reachable or not,
  is a root of the host's collection, so a guest object is never freed by it
  and never left pointing at something freed (`getgc` can still hand the guest
  its unreachable objects). The host marks with a bit of its own in each
  object's header (bit 4; Luau's collector uses bits 0–3), so the guest's
  collection cycle — its colours, its gray lists, where its sweep is — is as it
  was. A host object the guest's cycle has already reached waits for that cycle
  to end; so do an open upvalue, a running thread and the page the guest's sweep
  is at. A host weak table is cleared of what is freed, as the guest's
  collector would; a guest weak table is read as strong. A thread's stack is
  read whole, above its top too: Luau's collector clears what is above a top
  before it frees anything, this one changes no stack, and `lua_getlocal` reads
  a register by its debug info wherever the top is (a callback's context left
  above the top was read back as a local of the next stop).
- **When.** At a re-entry, once the host has allocated as much again as the
  heap held after its last collection (at least 8 MB): a collection looks at
  every object on the heap, so it runs as often as what it frees pays for. A
  callback that leaves a few KB behind sees one collection per few hundred
  calls. `CUSTOM_LUAU_HOSTGC_STRESS` set in the environment makes it collect at
  every re-entry the host allocated anything before (a test aid).
- **Measured.** `symbolic.stats(LX, true).memory` reports `luaheap` (the Luau
  heap), `luahost` (the host's part of it), `hostcollections`, `hostfreed`
  (bytes) and `hostgctime` (seconds).
- `tests/host_gc_runtime.cmake` runs 40,000 callbacks over a guest that
  allocates nothing and requires the host's sentinel table and nearly all the
  callbacks' contexts and datas freed, the host's heap under 32 MB, and the
  guest's own weak table exactly as it is with no debugger.

**Not closed: GC timing.** The guest's collector still marks the host's *live*
objects, and its heap goal, set when a cycle ends, counts them; Luau also paces
by wall-clock time, which a debugger slows. So how soon a collection *finishes*
— how many dead objects `getgc` or a weak table still sees at a given moment —
can differ with a debugger attached. It is timing, like wall-clock time, and is
out of scope.

## Costs and limits

- **Most registrations make the VM single-step.** `watch` (table, variable,
  global), `execution`, `operation`, `monitor calls` and `monitor globals` all
  decode every instruction on the thread. Instance and buffer watches, and
  `monitor error`, do not -- they are reported from their own interception
  points and cost nothing until they fire. A setup that registers only those
  never turns stepping on at all. A [timer](#timers) makes **every** thread
  step, since it is checked from the step hook.
- **`--debugger` steps the whole program**, including the parts you are not
  watching. That is the price of covering the first frame.
- **`--debugger` makes the guest read every line as 1** (line spoofing, on by
  default; see [`xdebug.line_spoofing`](#xdebugline_spoofingon--whether-it-was-on)).
  A one-line obfuscated script cannot tell; a multi-line one can, so turn it
  off for one with `xdebug.line_spoofing(false)`.
- **`--debugger` does NOT compile the guest differently**, and leaves its
  environment `safeenv` -- Luau's mark that lets a `LOP_FASTCALL` run a builtin
  inline -- unless something **writes** through a live view of it
  (`context.env`, `xdebug.getfenv()`), which clears it so the removal is seen.
  A builtin a `calls` monitor or a debugger hook wants is made to bail into an
  ordinary call one call at a time (see [connect and disconnect](#connect-and-disconnect)); every other
  builtin runs inline as without the debugger. A builtin call is reported
  exactly once whichever path it takes; see
  `tests/fastcall_call_monitor_runtime.cmake`, which exists because they were
  once reported twice. (Until 2026-10-13 every stop cleared `safeenv`, so after
  the first stop EVERY builtin call took a call frame of its own -- one a
  loader recursing to the depth limit could count.) To force real calls in the
  guest's own compilation, use `--disable-builtins` or `--mutable-globals`.
  Timings below were taken before this was understood.

Measured on 2026-10-10 on a three-million-iteration loop (about thirty million
instructions), so this is close to the worst case — a tight loop is almost all
instruction dispatch and almost no real work:

| Mode | Time | Relative |
|---|---|---|
| No `--debugger` | 0.09s | 1.0x |
| `--debugger`, nothing registered | 0.80s | 9x |
| `--debugger`, `symbolic.accelerate(LX, true)`, history cut at the horizon (`spill = false`) | 11.2s | 124x |
| `--debugger`, `symbolic.accelerate(LX, true)` (history past half its memory budget goes to disk; measured with the 1 GB budget) | 18.8s | 209x |

The symbolic engine records the history of every instruction from the moment it
is enabled. This loop's accumulator is live for the whole run, so its entire
history is kept, and most of it is written to disk (1.5 million records here).

Most of the floor is Luau's own hook machinery rather than anything this engine
does: for every instruction the VM computes the current line and checks the
stack before it calls out. A thread with no session of its own costs only a
lookup on top of that, which is why arming watches on one coroutine leaves the
others near full speed. Code that spends its time in library calls rather than
in dispatch pays much less than the table above suggests.
- **A watch binds to an object, not to a name.** Rebinding the name afterwards
  does not move the watch. Re-arm it if you want the new object.
- **Variable watches see values, not stores.** They report a change on the next
  instruction after it happens, so `line` is the instruction that observed the
  change, which can be one line past the assignment.
- **`context.exit()` unwinds only the thread that stopped.** From the main
  script that ends the run; from a coroutine it kills that coroutine and the
  program carries on. Use `context.fexit()` when the run should end regardless
  of which thread noticed. Either way the message goes to stdout and surfaces as
  the run's error.
- **Writing a watched variable from the callback trips that watch once more.**
  Value-change detection cannot tell your write apart from the program's, so the
  next instruction reports the value you just stored. It settles immediately --
  the value is stable by then -- and it cannot recurse, because a watch never
  fires while its own callback is running.

## The `xdebug` surface

Everything the engine exposes, in one table, available to the setup script and
to the handlers and hooks it creates -- and to nothing else. The table lives in
the Lua registry rather than in any globals table, and is allocated in the
debugger's memory category, so neither `getgc` nor the registry view an
executor script gets can reach it in any mode -- see the opening section for
why that is not a mode you can turn off.

| Member | Purpose |
|---|---|
| `connect(kind, callback, ...)` | Register a handler. Returns a registration. |
| `disconnect(registration)` | Remove one. `true` if it was found. |
| `end(cb [, thread])` / `onend(cb [, thread])` | Call `cb(ok, err, thread)` once, when the thread ends. |
| `fend(cb)` | Call `cb(ok, reason)` once, when the whole run is over. |
| `fexit([reason])` | End the whole run now: every thread stops where it stands, the `fend` handlers run, then the script is unloaded. |
| `getfenv()` | Full-access, live, writable view of the **guest's** environment. |
| `hookfunc(target, hook)` | Hook a function, concealed from the guest. |
| `restorefunc(target)` | Undo a hook. Always returns `nil`. |
| `ishooked(f)` / `isdbghooked(f)` | Whether `f` is hooked / was hooked from debugger level. |
| `getaddress(value)` | Bare uppercase hex identity (`000001A3FAE56140`, no `0x`) for anything reference-shaped, `nil` for a scalar. **Debugger-only** — the guest never sees it. |
| `secure_call(lvl, func, ...)` | Call `func` with `lvl` frames hidden from the guest. |
| `lock()` / `unlock()` / `islocked()` | Cooperative turn-taking between debugging threads. |
| `useragent([mode])` / `setrequestform([form])` | The shape of `--online` requests. |
| `line_spoofing([on])` | Whether the guest reads every line as 1 and a chunk named after its source as one line (on by default). |
| `set_readonly_property(instance, member, value)` | `instance[member]` reads `value` from now on, read-only, computed or not a member at all. |
| `add_method(method, classname, callback)` | Every instance that IsA `classname` (`"Instance"`: all) has `instance:method(...)`, answered by `callback(instance, ...)`; `nil` removes it. |
| `add_property(classname, index, value, readonly)` | Every instance that IsA `classname` has the property `index`, starting at `value`, read-only or writable. |
| `add_class(classname, instance_properties, instance_methods)` | A class of the host's: `Instance.new(classname)` makes one, with every Instance member and its own. |
| `interrupt(thread \| nil, callback)` | Once the calling callback returns, stop that thread — or every thread, the caller's included — and call `callback(context)` as a stop of each. |

And beside it, `symbolic` — the symbolic-execution engine; see
[Symbolic execution](#symbolic-execution-the-symbolic-table).

### Every routine in the debugger environment, in full

The table above is the index; this is the reference. For each routine: what it
is **for**, what it does **inside**, and its part in keeping the debugger
**undetectable** to the program it watches. Twenty-four `xdebug` functions, all
of them reachable **only from the debugger's own environment**:

```
add_class  add_method  add_property  connect  disconnect  end  fend  fexit
getaddress  getfenv  hookfunc  interrupt  isdbghooked  ishooked  islocked
line_spoofing  lock  onend  restorefunc  secure_call  set_readonly_property
setrequestform  unlock  useragent
```

Fifteen are the debugger's own (`connect`, `disconnect`, `end`, `onend`, `fend`,
`fexit`, `getfenv`, `useragent`, `setrequestform`, `line_spoofing`,
`set_readonly_property`, `add_method`, `add_property`, `add_class`,
`interrupt`, created by `Debugger::install`); nine are added by the
executor environment onto the same table (`hookfunc`, `restorefunc`,
`ishooked`, `isdbghooked`, `lock`, `unlock`, `islocked`, `secure_call`,
`getaddress`). Beside `xdebug` the environment has `symbolic`, the
symbolic-execution engine — [Symbolic execution](#symbolic-execution-the-symbolic-table) documents
each of its routines the same way.

*** THE GUEST NEVER SEES `xdebug` OR `symbolic`, IN ANY MODE. *** Both tables
live in the registry, are allocated in the debugger's memory category (out of
the reach of `debug.getregistry()` and `getgc()` — see
[Invisibility](#invisibility)), and are placed into the debugger's callback
environment explicitly. A guest script reads `nil` for `xdebug` and for
`getfenv(0).xdebug` under `--executor`, under `--executor --debugger`, and under
`--roblox --debugger` alike.

This is not incidental tidiness. No real Roblox client has a global named
`xdebug`, so its presence would be a one-index tamper tell, and a sample that
could see the debugger API could call it and disarm the observer.

#### `xdebug.connect(kind, callback, ...)` → registration

**Purpose.** Register a handler. The `kind` decides what the remaining
arguments mean:

| kind | extra arguments | fires on |
|---|---|---|
| `"watch"` | a name, then `"read"`, `"write"` or `"access"`, optionally a function or level | a read/write of that variable, table, global, buffer or Instance |
| `"execution"` | `"instruction"` or `"line"` | every instruction, or every line change |
| `"operation"` | an operation name (see [Operation names](#operation-names)), optionally a function or level, then parameters forwarded to the callback | the named VM operation |
| `"monitor"` | `"calls"` (+ functions), `"globals"` (+ mode, names) or `"error"` | see [connect and disconnect](#connect-and-disconnect) |
| `"timer"` | `"clock"` or `"count"`, then the milliseconds or the instruction count | every period, on the instruction running then, after all its other events — see [Timers](#timers) |

**Internals.** Registrations are one set, every thread's (see
[Threads](#threads)); only execution state — the line, a pending step, the
call stopped in — is kept per thread. The callback is held in the debugger's
private reference table and runs in the one callback environment, whichever
thread it fires on; a watch on a name that does not exist yet is retried when
the line changes; every kind except buffer/Instance watches and `monitor
error` makes the VM single-step — every guest thread, existing ones included —
and the debugger's step hook decodes each instruction against the
registrations. When one matches, the handler runs on the thread executing the
instruction, with a freshly built [context](#the-context), before the
instruction executes. Returns an opaque userdata handle whose metatable is locked
(`__metatable` is `"The metatable is locked"`).

Argument errors are specific: `xdebug.connect: unknown kind '<k>'`,
`xdebug.connect execution: expected 'instruction' or 'line'`,
`xdebug.connect operation: unknown operation '<name>'; expected one of: ...`,
`xdebug.connect monitor: expected 'calls', 'globals' or 'error'`,
`xdebug.connect monitor calls: argument N is not a function`,
`xdebug.connect monitor calls: debugger-environment functions are disallowed`,
`xdebug.connect monitor globals: mode must be 'invalid', 'baseglobals' or 'nested'`,
`xdebug.connect timer: expected 'clock' or 'count'`,
`xdebug.connect timer: the milliseconds must be greater than 0` (or `the instruction count`).

**Undetectability.** Nothing is installed in the guest: calls and global reads
are decoded from the instruction stream, not by hooking; the handle, the
callback's closure and every context are in the debugger's memory category; the
references live in the private table, so the registry's integer slots the guest
uses are the ones it would get without a debugger. Single-stepping is a VM
dispatch mode the guest has no API to read.

#### `xdebug.disconnect(registration)` → boolean

**Purpose.** Drop a registration.

**Internals.** Finds the registration by id among the registrations (every
thread's: any thread can drop any), releases
its callback and parameter references; `true` when found, `false` when already
gone. Safe to call twice, and from inside any handler, the registration's own
included. A handler runs in the middle of the debugger's walk of the
registrations — and one handler's guest code can open another walk on another
thread inside it — so there the registration is only marked dead — it never fires
again — and is removed when the walk ends. A registration a handler
**connects** is live from the next event, not the one being dispatched. (Until
2026-10-13 the claim above was not true — D2: disconnect erased the
registration under the walk, which then skipped the registration that moved
into its place and read past the end of the list, a segfault whenever a `calls`
monitor disconnected itself with another registered after it.
`tests/debugger_selfdisconnect_runtime.cmake`.)

**Undetectability.** —

#### `xdebug.getfenv()` → table

**Purpose.** A live, writable, full-access view of the **guest's** environment —
not the debugger's. `for key, value in xdebug.getfenv()` lists every name the
guest can reach (Roblox globals, the executor surface, the libraries, `_G`);
`env.name = v` defines or replaces, `env.name = nil` removes.

**Internals.** A proxy table with no keys of its own over the guest thread's
environment chain: `__index` resolves through the environment exactly as the
guest's own lookup does; `__newindex` writes, with `rawset`, into whichever table
in the chain already owns the name — temporarily unfreezing a readonly library
table — or onto the thread's own environment when nobody does; `__iter` walks a
flattened snapshot of the chain (Luau's `pairs` consults neither `__iter` nor
`__pairs`, so iterate with `for k, v in env`). A write through it retires the
environment's import cache (`safeenv`), so a removal is seen by call sites
compiled before it; handing it out, or reading through it, changes nothing the
guest runs.

**Undetectability.** The proxy is a debugger object. Writes made through it are
the debugger acting on the guest, and are as visible as any change the guest
could make to its own environment — that is their purpose.

#### `xdebug.hookfunc(target, hook)` → function

**Purpose.** Hook a function — C or Lua, the guest's or a library's — so that
every call to it runs `hook`, **without the guest being able to tell**. Returns a
function that runs the original. This is how the debugger should intercept
anything: `xdebug.hookfunc(getrawmetatable(game).__newindex, newcclosure(...))`
sees every property write.

**Hooking a function while it runs.** The routine worth hooking is often the
one running right now — the caller a hook on `bit32.bxor` reaches with
`debug.info(2, "f")`. That is safe: every live frame of the target (on any
thread, suspended in a coroutine included) carries on in the original body with
the same upvalues and globals, and only calls made from then on reach the hook.

```lua
-- from a library call, reach the VM routine that made it, and hook it
local bxor
bxor = hookfunction(xdebug.getfenv().bit32.bxor, function(...)
    local caller = debug.info(2, "f")   -- 1 is this hook, 2 the function that called bxor
    if caller and not hooked[caller] then
        hooked[caller] = true
        local original
        original = xdebug.hookfunc(caller, function(...)
            -- the next call into the routine: arguments, then the real body
            return original(...)
        end)
    end
    return bxor(...)
end)
```

Inside a hook body, `debug.info(level)` counts as an executor's hook does:
level 1 is the hook itself and level 2 the function that called the hooked
one; only the hook plumbing in between (the dispatcher, the C trampoline) is
skipped. The guest's own `debug.info` — including from the original body a hook
calls — never sees the hook at all.

**Internals.** The same mechanism as the guest's `hookfunction`, with the
concealment flag set. The target closure is mutated **in place**, so every
reference to it is hooked: a C target's entry point is swapped for a trampoline
that dispatches to the hook; a Lua target is pointed at a shared trampoline
prototype, with an environment of its own that holds the dispatcher and falls
through to the globals it had. Its live frames are pointed at the reference
that runs the original, and each Lua frame reads its prototype from its
CallInfo (Luau's `LuauCIProto`, which the host turns on), so a frame that still
has the target cached — paused in the very C call whose hook installed this —
runs on unchanged. The original is
preserved in the private reference table and in a weak original→target map the
stealth `debug` routines consult. Hook machinery is allocated in the debugger's
memory category. A guest `hookfunction` on a function the debugger hooked
stacks on top: its "original" runs the debugger's hook, and its
`restorefunction` puts the debugger's hook back.

**Undetectability.** This is the routine's reason to exist. To the guest:
`debug.info`/`debug.getinfo` on the target answer for the original; `getfenv`/
`setfenv` on it answer for (and change) the original's environment;
`debug.getconstants`/`getupvalues`/`getprotos` read the original; a frame
running the hook is skipped by `debug.info(level)`, `debug.traceback` and
`getfenv(level)`, and the frame running the hidden original reports as the
target; the stealth wrappers call the stock functions in their own frame, so
they fail at the same call depth as stock. `restorefunction` from the guest does
nothing to a debugger hook, and returns `nil` either way. Measured by
`tests/debugger_stealth_runtime.cmake`.

**Forwarding.** A hook body that calls the original it was handed passes the
guest's call on, so the original answers it as the guest's own call: a
concealed hook on `getfenv`, `setfenv`, `debug.info`, `debug.getinfo`,
`debug.traceback`, `error` or `assert` that does `return orig(...)` gives the
guest exactly the answers it gets unhooked (level 1 is the function that called
the hooked one, and an error's position is the guest's line, not the hook
body's). Anything else the hook body calls, `debug.info(2, "f")` included, still
counts levels from the hook body. Not covered: an argument error raised by any
other C function through a forwarding hook (`string.rep` given a table) still
carries the hook body's position. Measured by `tests/hook_forward_runtime.cmake`.

#### `xdebug.restorefunc(target)` → nil

**Purpose.** Undo a hook (`restorefunction`, from the debugger).

**Internals.** Restores the target's original entry point or prototype and
environment, and unwinds any hook stacked above it. **Always returns nil**, so a
return value says nothing about whether a hook was there — ask `ishooked`.

**Undetectability.** Leaves no trace of the hook.

#### `xdebug.ishooked(f)` → boolean / `xdebug.isdbghooked(f)` → boolean

**Purpose.** Whether `f` carries a hook at all; whether it was installed from
debugger level (`xdebug.hookfunc` / a hook made in a handler) rather than by the
guest. Together they let the debugger tell its instrumentation from the guest's
— e.g. find the anti-tamper hooks a sample installs.

**Internals.** Looks up the hook record for `f` (by the closure's identity).

**Undetectability.** Debugger-only; the guest has no equivalent and cannot ask.

#### `xdebug.secure_call(levels, func, ...)` → results of `func`

**Purpose.** Call `func` with the `levels` call frames below the call hidden
from the guest's stack walks — so a function the debugger calls cannot see who
called it. Frame 1 is the function that called `secure_call`; `levels = 2` also
hides its caller; `secure_call`'s own frame is always hidden.

**Internals.** Records the frame range as hidden for the duration of the call,
calls `func` with the remaining arguments, and clears the range when it returns
or raises (errors propagate with the frames already revealed). The frames stay
physically on the stack — it is a spoof read by the stealth walkers, not a stack
edit — so it cannot corrupt the VM and composes with hooks.

**Undetectability.** That is its purpose. One-sided: a debugger handler still
sees every frame.

#### `xdebug.getaddress(value)` → string?

**Purpose.** Identity: a bare uppercase hex address (`000001A3FAE56140`, no
`0x`) for anything reference-shaped — tables, functions, userdata, threads,
buffers and **strings** (interned objects) — and `nil` for numbers, booleans and
`nil`. The format matches the addresses in capture artefacts (`samples.jsonl`,
`frames-N.json`, `heap.jsonl`) and in `symbolic` output, so values join across
them.

**Internals.** `lua_topointer`, formatted with `%p`.

**Undetectability.** Debugger-only by design. It used to be three guest-visible
entry points (`debug.addressof`, `debug.getaddress`, a global `getaddress`) —
none of which Roblox has, so each was a fingerprint.

#### `xdebug.lock()` / `xdebug.unlock()` / `xdebug.islocked()`

**Purpose.** Turn-taking between debugging threads: a handler on one coroutine
can make handlers on others wait (`while xdebug.islocked() do task.wait() end`).

**Internals.** One owner slot. `lock()` makes the calling thread the owner
(re-locking is not an error; there is no recursion count) and returns `true`;
`unlock()` clears it if the caller owns it (`true`), else returns `false`;
`islocked()` is true only when **another** thread owns it — the holder never
sees its own lock. Every thread is a coroutine on one OS thread, so this orders
turns rather than guarding memory.

**Undetectability.** —

#### `xdebug.useragent([mode])` → header, mode

**Purpose.** Which product token `--online` requests carry: `"player"` (the
default, `Roblox/WinInet RobloxApp/...`) or `"studio"`
(`RobloxStudio/WinInet ...`). With no argument, reports.

**Internals.** Read when a request is sent, so a change applies to the next
request. Raises `xdebug.useragent expects "studio" or "player", got "<x>"`. Does
not touch `RunService:IsStudio()` (always `false`).

**Undetectability.** Lets the request a guest makes look like the client you are
emulating — a loader that fingerprints its own request sees the expected form.

#### `xdebug.setrequestform([form])` → form

**Purpose.** The overall shape of every `--online` request: `"roblox"` (the
client's headers) or `"executor"` (an executor's: a different set and order,
`Host` in the middle, several deliberately empty values, `Connection: close`,
stable `Exploit-Guid`/`Fingerprint`). The default follows the mode. With no
argument, reports.

**Internals.** Raises `xdebug.setrequestform expects "roblox" or "executor", got "<x>"`.

**Undetectability.** As `useragent`.

#### `xdebug.end(cb [, thread])` / `xdebug.onend(cb [, thread])` → nothing

**Purpose.** Be told when a thread ends. `cb(ok, err, thread)` runs once: `ok`
is `true` when the thread returned, and `false` with `err` when it raised, or
when the run ended with it still suspended (`err` is then `"the run ended
before the thread finished"`). Without `thread` it is the thread that calls —
for the setup script, the guest's main thread. `end` is a keyword, so
`xdebug.end(...)` does not parse; write `xdebug["end"](...)` or use the alias
`onend`.

```lua
-- every coroutine the guest makes, as it dies
local create
create = xdebug.hookfunc(xdebug.getfenv().coroutine.create, function(f)
    local co = create(f)
    xdebug.onend(function(ok, err) print("coroutine ended", ok, err) end, co)
    return co
end)
```

**Internals.** The host reports the main thread and every scheduler-resumed
thread as it finishes; a coroutine resumed by the guest is polled from the
interrupt and step hooks (`lua_costatus` finished or errored). What is still
registered when the run is over is called with `ok = false`, before `fend`.
The callback runs on the debugger's own thread with the debugger's identity.

**Undetectability.** Registration and polling touch nothing the guest can read.

#### `xdebug.fend(cb)` → nothing

**Purpose.** The last look at the run: `cb(ok, reason)` runs once, after the
scheduler has run everything it had (deferred and delayed work included), or —
under `fexit` — at once, with every thread parked where it stood. `ok` is
`false` with the error or the `fexit` reason when the run did not end cleanly.
This is where to write the output:

```lua
xdebug.fend(function(ok, reason)
    for thread, source in symbolic.decompile(1) do      -- one program per thread
        writefile("devirtualized." .. thread .. ".lua", source)
    end
end)
```

**Internals.** Every registered callback runs, in registration order; a second
end (an `fexit` from inside a `fend` callback) does not run them again.

#### `xdebug.fexit([reason])` → nothing

**Purpose.** End the whole run from anywhere in the debugger environment — a
hook, a `fend`-less timer, a handler with no context at hand. As
`context.fexit`: every thread is interrupted and suspended, the `fend`
callbacks run with `ok = false, reason`, and then the script is unloaded and
the host reports `reason` and exits non-zero.

#### `xdebug.fire_signal(signal, ...)` → nothing

**Purpose.** Fire an `RBXScriptSignal` as the engine would (owner,
2026-10-14) — `instance.Event`, `button.Activated`,
`part:GetPropertyChangedSignal("Name")`, any signal — so that the handlers a
program connects and never fires itself run, **and the symbolic engine sees
them**. `...` is what each connection is called with, exactly as given; a
thread parked in `signal:Wait()` wakes with it. The same under `--executor`
and `--roblox` (where the guest has no `firesignal` at all).

```lua
local env = xdebug.getfenv()
xdebug.connect("monitor", function(c)
    if env.EVENT then
        xdebug.fire_signal(env.EVENT.Event, 1, "fired")  -- runs at the scheduler's next step
    end
    c.resume()
end, "calls", env.task.wait)
```

**Errors.** A value that is not an `RBXScriptSignal` raises `xdebug.fire_signal:
expected an RBXScriptSignal, got <type>` (an Instance is not a signal: fire its
`.Event`); a signal whose instance is gone raises `xdebug.fire_signal: the
signal's instance is gone`.

**When it fires: at the Roblox scheduler's next step.** Nothing runs inside
the call. The request is queued, handed to the scheduler once the stop that
asked has returned to the guest, and fired at the scheduler's next step,
between thread resumes, as the engine fires an event: every connection on a
thread of its own, started at once, with nothing of what fired it on its stack
(`debug.info(2, "f")` is nil there), in the guest's memory category. So a fire
asked for while the program's thread runs starts only once that thread yields
(a `task.wait`) or ends. Without a scheduler it fires at the end of the step
instead. A request from a `fend` callback never fires.

**Why not `firesignal`.** The executor's `firesignal(signal, ...)` (reached
through `xdebug.getfenv().firesignal`, under `--executor` only) fires at once,
on the calling thread: called from a debugger callback, its handlers run
*inside* the callback — debugger traffic, which the engine skips (measured:
0 instructions, nothing symbolized) and no registration stops on — and they
allocate in the debugger's memory category for the rest of their lives.
Firing at the end of the step instead (as `xdebug.fire_event` once did) nests:
a fire asked for from inside a fired handler lands a level deeper each time,
about 300 ended the process with a native stack overflow, and one landing
inside a Luraph VM's lazy decoding ran the handlers on a half-decoded
instruction. The scheduler's step has neither problem
(`debugger-firesignal-nesting`).

**Pacing.** One scheduler step fires every request due at its start, one after
another; requests made during the step wait for the next. A setup that fires
again on a side effect of the last handler can fire faster than the handlers
start, and the backlog grows: pace on the handler's own progress, not on a
value something else also sets.

#### `xdebug.line_spoofing([on])` → whether it was on

**Purpose.** Make the guest read its source as one line (owner, 2026-10-13),
**on by default** whenever `--debugger` is given. An obfuscated script is one
line: every line number it can read is 1, and a chunk named after its own
source (`loadstring` without a name gives `[string "..."]`) shows the
beginning of that source. A formatted copy of it would read other lines, and
a chunk name cut at its first newline. With line spoofing on, what the guest
reads is what the one-line original would:

- every line of a Lua function is 1: `debug.info(level, "l")` and
  `debug.info(f, "l")`, `debug.getinfo`, the `chunk:line:` that `error`,
  `assert`'s caller, `luaL_where` and every runtime error put in front of the
  message, and every `debug.traceback` line (C functions keep `-1`);
- a chunk named after its own source is named after that source with every
  newline removed: `[string "local a = 1local b = nil..."]` where it would
  read `[string "local a = 1..."]`, and the executor's `getinfo(...).source`
  likewise. Chunks named `=name` or `@path` are unchanged.

`xdebug.line_spoofing(false)` turns it off, `true` on again; with no argument
it only reports. Without `--debugger` it is off and cannot be turned on.

**The house rule it serves.** Format an obfuscated script to READ it, but run
the original: line spoofing is the safety net, not the plan. Only newlines are
removed from a chunk name, so a formatted copy whose chunk is named after its
source (its indentation stays) still differs from the original there.

**Internals.** One flag, `custom_luau_line_spoofing`
(`src/luau_patch/CustomLuauHost.h`), read in a private copy of Luau's
`VM/src/ldebug.cpp` (`auxgetinfo`, `pusherror`) that CMake makes as it does
`ldo.cpp`. What decides who is reading: code running in the debugger's memory
category (254) -- the debugger, every callback, the symbolic engine, a host
reading another thread while a debugger scope is open -- reads the **real**
lines, so `context.line`, tracebacks in a stop's context, the decompiler and
every listing keep the formatted script's lines. Everything else (the guest,
its stealth `debug.info` / `error` / `traceback` wrappers) reads the spoofed
ones. An error monitor therefore gets `context.line` real and
`context.error` as the guest's message, `:1:` and all.

**Undetectability.** For a one-line script there is nothing to see: its lines
are 1 either way. A **multi-line** guest can tell: its lines read 1 with a
debugger and the real ones without. Turn it off for such a guest
(`tests/debugger_stealth_runtime.cmake` and `hook_forward_runtime.cmake`
do, because their guests are multi-line).

`tests/debugger_linespoof_runtime.cmake`: the same multi-line guest without
the debugger (real lines), with it (every line 1, the chunk name one line,
the debugger's watch still on line 8), and with `line_spoofing(false)` (exactly
what it reads without the debugger).

#### `xdebug.set_readonly_property(instance, member, value)` → nothing

**Purpose.** Make `instance[member]` read `value` from now on: any member —
read-only (`game.PlaceId`, `ClassName`), computed on read, or not a member at
all — and any value, of any type, `nil` included. For the checks a sample
makes against the place, the player or the instance it runs in.

**Internals.** The value is held per instance and member, and the instance's
`__index` answers it before anything the member would answer otherwise. Where
the model keeps the member (`Name`, `Parent`, a stored property) it is written
there too, so the host's own code sees it — without firing `Changed`
(`xdebug.fire_signal` does that, when asked). The script's own assignment to the member
ends it: from then on it reads what the script wrote, and the assignment fires
`Changed` as any does. An assignment the client refuses (`part.ClassName =
"X"`: read only) raises as before and leaves the value set.

**Undetectability.** Nothing of it is in the guest's registry or its memory
category: the value is held in the debugger's private reference table.

#### `xdebug.add_method(method, classname, callback)` → true | whether there was one

**Purpose.** Give instances a method without hooking `__index` or
`__namecall` from Lua (owner, 2026-10-14). Every instance that IsA
`classname` — a class Roblox has, one [`add_class`](#xdebugadd_classclassname-instance_properties-instance_methods--true)
made, or `"Instance"` for every instance — has `instance:method(...)`, and
`instance.method` reads the method itself; either calls `callback(instance,
...)` and returns what it returns. Added to two classes an instance IsA, the
more derived one's wins (`Greet` on `Instance` and on `BasePart`: a Part gets
`BasePart`'s). `callback` = `nil` removes it from that class and answers
whether there was one. Raises for a class that does not exist and for a
callback that is not a function or `nil`.

**It is answered before anything the instance would answer otherwise** — a
property, a child, a built-in method — so a host can also stand in for a
method the instance has (`Destroy`, `GetService`).

**Internals.** The method is the same kind of function a built-in one is: a C
function under its own name (`debug.info(folder.Greet, "s")` is `"[C]"`, `"n"`
is `"Greet"`), one per name, so `folder.Greet == part.Greet` as
`folder.GetChildren == part.GetChildren`. Read with a dot and called without
an instance it raises the client's `Expected ':' not '.' calling member
function Greet`; on an instance it was not added to, the client's `Greet is
not a valid member of Part "Part"`. The callback runs in the method's own
frame — a host function, so its frames are not the guest's
([call limits](#call-limits-the-hosts-frames-are-left-out)) and the call costs the guest the one
frame a built-in method does. It cannot yield (a C function's call cannot).
What it raises, the method raises, as it is: raise with `error(message, 0)` for
a client's bare message, with no position.

#### `xdebug.add_property(classname, index, value, readonly)` → true

**Purpose.** Give instances a property. Every instance that IsA `classname`
(`"Instance"`: every instance) has `index`, reading `value` — any value, `nil`
included — until a script assigns it. `readonly` = `true`: an assignment
raises the client's `Unable to assign property <index>. Property is read
only`. Otherwise each instance keeps what is assigned to it, and an assignment
of a new value fires `Changed` (with the name) and
`GetPropertyChangedSignal(index)`, as a property's does; assigning the value
it already holds fires nothing (as a client's property, E1). `Clone` copies
what was assigned to the copy and its descendants. Added again to the same
class, the default and `readonly` are replaced (what instances were assigned
stays). Like an added method it is answered before anything the instance
would answer otherwise. No type is enforced: an assignment of any value is
kept.

#### `xdebug.add_class(classname, instance_properties, instance_methods)` → true

**Purpose.** A class of the host's. `Instance.new(classname)` makes one, as it
makes a creatable class (it raises `Unable to create an Instance of type
"<name>"` for any other name, as before). An instance of it IsA itself and
`Instance`, nothing in between; its `ClassName` and default `Name` are
`classname`, `typeof` is `"Instance"`; it has every Instance member —
`Destroy`, `Clone`, `GetChildren`, `FindFirstChild`, `Parent`, `Changed`, ...
— and everything [`add_method`](#xdebugadd_methodmethod-classname-callback--true--whether-there-was-one) /
[`add_property`](#xdebugadd_propertyclassname-index-value-readonly--true) add to
`"Instance"`, plus its own:

```lua
xdebug.add_class("Widget", {
    Size2 = { 10, false },          -- {value, readonly}: writable
    Kind = { "gadget", true },      -- read-only
}, {
    Spin = function(self, n) return self.Name .. " spins " .. n end,
})
```

`instance_properties` and `instance_methods` may be `nil`; their members are
exactly what `add_property(classname, ...)` and `add_method(..., classname,
...)` would add, and can be changed with them afterwards. A class that exists
— Roblox's, or one made already — raises `xdebug.add_class: the class "Part"
exists already`; a malformed member raises before anything of the class is
added.

`tests/debugger_addmembers_runtime.cmake` pins all three, the same under
`--executor` and `--roblox`, against a control without the setup.

#### `xdebug.interrupt(thread | nil, callback)` → id

**Purpose.** Stop a thread, or every thread, now, wherever it stands
(owner, 2026-10-12): `callback(context)` is called once for each, as a stop of
that thread. `thread` is a thread; `nil` is every thread of the guest — the
one whose callback asked included. Returns the interrupt's id; raises
`xdebug.interrupt: expected a thread or nil, got <type>` /
`expected a callback function, got <type>`.

**When.** After the callback that called it has returned — at the end of that
instruction's step, before the instruction runs. Then every thread goes on as it would have:
the running one with its next operation, the others when they are next
resumed. A request made after the run is over (from `fend`) is never
delivered.

**What each stop is.** The standard [context](#the-context) of the thread —
its frames, its locals, upvalues and registers (writable, as at any stop),
`fn`, `line`, `env`, `traceback` — with `context.event` and `context.kind`
`"interrupt"` and `context.interrupt`: `id`, `all` (whether it was every
thread) and `status`:

| `status` | the thread | where it stops |
|---|---|---|
| `"running"` | the one running when the interrupt is delivered — first | on its instruction |
| `"suspended"` | a coroutine suspended in a yield, a task parked in the scheduler (`task.wait`, a signal's `Wait`) | the Lua frame that yielded: the line of the `yield`/`wait` |
| `"normal"` | one waiting in the `coroutine.resume` of a thread that runs | the Lua frame that called `resume` |

`context.resume()` and `context.step()` work as anywhere (`step` stops the
thread at its next line, when it runs); `context.exit(s)` on a thread that is
not running unwinds it **when it next runs an instruction** — its resumer gets
the error, as from a raise there; `context.fexit` ends the run. Threads that
have finished, that have no frame yet (a coroutine never resumed), that are
already in a stop, or that the debugger made itself (a callback probe's) are
not interrupted.

**Internals.** `nil` walks the heap's threads (`luaM_visitgco`, the dead ones
of a sweep skipped). A thread that is not running has its callback run on its
own stack, made the running thread for the duration — active and not yielded,
as the collector's barriers expect — and given back exactly as it was, its
stack size too. Its debugger session is made if it had none.

**Undetectability.** A stop like any other: the callback, the context and what
it builds are the debugger's; the thread's stack comes back to the size it had.

`tests/debugger_interrupt_runtime.cmake` interrupts a running thread, two
suspended coroutines and a parked task, rewrites a local of one coroutine and
makes the other exit.

#### The context's methods

Every handler receives `context`; these decide what the stopped thread does
next. They do not return early from the handler — the decision is applied once
**every** handler registered for the instruction has run.

| method | purpose | internals |
|---|---|---|
| `context.resume([t])` | continue | `t` becomes the next stop's `context.report`; clears the one-shot step unless another handler for this stop asked to step |
| `context.step([t])` | continue, and re-invoke **this** handler at the next line | sets the session's one-shot step and remembers this handler's callback |
| `context.skip()` | do not perform the call stopped on | after the handlers, the callee register is replaced by a no-op C function (a step hook cannot move the program counter); raises on a non-call stop |
| `context.exit([s])` | unwind the stopped thread | after the handlers, prints `s` and raises it on the thread |
| `context.fexit([s])` | end the whole run | sets the debugger's hard-exit flag; every thread is unwound by the interrupt and step hooks, and the host reports `s` |
| `context.getlocals([level \| fn])` | locals of the stopped frame (level 0), its callers, or the innermost frame running `fn` | records `{ name, index, level, depth, __value, live }`; for a function with no live frame, its declared names (`live = false`, with `register`) |
| `context.setlocal(level \| fn, index, value)` | write a local of a live frame | `lua_setlocal`; returns whether a local was written |

**Undetectability.** A handler runs on the guest's own thread. Everything it
allocates is in the debugger's memory category and paced off the guest's
collector; a handler that deepens the thread's call stack gives the grown stack
back on leaving the stop; the stop itself is not observable except as time.

#### The context's fields

Built afresh for each stop (in the debugger's memory category):

| field | what |
|---|---|
| `event`, `kind`, `id`, `name`, `hits` | the reason string, the registration's kind and id, its name, how often it fired |
| `report` | what the previous stop's `resume(t)`/`step(t)` passed |
| `line`, `source`, `func`, `what` | where the stop is (true lines, seeing through `--spoof-lines`) |
| `depth`, `level`, `stacklevel` | the stopped frame's absolute depth; 0; the level raw `debug.info` needs for it from inside the handler |
| `fn` | the stopped function |
| `thread` | the stopped thread |
| `frames` | `{ level, source, line, name, what }` per frame, outward from the stopped one |
| `locals`, `upvalues`, `registers` | records of the stopped frame (`registers[N + 1]` is register `N`); a local carries its `register`, a register the `name` and `localindex` of the local it holds; assigning a record's `value` writes the local/upvalue/register while the stop is open (see [Locals and registers](#locals-and-registers)) |
| `constants` | the prototype's constants (1-based) |
| `instruction`, `a`, `b`, `c`, `aux` | the raw instruction word, its operand bytes, its AUX word (two-word instructions only; a double, so bit 31 stays positive) |
| `env` | the stopped closure's environment, as the same full-access proxy `xdebug.getfenv()` returns |
| `globals`, `registry`, `traceback` | the thread's globals table, the **real** registry, a traceback string |
| `key`, `value`, `old`, `target` | watch stops: the member, the value written (writable: assigning it rewrites the pending store), the previous value, the table |
| `callee`, `calleename`, `calleepath`, `args`, `namecall`, `builtin`, `dispatchedby` | call stops: the function, its name (`new`) and path (`Instance.new`), the arguments (`args.n`; editable, written back before the call), whether written `obj:m()`, whether an inline builtin, which `pcall`/`xpcall` dispatched it |
| `error`, `protected`, `ok`, `threadended`, `cause`, `parameters`, `operation`, `pc`, `opcode` | error stops: see [Errors](#errors-connectmonitor-cb-error) |
| `jcc` | `"jcc"`/`"symjcc"` operation stops: `{ pc, target, fallthrough, taken, symbolic }` |
| `mode`, `amount`, `elapsed`, `instructions` | timer stops: `"clock"`/`"count"`, the period, milliseconds and guest instructions since the timer last fired — see [Timers](#timers) |
| `getlocals`, `setlocal`, `resume`, `step`, `skip`, `exit`, `fexit` | the methods above |

#### The executor surface, as the debugger sees it

The debugger's environment is a **deep copy** of the guest's (every function
cloned, every library table copied), so a hook the guest installs never runs
inside the debugger, and a hook the debugger installs on its own copy cannot be
seen through the guest's. What differs from what the guest gets is listed in
[EXECUTOR_ENVIRONMENT.md](EXECUTOR_ENVIRONMENT.md#what-differs-inside-the-debugger):
`debug.*` behave as stock Luau (the hook frames and the real hooked prototype are
visible to you), the file routines use real files under `./workspace`, and
`debug.setproto` needs no `--unsafe`. Whose files a call reaches is decided by
the running closure, not the thread: a hook body is the debugger's code even
when the hooked function was called on a guest coroutine, so its `writefile`
lands on disk and the guest cannot see it (it used to land in the guest's
in-memory filesystem there; `tests/debugger_hookwrite_runtime.cmake`).

## The `debug` library additions

Separate from the breakpoint engine, `--executor` extends Luau's `debug` library.
These work anywhere in the program, not only inside a callback.

| Call | Result |
|---|---|
| `debug.getlocal(level or function, index)` | `name, value` of a named local, Lua 5.1 style. `nil` when there is no such local. |
| `debug.getlocals(level or function)` | Every local of a frame, as a plain array of the values plus `n`, **also** keyed by name. On shadowing the array keeps every binding and the name keys keep the last — see below. |
| `debug.setlocal(level or function, index, value)` | Write a named local. Returns the name written, or `nil` when there is no such local. |
| `debug.gethook()` | `hook, mask, count`. |
| `debug.sethook(hook, mask, count)` | Install a hook. No arguments clears it. |
| `debug.getregistry()` | The Luau registry, as a stable view without the debugger's entries; writes the guest makes to it reach the real registry. |
| `debug.setproto(func, index, replacement)` | Replace a child prototype. **`--unsafe` only.** |

The rest of the twenty, so this list is complete rather than partial:

| Call | Result |
|---|---|
| `debug.getstack(level [, index])` | **Raw register slots**, not named locals. Answers where `getlocal` returns nil because the compiler kept no name. |
| `debug.setstack(level, index, value)` | Write a raw register slot. |
| `debug.getupvalue(f, i)` | The upvalue **value directly** — not `name, value`. |
| `debug.getupvalues(f)` | All upvalues. |
| `debug.setupvalue(f, i, value)` | Write one. |
| `debug.getconstant(f, i)` / `debug.getconstants(f)` | The prototype's constant table. |
| `debug.setconstant(f, i, value)` | Rewrite a constant. |
| `debug.getproto(f, i)` / `debug.getprotos(f)` | Child prototypes. |
| `debug.getinfo(f \| level [, what])` / `debug.info(...)` | Roblox-shaped info; `info` is the variadic form. |
| `debug.traceback([msg [, level]])` | Rebuilt frame by frame, **skipping machinery**, so the text matches an unhooked stack. |

`debug.getupvalue` returning the value directly rather than a `name, value` pair
is the one that catches people out — it follows the executor convention, not the
Lua 5.1 one that `getlocal` follows.

Fidelity tags for all of these, and for the other 104 executor globals, are in
[EXECUTOR_API.md](EXECUTOR_API.md#the-debug-library-additions).

With `symbolic.accelerate(LX, true)`, the symbolic engine models the guest's calls
to `getlocal`/`getstack`/`getupvalue` (and the plural forms) as reads of the slot
they name and `setlocal`/`setstack`/`setupvalue` as writes, so a VM cannot move a
value past the engine through them — see
[The `debug` library is not a way around it](#the-debug-library-is-not-a-way-around-it).

### `getlocal` and `getlocals`

`debug.getstack` reads raw register slots; these read *named* locals, so they
only answer for names the compiler kept. `level` counts back from the caller,
so level 1 is the function that called it.

```lua
local function inspect()
    local alpha, beta = 11, "two"
    print(debug.getlocal(1, 1))     --> alpha  11
    local locals = debug.getlocals(1)
    for index = 1, locals.n do
        print(index, locals[index])  --> 1  11   /   2  two
    end
    print(locals.alpha, locals.beta) --> 11  two
end
```

The table holds the values themselves, positionally, the same shape every other
plural getter here returns -- `getupvalues`, `getconstants`, `getprotos` and
`getstack` all hand back the things rather than wrappers around them. That means
a frame's locals can drive a call without being unpicked first:

```lua
local locals = debug.getlocals(1)
decoder(table.unpack(locals, 1, locals.n))
```

Each value is also stored under its name, so one can be reached without counting
slots. Positional entries keep every binding when two locals share a name; the
named key holds the innermost.

`n` is the count, and is reported rather than left to `#`: a local may legitimately
hold `nil`, which leaves a hole the length operator cannot see past.

A function that is not running has no frame and therefore no values, so the table
is empty with `n = 0`. The names it declares stay readable one at a time through
`debug.getlocal`. Note that the debugger's own `context.getlocals` is a different
accessor and keeps the record shape -- it reports names for a frame that is gone,
which values cannot.

Every call that takes a level accepts the function running there instead —
`debug.getlocal`, `debug.getlocals`, `debug.getstack`, and `debug.setstack`,
alongside `debug.getinfo`, which already did:

```lua
local function target()
    local alpha = 11
    print(debug.getlocal(target, 1))   --> alpha  11
    debug.setstack(target, 1, 77)      -- alpha is now 77
end
```

The innermost live frame running the function is used, so recursion resolves to
the current invocation.

A function that is **not** running has no frame and therefore no values, so
`getlocals` hands back an empty table. `n` is present and zero, so a caller never
has to special-case the shape:

```lua
local function test()
    local hi = "123"
end
test()                          -- returns; no frame left

local locals = debug.getlocals(test)
locals.n        --> 0
locals[1]       --> nil
locals.hi       --> nil
```

**The declared names are still readable, one at a time, through
`debug.getlocal`** — the prototype carries them even though the values are gone:

```lua
debug.getlocal(test, 1)   --> "hi", nil     -- declared name, no value
```

> An earlier version of this section described `getlocals` as returning
> `{name=, value=, live=, register=}` records, with a non-running function
> reporting `hi nil false 0`. **It never did.** `getlocals` returns the VALUES,
> positionally and keyed by name, for a live frame only. The record design was
> abandoned; `pushDeclaredLocals` in `ExecutorEnvironment.cpp` is what is left of
> it and has no callers.

`debug.getstack` and `debug.setstack` are the exception: they read and write
register slots, which only exist while a frame is live, so they still raise for a
function that is not running.

### `setlocal`

The write counterpart of `getlocal`, returning the name it wrote so a caller can
tell a hit from a miss:

```lua
local function target()
    local alpha, beta = 1, "before"
    debug.setlocal(1, 1, 99)              --> "alpha"
    debug.setlocal(target, 2, "after")    --> "beta"
    print(alpha, beta)                    --> 99   after
    debug.setlocal(1, 99, 0)              --> nil, no such local
end
```

*** THE WRITE IS ONLY OBSERVABLE AT `-O0`. *** The example above prints
`99  after` under `-O0` and `1  before` under `-O1` and `-O2` — and `-O2` is the
DEFAULT here, as it is on Roblox. `setlocal` still reports the name it wrote at
every level, so the call looks like it succeeded; it is the later READ that does
not see it, because the optimiser keeps the local in a register it has already
reasoned about. Reading is unaffected: `getlocal` and `getlocals` answer
correctly at every level.

This is Luau optimisation semantics rather than a defect, and the same effect
stops `hookfunction` taking on a directly-called local function at `-O2`. If a
write appears to do nothing, add `-O0` before concluding anything else.

Unlike `debug.setstack`, which addresses a raw register slot, this reaches only
locals the compiler kept a name for, and only while they are in scope at the
frame's current pc — a local declared later in the function is not writable yet.

A function that has already returned yields `nil`: its declared names are still
readable through `getlocal`, but there is no frame to store a value in.

### `sethook` and `gethook`

Masks are `"l"` (line), `"c"` (call), `"r"` (return), and an instruction
`count`. The hook is called as `hook(event)` — or `hook("line", line)` for line
events.

```lua
debug.sethook(function(event, line)
    if event == "line" then print("line", line) end
end, "l")

pcall(traced)          -- see the note below
debug.sethook()        -- clear
```

Luau has no Lua 5.1 hook mechanism, so this rides on the VM's single-step
callback, and that carries one behavioural difference: `luau_execute` picks its
stepping dispatch loop when it is *entered*, so a hook starts firing at the next
entry into the interpreter — a `pcall`, a coroutine resume, or a scheduler
resume — not on the next instruction of the frame that called `sethook`. If you
need coverage from the first instruction, use `--debugger`, which turns stepping
on before the program starts.

Any previously installed single-step callback is chained, so setting a hook does
not blind the env logger.

### `setproto`

```lua
local previous = debug.setproto(parent, 1, replacement)
-- parent's first inner function is now `replacement`
debug.setproto(parent, 1, previous)   -- and back
```

Rewrites one entry of the child-prototype table that `debug.getproto` and
`debug.getprotos` read, returning the prototype it displaced so the swap can be
undone.

Gated behind `--unsafe` because the parent's `CLOSURE` instructions capture
upvalues positionally for the prototype that was there at compile time. A
replacement with a different upvalue count is refused outright — that would have
the VM read upvalues that do not exist — but every other way of getting it wrong
is the caller's responsibility.

Inside a debugger callback it is always available, since the callback runs at
maximum privilege regardless of `--unsafe`.

## Symbolic execution: the `symbolic` table

`symbolic` is the debugger's devirtualization engine. It runs **natively, inside
the debugger's step hook, on every instruction** of the guest while it is on, and
turns an obfuscator's virtual machine back into the program it is running: every
value the VM reads out of its own register file (its *vregs*) is followed,
transparently, through each Luau instruction that touches it, until it is
written back into the register file or reaches the outside world — and at that
moment the whole chain of instructions that produced it is emitted, in execution
order, as devirtualized output. Every register, table and buffer write is also
recorded with the instruction that made it, so what an event emits reaches back
past the virtual values too, to where each value it used began.

```lua
-- debug_env.luau  (custom-luau --debugger debug_env.luau --executor sample.lua)
local VM = { sizecode = 3099, params = 0, vararg = true, nups = 11 }
symbolic.vcontext(1,
    { "container", register = 10, proto = VM, name = "Stk" },   -- the register file each activation holds
    { "container", upvalue = 6, proto = VM, name = "Env" },     -- the globals table the VM indexes
    { "global", "game" }                                        -- a real global, however it is reached
)
symbolic.vpc(1, { "register", 4, proto = VM }, { "upvalue", 1, proto = VM })
symbolic.options(1, { autojcc = 3000 })                            -- explore untaken branches
symbolic.accelerate(1, true)

xdebug.connect("timer", function(context)                        -- never run forever
    context.fexit("symbolic: time limit")
end, "clock", 60000)

xdebug.fend(function(ok, reason)                                 -- the run has ended
    writefile("devirtualized.lua", symbolic.decompile(1)[1])      -- thread 1's program, as Luau
end)
```

`symbolic` exists only in the debugger's environment, beside `xdebug`, and is
invisible to the guest in every mode — see
[The engine's invisibility](#the-engines-invisibility).

Every routine but `levels`, `profile`, `profiled` and `history_void` names a **VM
level** first, `LX`: 1 is the outermost VM, 2 a VM that VM runs, and so on —
see [VM levels](#vm-levels-nested-vms). Each level is its own engine; a
setup with one VM only ever says `1`.

- [The model](#the-model)
- [VM levels: nested VMs](#vm-levels-nested-vms)
- [Why it is native](#why-it-is-native)
- [Workflow: find the VM, bind it, run it, end it](#workflow-find-the-vm-bind-it-run-it-end-it)
- [Every `symbolic` routine](#every-symbolic-routine)
- [Locations](#locations)
- [What becomes symbolic](#what-becomes-symbolic)
- [Branch exploration](#branch-exploration-symbolicjcc)
- [Callback inspection](#callback-inspection-symboliccallbacks)
- [Output](#output)
- [Decompiled output](#decompiled-output-symbolicdecompile)
- [Events: `jcc`, `symjcc` and `timer`](#events-jcc-symjcc-and-timer)
- [Performance](#performance)
- [Pitfalls](#pitfalls)
- [The engine's invisibility](#the-engines-invisibility)
- [Worked example: IronBrew 2](#worked-example-ironbrew-2)
- [The tests that pin it](#the-tests-that-pin-it)

### The model

**Virtual context (vcontext).** The objects a VM keeps the virtual program's
state in: its register file (a table, a buffer, or Luau registers), its globals
table, its upvalue table. You tell the engine where they are; it cannot guess.
`symbolic.profile` is how you find them.

**vreg.** One slot of the virtual context: `Stk[3]`, `Env.print`, a buffer range,
an upvalue, a register.

**Transparent symbolization (T-sym).** Every *read* of a vreg creates a node — the
origin of a T-sym. Every instruction that computes from a T-sym creates a node
whose operands are the nodes that fed it, and its destination register, table
slot or upvalue is shadowed with that node. T-sym spreads through ordinary Luau
registers, through tables the VM uses as scratch (call-result packs, argument
packs), through upvalues, through calls into Lua functions and their returns, and
through the `debug` library's reads. The *source* always wins: a register that
receives a new T-sym takes the new origin. **Nothing transparent is output** —
its place in the execution order is fixed by its sequence number, so a concrete
event fifty thousand instructions later still emits it, in order.

**Concrete symbolization (C-sym): the events.** These, and only these, put
instructions into the output:

| event | why |
|---|---|
| a write to the virtual context (vwrite) | the virtual program's own store |
| a call that reaches a **C closure** with at least one T-sym register (the callee or any argument) | the virtual program touching the world |
| a conditional jump whose condition is a T-sym | a branch of the virtual program |
| a return carrying a T-sym (with `symbolic.vpc` declared, only the interpreter's: a helper's return is plumbing) | the virtual function returning |
| a store into a userdata whose `__newindex` is a C function, with a T-sym register | a native call, under the call rule |
| `debug.setlocal`/`setstack`/`setupvalue` into a register or upvalue that holds a T-sym or is a vreg | a write the program made without an instruction — see [The `debug` library](#the-debug-library-is-not-a-way-around-it) |
| `symbolic.symbolize(LX, 1 or 3)` from a handler | you said so |
| an operation that changes an Instance in `game`, or fires, waits or sends through one; `Instance.new` of one in `game` — T-symbols or not | [instance tracing](#instance-tracing-and-sc-symbolic-events) |
| `hookfunction`/`replaceclosure`/`hookmetamethod` of a C function the environment exports — T-symbols or not | [a redirect hook](#a-redirect-hook-is-c-symbolic) |

And one that is not yet an event: an **SC-symbolic** (shadow-concrete) event,
output in place but left out of `symbolic.decompile` until it is
C-symbolized — see [instance tracing](#instance-tracing-and-sc-symbolic-events).

When one fires, the engine walks the event's operands back — through the T-sym
nodes to the vreg reads that started them, and through the **history** of every
concrete operand to where that value began — marks every entry on the way
concrete, and emits each one once. An entry already concrete stops the walk — it
was output before, and is not output twice. T-sym decides *what* is an event;
history decides how far back an event reaches.

**History: every write, not only T-sym.** History is not optional: it is the
extraction. It runs from the moment the engine is enabled and is cleared when
the engine is disabled, so enabling it from the hook that captures the vregs
leaves out whatever ran on the way into the VM. Each register write is an entry
of that register's history, indexed per activation (`R3[0]`, `R3[1]`, ...): the
operation, the instruction that did it with its level, activation, function and
scope, and — for each input — the exact state it read (`R5[2]`). A call is
`call(callee, R1[4], R2[6])`; a Lua callee's returns carry the callee's history
back out, and a parameter is index 0 of its register with the history of the
argument bound to it.

**Every table index and every buffer bit has a history too.**

- **A table slot** is its own line, indexed per slot like a register:
  `T3[13]: load(R4[1])[0]->load(5)[1]`. The key names the slot; it is not an
  input. A read links to the write its value came from: `load(T3[13][1])`.
  Every new entry gets a history, including those the table library writes.
  `table.insert`, `table.remove` and `table.move` write each slot they shift or
  copy into, as `load(T3[11][2])` from the slot the value came from.
  `table.remove` and `table.clear` write `load(nil)` into each slot they empty.
  `table.sort` writes every slot it sorted, each from the slot its value came
  from, once it has returned, comparator or not. Each of these entries is the
  library call's instruction, so it carries the call's level and scope.
- **A buffer write** is an entry of the slot at the first *bit* it wrote,
  `operation(bitwidth, value)`: `buffer.writeu16(b, 2, v)` is
  `B4[16]: load(16, R13[0])`. `buffer.writebits(b, 96, n, v)` is
  `B4[96]: load(R11[0], R12[0])`, with the count's and the value's registers.
  `buffer.fill` is `fill(bitwidth, value)`, and `buffer.copy` is
  `copy(bitwidth, source, the slots it read)`. The bits a write covered keep
  pointing at it until a later write covers them. A read links to every write
  whose bits it covers, at whatever offset it reads:
  `call(buffer.readu8[B4[16][0]], R8[1], R9[1])` reads byte 3 of that `u16`.
  `call(buffer.readu32[B4[32][0], B4[40][0]], ...)` reads a `u32` with a `u8`
  written inside it.

So the walk goes back until there is nothing further: a constant (`load(3)`), a
global (`load(global print)`, or `load(env#1["x"][2])` for one that tracked code
assigned), a new table or closure, a call with no inputs, or a value written by
C or by another coroutine. History too old for memory is
[stored to disk](#history-memory-reference-counts-and-the-disk) and read back
when a walk reaches it. `symbolic.history` prints it in this form:

```
R2: add(R1[1], 1)[0]!
R1: load(3)[0]!->mul(R1[0], 5)[1]!
T3[13]: load(R7[3])[0]{1}
T5[4]: load(R19[0])[0]{1}->load(T5[3][0])[1]{1}->load(nil)[2]{0}
B4[96]: load(R16[0], R17[0])[0]{1}
```

`{n}` is the number of later entries that read that state. Whatever holds it as
its current state (a register or a slot) is not counted.

**C-symbolized history is not used again.** Once the walk has emitted an entry,
its links are dropped: a later walk that reaches it stops there, and the branch
behind it is let go. Only what a walk actually went through is eliminated.
`a = 0; b = a; a = 123; V[4] = a` emits `a`'s second state alone; `a`'s first
state, which `b` was copied from, stays until something uses `b`.

#### History memory: reference counts and the disk

**Reference counts.** Every entry counts what refers to it: later entries that
read it, and registers, table and buffer slots and upvalues whose *current*
state it is. When a write replaces a state nothing else refers to, that state is
destroyed — and the entries it read lose a reference, and so on back until an
entry still referenced or still current. In
`rax: load(0)[0]->xor(rax[0])[1]->load(0)[2]`, the write of `[2]` leaves `[1]`
with no reference, which destroys it, which leaves `[0]` with none: both go. A
chain of writes nothing used disappears the moment its last reference does.
Freeing happens at a safe point (every 4096 entries that reach zero), so an
instruction in flight — a pending call's arguments, a suspended coroutine's call
— keeps what it holds. The count is one byte; an entry referenced 255 times
stays until a backup trace (every million entries) finds it unreachable.

**Memory and the disk.** Reference counts free what nothing uses; they cannot
bound what everything uses. The full history of a value that lives — a loop
counter, a decryption state, the VM's own pc — is everything that ever fed it,
and on a real VM that is the whole run: a Luraph build had 12 million live
entries after a minute, and climbing. So history has a memory budget, `memory`
(default 1.4 GB), a write buffer, `writebuffer` (default 100 MB: the stored
history reaches the disk in writes this large), and history read back from disk
a read-in region of its own, `readin` (default 100 MB) — 1.4 GB + 100 MB +
100 MB in all (the owner, 2026-10-12; 1.5 GB + 100 MB earlier that day; the
first budget, 1 GB + 50 MB on 2026-10-11, was removed the same day and then
put back). The
budget counts everything history holds: every entry's slot (a heap block of its
own), what a live entry holds, and the operand buffers and strings a free slot
keeps for the next entry.

- **Free slots.** A slot freed by a collection, by a count reaching zero or by
  storing is kept for the next entry while history is within its budget; past
  four fifths of it, a collection gives the free slots' blocks back until
  history is at four fifths (a slot given back is an 8-byte pointer until it is
  used again). (Until 2026-10-12 a slot was never given back, and the next
  collection was timed from a total that counted the free ones, so every
  collection set the next one higher: a loop whose history is all live held
  2.4 GB under a 16 MB budget. `tests/symbolic_budgets_runtime.cmake` keeps
  1.2 M entries live under 16 MB and requires history to stay within it.)

- **Storing.** History is estimated as it grows; at 90% of the budget a
  collection runs, and past four fifths the oldest entries are written to disk,
  oldest first, until it is back to three fifths, in segment files of
  `spillsegment` bytes (default 50 MB). An entry a register, slot or instruction in flight holds directly stays
  in memory; a stored entry that read one names it by seq, and it is *pinned* —
  kept, and counted as referenced — until it goes to disk itself. Entries that
  read a stored one now hold where it is on disk. Nothing is cut.
- **Loading.** When a C-sym walk or `symbolic.history` reaches a stored entry,
  it is read back through the read-in region, in chunks of 1 MB, the least
  recently used chunk going first. (Read a whole segment at a time, a region the
  size of one segment held one: a reader going between two old segments read
  one back every time — 64,206 times in one IronBrew run's decompile, against
  5,309 chunk reads now.) What the walk emits is exactly what it would emit from
  memory: `tests/symbolic_spill_runtime.cmake` stores about 70,000 of a
  90,000-entry history in over 300 segments under a 2 MB budget with a 128 KB
  read-in region, reads them back, and requires every emitted entry to match a
  run that kept everything in memory.
- **Where.** In `spilldir` (default the system temp directory), under
  `custom-luau-history-<pid>` (`custom-luau-history-<pid>-L<n>` for
  [VM level](#vm-levels-nested-vms) `n` past the first: each level keeps its
  own history), removed when the process exits — also after a `fexit`. A
  process that is killed leaves it behind.

**The C-symbolic output goes to disk the same way.** (The owner, 2026-10-12.)
A C-symbolic entry is stored as **its instruction's bytes** — the instruction
word, and its aux word when it has one — **and its symbol information**: where it
ran (prototype, pc, address, line, activation), and the runtime facts the bytes
cannot give: which entry produced each input, the virtual register a read or
write named and the value it moved, a jump's side, a call's callee. Nothing
derived is stored: the opcode, a jump's targets and the disassembly text are
made from the bytes when the entry is read — by a level's callback, `csymlist`,
`symbolized` or `decompile` — and every field is written only when the entry
has it. About 120 bytes an entry on a Luraph run (an entry held every field,
and its text, in about 730).

The output is held in segments of `outputsegment` bytes (default 50 MB). Once
the output in memory — its segments and its index — reaches `outputmemory`
(default 1.4 GB, as history) and a write buffer of `outputwritebuffer` more
(default 100 MB), the oldest segments are written to files of their own
(`output<n>.bin`, beside the history's segments), together, down to the budget,
and freed: the disk sees large writes, seldom. A stored entry is
read back through the output's own read-in region, `outputreadin` (default
100 MB), in 1 MB chunks as history is. `decompile` splits the output by thread
from the index, without reading the entries back, and each thread's program
reads its entries back one at a time as it is rebuilt.

**The index goes to disk too.** (The owner, 2026-10-12.) The index says, for
every entry, where its record is (8 bytes) and its thread (4 bytes), and finds
an entry by its seq. Those are held in pages of 1 MB, and the seq index as a
hash of the newest entries that becomes, every million entries (sooner under a
small budget), a run of seqs sorted with their entries. Once every segment
but the one being written is on disk and the output is still at
`outputmemory`, the oldest runs and pages go to disk (`outputseq<n>.bin`,
`outputwhere.bin`, `outputthreads.bin`) and are read back through the same
read-in region; a seq is looked for in the hash, then in the runs, newest
first, whose seqs span it. (Until then the index stayed in memory whatever the
budget, about 37 bytes an entry: 1.2 GB of a 1.7 GB output at 33.5 M entries.)
`tests/symbolic_budgets_runtime.cmake` has three threads emit 420,000
interleaved entries under a 4 MB output budget: the output must stay within it,
and each thread's program must be byte for byte that of a run in memory.
`tests/symbolic_storage_runtime.cmake`
stores nearly every segment of a run with 4 KB segments and requires
`symbolized`, `csymlist`, the listing and the assembly to be byte for byte those
of a run that kept everything in memory; an IronBrew 2 run of 981,599 entries
through 35 stored segments gives the same listing, assembly, bytes and symbol
information as one in memory.

**The budgets are the limits.** History, the output, buffers and the rest of
the Luau heap each stay within theirs — 1.4 GB in memory, a 100 MB write buffer
and 100 MB read back, each (the owner, 2026-10-12). There is no process-wide
limit (the 2026-10-11 `--memory-limit` is gone). Outside the budgets: the
engine's smaller tables (`stats(LX, true).memory` names each), freed blocks the
system heap keeps committed, and `decompile`'s working memory while it runs
(0.6-1.0 GB on 7-33 M entries). The disk the
stores use is not limited. The engine's own
stores are measured by `stats(LX, true).memory`, the process's committed bytes
by `.process`, the Luau heap and the host's part of it by `.luaheap` and
`.luahost`; `stats(LX, "heap")` also walks the heaps (`heapbusy`, `heapfree`,
`heapblocks`, and `heapsizes`, the block sizes holding the most).

**Buffers too.** A `buffer` larger than Luau's small objects (1024 bytes)
is kept in memory while the buffers in memory stay under `--buffer-memory <MB>`
(default 1400); past it, it is a view of a temporary file
(`custom-luau-buffers-<pid>.bin`, deleted when the process ends however it ends)
that the system pages in and out and that is not the process's committed
memory. Of the buffers in the file, the newest `--buffer-write <MB>` (default
100: the write buffer, where new buffers land) stay in memory; every 100 ms,
once the buffers in the file are more than that and `--buffer-readin <MB>`
(default 100) together, the pages of the rest are let go: the next access
reads them back in. The program cannot tell — `tests/buffer_store_runtime.cmake`
moves 32 buffers through the file under a 4 MB budget and requires the program
to print what it prints with every buffer in memory. (A private copy of Luau's
`VM/src/lbuffer.cpp` marks a buffer's allocation for the allocator; the fetched
Luau is not modified.) `stats(LX, true).memory` reports `buffersmemory`,
`buffersdisk`, `bufferviews`, `bufferstored` and `buffertrims`.

**And everything else the Luau heap holds.** (The owner, 2026-10-12; D8.)
Tables, strings, closures, prototypes, threads, userdata and Luau's own pages
of small objects — the guest's and the debugger's alike — are kept in memory
while they stay under `--heap-memory <MB>` (default 1400); past it, an
allocation is carved out of a 64 MB view of a temporary file
(`custom-luau-heap-<pid>.bin`), rounded up to a power of two from 1 KB, each
size reusing what was freed before the view grows (one larger than 32 MB is a
view of its own). The newest views, up to `--heap-write <MB>` (default 100),
stay in memory; every 100 ms, past that and `--heap-readin <MB>` (default 100),
the rest are let go and read back when touched. It is what lets a callback
read a large output in `fend`: the pages it reads there are the debugger's
garbage, which is collected only when the guest runs again, and at about
1.7 KB an entry 7.24 M entries took the process to 8 GB before. The program
cannot tell — `tests/heap_store_runtime.cmake` builds tables, strings and
closures past an 8 MB budget and requires the program to print what it prints
with the heap in memory. `stats(LX, true).memory` reports `luaumemory`,
`luaudisk`, `luauviews`, `luaustored` and `luautrims`.

With `spill = false` the budget is not used, and history is kept in memory
whole, however much that is — or, with `horizon = n`, history older than n
entries is cut: an entry that old keeps itself, its inputs become `#seq` text,
and what lies beyond is let go.

**The engine's state.** What a walk runs over:

- **the entries** — one per instruction that wrote a register or object, while
  something refers to it: T-sym nodes and history entries alike.
- **the register states** — per thread, per stack slot: the entry for the
  current value (its T-sym node, if it has one, and its history), its index, and
  the value itself, to notice an overwrite the engine did not decode.
- **the object states** — per table slot and upvalue, the write the current
  value came from and its index. Per buffer, the runs of bits each write still
  covers, and per buffer slot its last index.

An instruction's inputs are looked up in the states; its entry becomes the state
of what it wrote. `symbolic.origin(LX, register)` reads a register's T-sym,
`symbolic.history(LX, register)` its history; `stats()` counts entries created, live
and freed.

**What a write makes concrete.** A write to anything **declared** — a
`vcontext` container, a `vregs` slot, a declared register, upvalue or global —
is a C-sym event whatever is written, a constant included (`Stk[2] = 1`).
Nothing else a store writes is ever an event. A register, an upvalue or a table
slot is storage, and so is a table the virtual program holds in a vreg
(`Stk[3].x = 1`). The store moves the value's T-sym into the slot, and the
slot's history records it, so whatever reads the value back carries the store
in its slice (`V[10] = V[9].x` emits `T7["x"]: load(R21[5])`). A store is
always a store. A *native call* that writes storage is a different thing:
`rawset`, `table.insert`/`remove`/`move`/`sort`/`clear`, `buffer.write*`,
`fill` and `copy` are C calls like any other. The call rule decides whether
the call is an event, and the slots it writes get their history either way.
The one exception is a call that writes a declared container (`rawset(Stk, i,
v)`, `table.insert`, `table.move(src, f, e, t, Stk)`, a `buffer.write*` into a
registered buffer): it is the vwrite, and the call is how the VM made it.
`table.move` writes each slot it copies into: a vwrite of the value moved
there — the T-symbol its source slot held, a vread when the source is declared
too, or the value as it is, with the source slot's history behind it — every
value read before any is written (owner, 2026-10-12; E6: Luraph v15 writes a
call's results and varargs into its register file this way, and the listing
read registers nothing had assigned).

**The call rule, exactly.** A call is a concrete event when **both** hold:

1. It reaches a C closure: the callee is a C function; or a table or userdata
   whose `__call` is a C function; or a method a userdata's C `__namecall`
   dispatches; or a call an [exploration](#branch-exploration-symbolicjcc)
   replaced with a stub.
2. At least one of its registers is T-symbolized: the callee register, or any
   argument register (the receiver of an `obj:m()` call included).

So `print(x)` with `x` symbolic is output; `print("constant")` is not, and never
appears — it is the VM's own business. A call into a **Lua** closure — a virtual
function, a VM helper, a function that will itself call C — is never an event
in its own right: its arguments flow into the callee's parameters, the callee's
instructions are traced like any others (so the C call it eventually makes is
the event, with the history that led there), and its returns flow back out. If
its result feeds something concrete, the call shows up *inside* that statement
(`V[6] = helper(V[1])`); if its result goes nowhere, it does not appear at all.
`options({ calls = ... })` changes the rule for debugging the engine itself.

**Output arrives in bulk.** Because concrete events are the only way an
instruction reaches the output, entries appear in `symbolic.symbolized(LX)` in
**bursts**: nothing for thousands of instructions while the VM decodes, moves
and computes, then a vwrite or a C call seals that whole history at once and
every node it depended on is appended, in execution order. A poll of
`symbolized(1, from)` between events finds nothing new; one right after an event
can find dozens of entries. That is normal.

**Each thread has its own engine.** Every coroutine gets its own local engine
state the first time it runs an instruction: the shadows of its stack, its
pending results, its frame records, its jump context. What the threads share is
the declarations (the vcontext, vregs and rules you registered) and the
**one, unified output**, numbered by a single global sequence — per
[VM level](#vm-levels-nested-vms): each level has its own of all of these. A new coroutine
starts with no symbolic state; the VM must load its context there like anywhere
else, and that load is traced like everything else. A thread that starts, enters
the VM and gets its engine, but never fires a concrete event, **never happened**
as far as the output is concerned: all its T-sym history stays transparent and
is discarded with the thread. When the collector frees a coroutine, its engine
state is freed with it (a coroutine later allocated at the same address starts
clean); what it already put into the output stays.

**Call depth and activations.** (Not the [VM levels](#vm-levels-nested-vms):
those are nested VMs.) Every instruction is attributed to the activation that
ran it (`frame`, a serial per call); the engine tracks the Luau call depth, but
an entry does not carry it. A call
into a Lua function starts a new depth — the call's entry records it as
`calleeframe` — and every instruction from the callee's first until it returns
(or calls further, which starts the next depth) is attributed there. A return
goes back to the caller's depth and activation exactly as they were: the
callee's registers die with its frame, its return values flow into the
caller's result registers, and every other caller register still has the
shadow it had before the call. A frame that has returned is gone: the next one
at its depth is a new activation even when the host enters the same closure at
the same place again (a metamethod, a callback C calls in a loop). A frame the
vpc rule matches that was already running when the engine was enabled — a
wrapper suspended in the `pcall` that runs its interpreter — gets its serial
when the rule first meets it.

**Scope.** Each call depth also has its own *scope*: the symbolic jump whose
outcome led to the instruction. A new depth starts in the scope of the
instruction that called it (through `pcall`, a metamethod or any C function
too: the nearest Lua frame below); a symbolic jump it takes changes only its
own depth's scope; and when it returns, the caller continues in the scope it had
before the call — the callee's jumps do not leak out. On an explored path the
scope is the explored jump's other side, and it is rolled back with everything
else. The scope steers the engine; a C-symbolic entry does not carry it (the
owner, 2026-10-11: the scope fields were for the T-sym entries the output once
had; C-symbolic entries are in order, and `decompile` rebuilds the structure
from them). Everything has a sequence number, and `decompile` sorts by it and
nests each explored side under the jump it came from.

### VM levels: nested VMs

A nested VM is a VM whose interpreter is itself virtualized by the VM around
it: the outer VM's virtual program is the inner VM's dispatch loop. The engine
handles it as **levels**, `L1` the outermost and `LX` as deep as the setup goes
(the owner's design, 2026-10-11). Every routine names its level first.

```lua
-- L1: vm1's register file is the outer VM's context. The inner VM keeps its
-- own register file in L1's context (L1's R[2]), so L1's C-symbolic callback
-- watches for the vwrite that stores it there and declares L2 from it.
symbolic.vcontext(1, { ["local"] = "R", proto = { name = "vm1" }, name = "R" })
symbolic.vpc(1, { ["local"] = "ip", proto = { name = "vm1" } })
symbolic.csymcb(1, function(context, data)
    if symbolic.levels() > 1 then
        return
    end
    for _, event in data.events do
        local e = event.entry
        if e.kind == "vwrite" and e.key == 2 and type(e.rawvalue) == "table" then
            symbolic.vcontext(2, { "container", e.rawvalue, name = "S" })   -- L2's context
            symbolic.csymcb(2, nil)                                         -- the deepest: no callback
        end
    end
end)
symbolic.accelerate(1, true)
xdebug.fend(function()
    for lx = 1, symbolic.levels() do
        writefile("level" .. lx .. ".lua", symbolic.decompile(lx)[1])        -- one program per level
    end
end)
```

- **Making one.** `symbolic.vregs(LX, ...)` / `symbolic.vcontext(LX, ...)` with
  `LX` one past the deepest level makes that level and turns it on; levels are
  made in order (`vcontext(3, ...)` with one level is refused). The new level
  starts with level 1's options and `pure` functions, and nothing else of it.
  `symbolic.levels()` says how many there are. Level 1 always exists and is
  turned on by `accelerate(1, true)`, as before.
- **Each level is a whole engine.** Its own T-sym: a T-symbolized value of L1 is
  not one of L2, and an L1 vreg never makes an event of L2. Its own events and
  C-sym output (`symbolized(LX)`, `decompile(LX)`), explorations, real mode
  (`vmexit(LX)`), options, registrations, `only` set. Nothing from L1's output
  appears in L2's. The reverse is not true, and is not meant to be: L2's
  interpreter *is* L1's virtual program, so L1 symbolizes everything L2's VM
  does with L1's context — the inner VM's dispatch, its decoding, and its
  register file's traffic as L1 storage.
- **History is native at every level.** A level's history is the Luau
  registers, table slots and buffer bits the instructions wrote, exactly as at
  L1 — L2's vregs are table slots or buffer bytes like any others — so each
  level's walk follows the exact operations that led to its own vreg's value,
  just from its own events. Each level keeps that history itself (its own
  segments on disk, `custom-luau-history-<pid>-L<n>`), from the moment the
  level is made: make a level early — `vcontext(2)` with no locations — if
  its walks should reach back before its context is known.
  `tests/symbolic_spill_runtime.cmake` declares one context at two levels and
  requires both to C-symbolize exactly the same entries, on disk or not.
- **Explorations stay in their level.** A jump is explored by the level it is
  symbolic at (`jcc(LX, ...)`, that level's `autojcc`). While one level's probe
  runs, the other levels are paused — they neither see its instructions nor are
  changed by them, and everything is put back before they run again. A jump
  symbolic at two levels is explored by each, one after the other.
  `context.jcc.levels` lists the levels a jump is symbolic at.
- **The C-symbolic callback** (`symbolic.csymcb(LX, cb)`) is how a script reads
  one level's devirtualized program as it is made, to find the next level's
  context in it. The hard part is knowing the instructions that mean "the
  inner VM is setting up its registers and context now"; the outer level's
  vcontext events are what give it away, because the inner VM's registers and
  context almost always live inside the outer VM's context. See
  [`csymcb`](#symboliccsymcblx-callback--previous-callback) for when it is
  called and what it is handed.
- **What is not per level.** `profile`/`profiled` profile native table traffic,
  which is the same at every level (it is L1's profiler). `history_void` voids
  a write of native history, so every level takes it, each in its own history
  (`history_forget` is per level).

`tests/symbolic_levels_runtime.cmake` runs a VM inside a VM: L1's callback
finds the inner register file in L1's vwrite `R[2] := {}` — before the store
runs — and declares L2 from it; L1's output names only L1's register file and
holds the inner interpreter's 27 dispatch jumps; L2's names only S and holds
the inner program's one jump and two prints; each callback receives every
entry of its level, each on exactly one event's pathway; and `decompile(2)` is
the inner program, which run prints what the guest printed.

### Why it is native

A devirtualizer written as a Python harness, or as Lua handlers on
`connect("execution", cb, "instruction")`, pays a callback — a context built, a
Lua function called, values marshalled — on **every** instruction the VM runs,
and an obfuscated VM runs tens of millions. The engine has no callbacks at all
on a symbolic event: decoding the instruction, creating a node, shadowing a
register, committing a result, walking history at a concrete event and appending
the output entry are C++ inside the step hook the debugger already has. Its
graph and shadows are C++ memory, not Lua tables. A handler runs only where you
asked for one (a `jcc` stop, a timer, the end of the run). Branch exploration
(`autojcc`) is native too: no handler per jump. That is the whole difference
between minutes and seconds. Recording the full history of every instruction
costs 14–24x plain `--debugger` in the worst case (see
[Performance](#performance)). A per-instruction Lua handler would pay a context
build and a Lua call on top of that, for every one of those instructions.

### Workflow: find the VM, bind it, run it, end it

#### 1. Profile

```lua
symbolic.profile(true)
xdebug.connect("monitor", function(context)
    if context.protected == false then    -- the run's end
        local report = symbolic.profiled(10)
        for _, p in report.protos do      -- functions, by instructions run
            print(p.proto, p.instructions, p.tableops, p.fingerprint.sizecode)
        end
        for _, t in report.tables do      -- tables, by traffic
            print(t.reads, t.writes, t.minkey, t.maxkey, t.strkeys,
                  t.holders[1] and t.holders[1].register,       -- register it was indexed from
                  t.keyregisters[1] and t.keyregisters[1].register, -- register that held the key
                  t.upvalues[1] and t.upvalues[1].upvalue)      -- or the upvalue it came from
        end
    end
    context.resume()
end, "error")
```

What to look for, in practice:

| you see | it is probably |
|---|---|
| the vararg function with the most table operations | the interpreter |
| a table it holds in a register, keyed 0..n or 1..n, **read and written** | the vreg file |
| a 1..n table read but almost never written, keyed by one register that steps by 1 | the instruction array; that key register is the **vpc** |
| a table reached through an upvalue and read with **string** keys | the globals (`Env`) |
| a small table reached through an upvalue, keyed 0..k | the virtual upvalues |

Copy the interpreter's `fingerprint` — `{sizecode=, params=, vararg=, nups=, ...}`
— into the next run's rules. Addresses change on every run; the fingerprint does
not.

#### 2. Bind and run

Name the context with `symbolic.vcontext` / `symbolic.vregs`, the virtual pc
with `symbolic.vpc`, turn on `autojcc` if you want the branches the run does not
take, and `symbolic.accelerate(LX, true)`. Rules given with a `proto` fingerprint
apply to every activation of every matching function from the moment it first
runs; per-activation tables (a register file created per call) are recognised in
each activation.

#### 3. End it

The output is collected when the run ends. However it ends — cleanly, by an
uncaught error, or by `fexit` — every [`xdebug.fend`](#xdebugfendcb--nothing)
callback runs once, after the scheduler has run everything it had; that is
where to write the listing. Every `monitor error` registration also gets one
final stop with `context.protected == false`: `context.ok` is `true` for a
clean end, and otherwise `context.error` holds the message (an error a `pcall`
will catch stops with `protected == true`, and so does an error that ends a
coroutine, with `context.threadended == true`). A sample that never ends on its own — a server loop, an anti-tamper
spin, a VM stuck in a fixed point — is ended by a **timer**:

```lua
-- stop after 50 million guest instructions or 2 minutes, whichever is first
xdebug.connect("timer", function(context) context.fexit("instruction budget") end, "count", 50e6)
xdebug.connect("timer", function(context) context.fexit("time budget") end, "clock", 120000)
```

A timer can also report progress without ending anything — output arrives in
bulk, so "how much is there so far" is the useful question:

```lua
local seen = 0
xdebug.connect("timer", function(context)
    local new = symbolic.symbolized(1, 1, seen + 1)
    seen += #new
    print(string.format("[%.0f ms] +%d entries, %d total", context.elapsed, #new, seen))
    context.resume()
end, "clock", 5000)
```

See [`connect("timer", ...)`](#timers) for exactly
when a timer fires.

#### 4. Read

`symbolic.decompile(LX)` is the virtual program as Luau, one per thread (see
[Decompiled output](#decompiled-output-symbolicdecompile));
`symbolic.symbolized(LX)` and `symbolic.explored(LX)` are the data, for a
devirtualizer of your own.

### Every `symbolic` routine

Each entry: what it is for, what it does inside, and its part in staying
undetectable. All of them live only in the debugger environment.

#### `symbolic.levels()` → count

How many VM levels there are: 1 until `vregs`/`vcontext` make the next (see
[VM levels](#vm-levels-nested-vms)).

#### `symbolic.accelerate(LX [, on])` → previous

**Purpose.** Turns level `LX`'s engine on or off; with no argument, reports. A
level `vregs`/`vcontext` make is on from the start.

**Internals.** Sets the engine's enabled flag, builds the builtin catalogue
(below) from the guest's environment, and makes sure the debugger's step hook and
single-step dispatch are on for this thread and for threads created later (they
inherit it). From then on every instruction is tracked and its history
recorded. Enable it from the hook that captures the vregs, so the run's
entry into the VM is not part of the history. Turning it off clears the
history: every register, table slot, buffer and upvalue lets go of its
history, the segments on disk are deleted, and the memory is freed. The output
stays, as do the registrations and any T-sym a register still holds. Turning it
on again starts history at the next instruction.

**Undetectability.** The step hook is already the debugger's. The engine
allocates nothing the guest can see: its graph and shadows are C++ memory, and
the few Lua objects it creates (container identity tables, the call stub) are in
the debugger's memory category. One change is made to guest state: an
environment table executing a `FASTCALL` has its `safeenv` flag cleared, so the
builtin call goes through an ordinary `CALL` the engine can decode — the change
a write through `context.env` or `xdebug.getfenv()` makes too. It is not
observable through any API, only by how deep a recursion that calls a builtin
at its bottom can go: the engine is on for analysis, and the guest's call
limits otherwise hold exactly (see [Call limits](#call-limits-the-hosts-frames-are-left-out)).

#### `symbolic.profile([on])` → previous / `symbolic.profiled([limit])` → report

**Purpose.** Find the VM without knowing the obfuscator: which functions run the
most instructions, which tables get the most traffic, from which registers.

**Internals.** Per instruction: a counter per prototype; per table access
(`GETTABLE*`/`SETTABLE*`), per table: reads, writes, numeric/string key counts,
numeric key range, the `(proto, register)` the table was indexed from, the
`(proto, register)` that held a register key, and the upvalue of the running
closure that holds the table, if any. `profiled(limit)` returns
`{ protos = {...}, tables = {...} }`, each sorted by traffic, `limit` of each
(default 40). A `protos` entry has `proto` (address), `name`, `linedefined`,
`params`, `instructions`, `tableops` and `fingerprint`; a `tables` entry has
`table` (the table itself, while it is alive), `address`, `reads`, `writes`,
`numkeys`, `strkeys`, `minkey`, `maxkey`, `holders`, `keyregisters`, `upvalues`.
Profile addresses can be passed back as `proto = "<address>"` within the same
run.

**Undetectability.** Reads only; the tables of profiled objects are held weakly
in the debugger's memory category.

#### `symbolic.vcontext(LX, descriptor, ...)` → id, ...

**Purpose.** Declare virtual context of level `LX`: reads of it are T-sym
origins there, writes to it are concrete events there. `LX` one past the
deepest level makes that level (see [VM levels](#vm-levels-nested-vms)); with
no descriptors that is all it does. Each argument after `LX` is a **typed
descriptor**
`{ type, value [, proto = P] [, name = s] }`:

| type | value | declares |
|---|---|---|
| `"container"` | a table, a buffer, or a Lua function | every slot of that object (a function: each of its upvalues), by identity |
| `"container"` | none; `register = n`, `upvalue = n` or `local = "x"` instead | the object held there, in every activation of `P` |
| `"register"` | a register number, or a local's name | that register itself, in every activation of `P` |
| `"upvalue"` | an upvalue number (1-based), or `{fn, index}` | that upvalue itself |
| `"tableslot"` | `{table, key}`, or `{buffer, offset, width}` | one slot, or one byte range |
| `"global"` | the global's name | that global variable, however the code reaches it (see [Globals](#what-becomes-symbolic)) |
| `"code"` | as `"container"` (the object, or `register`/`upvalue`/`local = ...`) | the VM's own code: an instruction or operand array. A read of it is a **constant** — no T-sym, no history behind it — whatever was stored there; a store into it is a patch, kept as no symbol. Not virtual context: a read is no vread and a write no vwrite |

`"code"` is for a VM whose virtual program patches its own code — Luraph 14.7
computes some opcodes and constants at run time and stores them into its
instruction arrays. Undeclared, a patched opcode carries the symbol of the
register it was computed in, and the interpreter's dispatch on it turns
symbolic; a patched constant reads as that register rather than as itself.
`tests/symbolic_luraphshape_runtime.cmake` runs a toy VM that does both, with
and without `"code"`.

```lua
symbolic.vcontext(1,
    { "container", register = 10, proto = VM, name = "Stk" },
    { "register", "acc", proto = VM },
    { "tableslot", { Env, "print" } },
    { "global", "game" }
)
```

The untyped [locations](#locations) of earlier versions are still accepted.

A container takes `shared = true | false`: whether it is one table every
activation shares or each activation's own register file. It decides how
[`decompile`](#decompiled-output-symbolicdecompile) writes its slots: shared
ones stay indexed (`Up[0]`), and a register file's slots are registers (`Stk3`)
-- the locals of the one place the listing prints that register file, or
globals when it prints it in several. By default a container held in an upvalue is
shared (the globals, the virtual upvalues), and anything else is not. Override
it when a VM keeps a per-call register file in an upvalue of its interpreter
closure: `{ "container", upvalue = 5, proto = VM, name = "Stk", shared = false }`.

**Internals.** A table or buffer value is registered by identity in a
weak-keyed table (so a dropped table cannot be confused with a new one at its
address). A container held in a register or upvalue is a rule bound to a
prototype: whenever a frame of it touches the table held there, that table is
registered — a fresh id per activation, with the rule's label, and remembering
which virtual function's activation owns it. A local's name resolves to its
register from the prototype's debug info (needs `-g2`; `--executor` compiles
with it). A global is kept by name, and the instructions that can reach a
global check the name only while some are declared. Returns the id of each.

**Undetectability.** Nothing in the guest changes.

#### `symbolic.vregs(LX, descriptor, ...)` → id, ...

**Purpose.** The same descriptors as `vcontext` — the type says what each is.
Untyped, it declares individual vregs: a slot `{t, key}`, a buffer range
`{b, offset, width}`, a closure upvalue `{fn, index}`, or a register
(`n` / `{register = n}` / `{local = "x"}`) that is itself a vreg — every read of
it is an origin and every write an event, by any instruction (and by
`debug.getlocal`/`setlocal`, and `rawget`/`rawset` for a slot). `LX` one past
the deepest level makes that level, as with `vcontext`.

#### `symbolic.csymcb(LX, callback)` → previous callback

**Purpose.** The callback for every C-symbolic event of level `LX`, mainly for
[nested VMs](#vm-levels-nested-vms): the next level's registers and context
almost always live inside this level's context, so this level's vcontext
events say exactly where — which slot, of which container, from which
function and instruction. `nil` (or `false`) removes it, at any time. Returns
the callback it replaces. (Until 2026-10-11 `vregs`/`vcontext` took the
callback as their second argument; the owner moved it here so that neither
they nor `vregs_update`/`vcontext_update` carry it.)

**When.** Once an instruction's C-sym walks at that level are done — the
event's instructions all C-symbolized — and **before the history they used up
is let go**: while the callback runs, every walk's history is still linked
(`symbolic.history` shows all of it, what a poison voided included, as `~`).
Then the engine goes on as normal. In practice that is the end of the level's
work on the instruction: after the engine decoded it (before the debugger's
registrations for it), and again after its explorations and callback probes
(on a probe, once the probe is over — never inside it). The instruction itself
has not run yet: a vwrite's value is about to be stored, which is what makes
"where it is going to write" readable (`rawvalue`). The callback is called as
`callback(context, symbolic_data)`, with the [standard context](#the-context) of
that instruction (`context.event` and `context.kind` are `"symbolic"`,
`context.id` the level). `ctx.step()` re-invokes it at the next line as any
handler, as `callback(context, "step")`.

**What it is handed.** Everything the level C-symbolized since the last call,
nothing skipped or repeated:

| field | meaning |
|---|---|
| `level` | `LX` |
| `first`, `last`, `count` | where the new entries are in `symbolized(LX)`, and how many |
| `strings` | each new entry as text — `symbolized(LX, 1)`'s payload |
| `bytes` | each new entry's instruction bytes — `symbolized(LX, 0)`'s payload (4, or 8 with an aux word) |
| `code` | all of those bytes back to back, as one buffer |
| `entries` | each new entry's info table, as [Output](#output) describes, plus `text`, `codeoffset` and `codesize` (where its bytes are in `code`) and, for a vread or vwrite this instruction made, `rawvalue`: the value itself, not its rendering — for a vwrite, the value about to be stored |
| `events` | each C-symbolic event, in order: `seq`, `entry` (the event's own info table, `event = true`), `index` (its place in `entries`, when it surfaced) and `pathway` |
| `dropped` | entries made past `maxoutput` since the last call (made, not kept) |

`pathway` is the exact history chain the event's walk took: every entry it
went through, in walk order — the event first — each with `status`:
`"surfaced"` (it is in the output; the same table as in `entries`),
`"voided"` (walked and used up, but kept from the output by a
[voided write](#symbolichistory_voidlocation-mode-index--count)), `"poisoned"` (the
voided write itself), `"forgotten"` (a [forgotten](#symbolichistory_forgetlx-location-index--count)
write: the walk went no further back on that branch) or `"dropped"` (surfaced
past `maxoutput`). An entry's
`operands` say which earlier states it read (`register`/`version`, `slot`,
`history`, `seq`), so the pathway is the chain itself, step by step. A vread or
vwrite entry also has `object` (the table or buffer itself, while it lives) and
`key` (the slot: a number, string or boolean) — what declaring that slot or its
value at the next level needs.

```lua
symbolic.csymcb(1, function(context, data)
    for _, event in data.events do
        local e = event.entry
        print(e.kind, e.vreg or e.label, e.proto, e.pc, e.line, e.vpc, #event.pathway)
    end
end)
```

`tests/symbolic_levels_runtime.cmake` declares L2 from inside L1's callback, and
checks that each level's callback got every entry once, each on exactly one
event's pathway; `tests/symbolic_poison_runtime.cmake` checks the pathway of a
poisoned walk, step by step.

#### `symbolic.vcontext_update(LX, type, old, new)` → id

**Purpose.** A VM that moves its context — reallocates its register file,
renames a global, swaps two slots — tells the engine here: the registration at
`old` is now at `new`, keeping its id and label. `type` is one of the descriptor
types and `old`/`new` are the values a descriptor of that type takes (a
register or upvalue may be `{ n, proto = P }`). **`new = nil` voids the
registration**: from then on reads and writes of `old` are ordinary.

```lua
symbolic.vcontext_update(1, "container", oldStk, newStk)
symbolic.vcontext_update(1, "tableslot", { t, "a" }, { t, "b" })
symbolic.vcontext_update(1, "global", "counter", "other")
symbolic.vcontext_update(1, "register", 3, nil)              -- void it
```

Raises `symbolic.vcontext_update: the old location is not registered` when `old`
is not. Values already read from `old` keep their history; only what happens
from now on changes. A global whose label was its own name is relabelled with
the new name.

#### `symbolic.vregs_update(LX, old, new)` → id

**Purpose.** The same, with whole descriptors (or untyped locations) for `old`
and `new`: `vregs_update(1, { "global", "x" }, { "global", "y" })`.
**`new = nil` voids the registration**, as above.

#### `symbolic.forget(LX, location, ...)` → count

Removes registrations — fingerprinted rules included, from every prototype they
were installed on.

#### `symbolic.tsym_remove(LX, location, ...)` → count

**Purpose.** Take a location out of level `LX`'s T-sym — junk a VM routes
through its context (a decoy counter it formats, an operation table it loads
from a vreg) stops making events there. A location is a register of the stopped
frame (its number, or a local's name), `{table, key}`, `{buffer, offset,
width}` or `{function, upvalue}`.

- **The value it holds now** is concrete at that level (its shadow goes).
- **If it is that level's virtual context** — a register declared a vreg, a
  declared `{t, key}` slot or global, a slot of a declared container, bytes of
  a declared buffer — it stops being so: reading it starts no T-sym, writing it
  is no event; it is read and written like any other slot. The rest of a
  container's declaration stays (its other slots are still context).
- **Other levels are not touched**: a T-sym of L1 is not one of L2.

Returns how many of the locations were T-sym or context at that level (0 when
nothing changed). A value already **in flight** is not reached: if the
instruction the handler is stopped on has read the slot — the engine decodes an
instruction before its handlers run — that T-sym is in a register now, and if
the program stores it back into the slot it is T-sym there again, as storage.
Remove a slot before the first instruction that reads it, and a register once
it holds the value (`tests/symbolic_poison_runtime.cmake`). Where removing the
T-sym is not enough, [`history_void`](#symbolichistory_voidlocation-mode-index--count) and
[`history_forget`](#symbolichistory_forgetlx-location-index--count) take the junk out of the walks instead,
and [`tsym_status`](#symbolictsym_statuslx-container--limits--limits--nil) and the `tsym_transfers` and
`tsym_csymlimit` [options](#symbolicoptionslx--table--current-options) bound how far a T-symbol
spreads.

#### `symbolic.tsym_reset(LX)` → count

**Purpose.** Clear the calling thread's T-symbols at level `LX` (owner,
2026-10-12): every thread runs an engine of its own, so it is that thread's
cache alone — none of its registers is T-sym any more, what its instruction in
flight is about to write included, and none of the table slots and upvalues
its instructions made T-sym — so nothing is transparently symbolized on it
until a declared container is read again. Other threads keep theirs. For a VM
that runs one nested VM and then another on the same level: reset when the
first is done, and the second's `vregs`/`vcontext` start on a clean slate.

- **Declarations stay**: every `vregs`/`vcontext` registration is kept, so the
  next read of the context is a T-sym origin as before.
- **History stays.** It is native and cannot be reset: every state keeps the
  write it came from. So the first operations on the new context can still
  reach back, through history, to what came before — on the same thread, as
  far back as the previous VM's last C-symbolic event.
- **Which thread**: the one the handler or callback is stopped on (from the
  setup script, the main thread). A table slot or upvalue is the cache of the
  thread whose instruction made it T-sym.
- **Other levels are not touched.**

Returns how many T-symbols were cleared. On a probe's path, the reset is put
back with the rest of the path. `tests/symbolic_tsymreset_runtime.cmake`: a
print of a value read from the context is an event before the reset and not
after it (register and table slot alike), a fresh read is T-sym again, and a
coroutine's own T-sym register and table slot outlive the main thread's reset.


#### `symbolic.tsym_status(LX, container [, limits])` → limits | nil

(The owner, 2026-10-12.) **Purpose.** Read or change the limits of the
T-symbol a container holds at level `LX`: a register of the stopped frame (its
number or a local's name), `{table, key}` or `{function, upvalue}`. A buffer's
bytes keep history, not a T-symbol, and are refused.

**T-symbol limits.** A T-symbol comes from a C-symbolic read — a read of a
vreg or of vcontext — and every such read makes a fresh one, with the limits
the [options](#symbolicoptionslx--table--current-options) give (`tsym_transfers`, `tsym_csymlimit`;
0 is no limit):

- **Transfers.** An operation that makes a new T-symbol from T-symbols
  (arithmetic, a concatenation, a call's results, a load through a table that
  came out of one, ...) takes one transfer from each of them that has one left,
  and the new one starts with the most any of them has left. Made only from
  T-symbols with none left, its result is no T-symbol (its history stays, and
  walks still reach it). **Moving a value is not an operation on it**: a MOVE,
  GETUPVAL or GETVARARGS (a `move` entry), a store into a table slot and the
  load back by a concrete table and key, a return — the value is the same
  T-symbol, with the same limits, so passing a value to a function or keeping
  it in a table costs nothing, and the `moves` option changes nothing.
- **C-symbolic events.** Each C-symbolic event takes one from every T-symbol
  it read. One with none left is a T-symbol no more, in every container holding
  it: a later read of it is concrete. A T-symbol made from others starts with
  the most events any of them had left.
- **Explorations.** What a jcc path or a callback probe takes from a T-symbol
  is put back with everything else when the path ends.

`limits` is `{ tsym_csymlimit, tsym_transferlimit }` — by name or as `[1]`,
`[2]` — the events and transfers left, each a count or `math.huge` for no
limit. **Unlike the options, 0 here means none left**: a `tsym_csymlimit` of 0
takes the T-symbol status away, a `tsym_transferlimit` of 0 leaves the
T-symbol as it is but makes nothing from it a T-symbol. A field left out is
not changed; `nil` changes nothing. It returns the limits after the change,
both ways (`state.tsym_csymlimit`, `state[1]`), or `nil` when the container
holds no T-symbol. A value moved to another register shares its source's
limits, so reading or setting either is the same.

```lua
symbolic.options(1, { tsym_transfers = 3 })
-- in a handler, once `key` holds a value read from the VM's context:
print(symbolic.tsym_status(1, "key").tsym_transferlimit)  --> 3
symbolic.tsym_status(1, "key", { tsym_transferlimit = 0 }) -- nothing made from it is symbolic
```

`tests/symbolic_tsymlimits_runtime.cmake` checks transfers running out along a
chain, events running out, a second read of the same vcontext slot starting
fresh, a value kept in a table and loaded back costing nothing, an explored
path's spending put back, and `tsym_status` reading, setting and refusing.

#### `symbolic.history_void(location, mode, index)` → count

(The owner, 2026-10-12; it replaces `rh_poison`, whose ranges and before/after
sides are gone.) **Purpose.** Void one history index of a location: a register
of the stopped frame (its number or a local's name; its writes in this
activation), `{table, key}`, or `{buffer, offset, width}` (the writes whose
first bit lies in those bytes). `index` is:

| `index` | the write |
|---|---|
| `> 0` | that exact history index, as `symbolic.history` numbers it — one not written yet included |
| `0` | the location's latest write |
| `-n` | the write `n` before the latest |

A relative index is resolved when the call is made, against what the level
holds then (a buffer range: each written bit-slot of it on its own, since a
buffer's history is kept by the first bit each write wrote). Index 0 itself —
a location's first write — is named `0` while it is the latest and `-n` after.
A relative index that names no write raises: `symbolic.history_void: no write
to void: it has not been written yet; give an exact index (>= 1)`, or `...: its
latest write is index 0, so -1 is before its first`.

When a C-sym walk reaches the voided write it still walks everything behind it
to the end and uses it up — a later walk stops there, as at anything
C-symbolized — but surfaces only this:

| `mode` | surfaced |
|---|---|
| `0` | nothing of the walk: the event is gone from the output |
| `1` | the history before the voided write — what it was computed from — without the event |
| `2` | the same, with the event |

The voided write itself never surfaces, nor anything the walk reached between
it and the event. Several met by one walk: a mode 0 anywhere voids the whole
walk; the history before a voided write surfaces unless another voided write
lies behind it (then only the farthest one's does); the event surfaces only
when every voided write the walk met is mode 2. Any other `mode` raises.

History is native, so **every level takes it**, each in its own history (a
register needs the level to be tracking its activation); it returns how many
levels did, and raises when none could. `stats(LX).voided` counts the entries
walks used up without surfacing, `stats(LX).poisons` the voided indices; the
level's [callback](#symboliccsymcblx-callback--previous-callback) sees every step of a walk with its
status.

```lua
-- whatever reads scratch.t: keep what the stored value was computed from and
-- the event, not the junk between the store and it
symbolic.history_void({ scratch, "t" }, 2, 0)
```

#### `symbolic.history_forget(LX, location, index)` → count

(The owner, 2026-10-12.) **Purpose.** Break a history chain an
anti-symbolic-execution script fills with junk. The location and `index` are
`history_void`'s; it applies at level `LX` only. A walk that reaches the
forgotten write sees it as voided — it does not surface, `stats(LX).voided`
counts it, its pathway status is `"forgotten"` — and **goes no further back on
that branch**: nothing behind it is walked, used up or surfaced by that walk,
and the history the forgotten write held on to is let go. The rest of the walk
is untouched. The host has to forget the right write: what lies behind it is
gone from every walk that passes through it. Returns how many slot histories
it marked (1; for a buffer range given a relative index, each written bit-slot
of it), and raises like `history_void` when the index names no write.
`stats(LX).forgotten` counts the forgotten indices.

```lua
-- the junk loop wrote R7 a million times before the value the VM uses:
-- its history ends at that value's write
symbolic.history_forget(1, 7, 0)
```

`tests/symbolic_poison_runtime.cmake` voids a table slot's latest write with
each `mode` and a register's by name, forgets the slot's, and checks what each
walk surfaced, voided and never walked, and that bad modes and indices are
refused.

#### `symbolic.vpc(LX, location [, vfunction])` → true

**Purpose.** The virtual program counter. With it, every emitted instruction is
attributed to the virtual instruction it implements and to the virtual function
running it (the closure the interpreter runs as, or the value at `vfunction`):
`vpc`, `vfunc` and `vframe` in each entry, and the `V<n>` a closure the VM
builds is named by in `decompile`. `decompile` does not make functions of them:
it finds functions in the log ([Decompiled output](#decompiled-output-symbolicdecompile)).

**Internals.** `location` is a register or upvalue of the interpreter function
(`n` from a handler, or `{register = n, proto = ...}` / `{upvalue = n, ...}` /
`{local = "pc", ...}`). On each node, the engine finds the nearest frame running
a prototype with a vpc rule — so a helper function the VM calls is attributed to
the VM's current virtual instruction — and reads it there. `vfunction` names
what identifies the *virtual* function: by default the interpreter closure; give
the location holding the virtual function's code (an instruction array) so two
closures of one virtual function share an identity — use an **upvalue**
location, because then closure *values* resolve too (`closure(F7)` in
`compile`), while a register is only readable while its frame runs.

#### `symbolic.options(LX [, table])` → current options

| option | default | meaning |
|---|---|---|
| `calls` | `"c"` | which calls are concrete events. `"c"`: [the call rule](#the-model) — a C closure reached with a T-sym register. `"symbolic"`: any call with a T-sym register, Lua callees included (each Lua call is then its own statement). `"all"`: every C call, symbolic or not, plus every symbolic call — a trace of the VM's world, for debugging a binding |
| `moves` | `true` | MOVE/GETUPVAL/GETVARARGS (and `debug` reads) of a T-sym make nodes (the raw slice is complete); `false` passes the symbol through instead |
| `returns` | `true` | a return carrying a T-sym from the VM function is a concrete event |
| `autojcc` | `0` | explore every symbolic jump's untaken side, this many instructions each (`true` = 2000) |
| `jccnest` | `-1` | on a jump's explored path, how many levels of the jumps met are explored in turn: `-1` only the run's own jumps, `0` no limit (`symbolic.jcc`'s `jcc_nested_max`; every nesting maximum reads [this way](#nesting-maxima--1-none-0-no-limit)) |
| `jcccbnest` | `-1` | on a jump's explored path, how many levels of the callbacks handed to C are probed: `-1` none (`symbolic.jcc`'s `cb_nested_max`) |
| `jccvipnest` | `-1` | on a jump's explored path, how many levels of the writes to the VIP are put to [`symbolic.vip`](#symbolicviplx-location-execute_limit-jcc_nested_max-callback_nested_max-vip_nested_max-callback--true)'s callback and explored: `-1` none (`symbolic.jcc`'s `vip_nested_max`) |
| `callbacks` | `0` | run every Lua function handed to a C function, on a thread of its own, this many instructions each (`symbolic.callbacks(LX, limit, ...)`); `0` is off |
| `callbacknest` | `-1` | inside a callback probe, how many levels of the callbacks it registers are probed in turn: `-1` only the ones the run registers (`symbolic.callbacks`' `cb_nested_max`) |
| `callbackjccnest` | `-1` | inside a callback probe, how many levels of its jumps are explored: `-1` none (`symbolic.callbacks`' `jcc_nested_max`) |
| `callbackvipnest` | `-1` | inside a callback probe, how many levels of its writes to the VIP are put to `symbolic.vip`'s callback and explored: `-1` none (`symbolic.callbacks`' `vip_nested_max`) |
| `maxexplorations` | `0` | stop exploring after this many (0 = no limit) |
| `tsym_transfers` | `0` | how many times a fresh T-symbol (a vread) may make a new one: each operation that makes a T-symbol from it takes one, and the new one starts with what it left; moving a value is no transfer. `0` (or `math.huge`): no limit. See [`tsym_status`](#symbolictsym_statuslx-container--limits--limits--nil) |
| `tsym_csymlimit` | `0` | in how many C-symbolic events a fresh T-symbol may take part before it is one no more; what is made from it carries what it has left. `0` (or `math.huge`): no limit |
| `tracepaths` | `0` | record each exploration's first N instructions (`pc OPCODE depth=d -> callee`) in `explored()[i].trace` (`true` = 256) |
| `skipimpure` | `true` | on an exploration, an impure call is replaced by a stub returning nothing; `false` ends the path there instead. `pcall` and `xpcall` are calls, not impure: a Lua function they call runs on the path, a C function is decided as if the path called it (an impure one stubbed: the protected call returns `true` and nothing) |
| `userdatareads` | `true` | an exploration may index userdata; `false` ends the path at the first one |
| `instances` | `true` | [instance tracing](#instance-tracing-and-sc-symbolic-events): an operation on an Instance is an event by what it does to the DataModel, and a function handed to an instance is probed only where its registration is C-symbolic; `false`: by its T-symbols alone, and every function handed to C probed, as before 2026-10-16 |
| `pure` | — | a list of C functions to treat as pure on explorations |
| `maxoutput` | `0` (no limit) | optional: at most this many entries are kept, later ones counted in `stats().dropped`; `0` keeps every one, which is the default. Past `outputmemory` the output goes to disk, so it does not fill memory; an entry keeps the values it moved, rendered up to `rendermax` characters each |
| `rendermax` | 4,000 | how many characters of a string a rendered value keeps (`"..."..` past it). Every entry keeps its operands' renderings and a non-printable byte renders as four characters, so a program that grinds through binary strings (a decoder, a decompressor) needs a small one; a string literal in `decompile` is cut at it too |
| `only` | — | a list of virtual functions — the values the `symbolic.vpc` vfunction location holds (an opcode array, say) — and only activations of these make events. Every other activation is tracked as usual (T-sym, history), so an event that depends on it still reaches into it, but none of its own instructions is an event, and none of its jumps is explored or put to the jcc callback (since 2026-10-13, O4: 91% of the callback's questions on a Luraph sample were about functions `only` left out; a handler's own `symbolic.jcc` for a jump still explores it). For an obfuscator's runtime helpers (Luraph's constant decryptor) that run thousands of statements per string. `false` or `{}` clears it; reported as a count |
| `memory` | 1.4 GB | bytes of history in memory — every entry slot, what live entries hold, what free slots keep; near it the oldest history goes to disk and free slots give their blocks back |
| `writebuffer` | 100 MB | the write buffer the stored history goes to disk through: a segment file's own, flushed in writes this large (a read of that segment flushes it first) |
| `readin` | 100 MB | history read back from disk: 1 MB chunks, least recently used out |
| `spill` | `true` | store old history to disk; `false`: cut it at `horizon` instead |
| `spillsegment` | 50 MB | the size of a history segment file |
| `outputmemory` | 1.4 GB | the C-symbolic output in memory (its segments and its index); past it and `outputwritebuffer` the oldest segments go to disk together, then the oldest of the index |
| `outputwritebuffer` | 100 MB | how far past `outputmemory` the output gathers before what is past the budget is written, in one go |
| `outputsegment` | 50 MB | the size of an output segment |
| `outputreadin` | 100 MB | output read back from disk: 1 MB chunks, least recently used out |
| `spilldir` | system temp | where the segments go (in a `custom-luau-history-<pid>` directory, `-L<n>` for level `n` past the first, removed at exit) |
| `horizon` | `0` (none) | with `spill = false`: history older than this many entries is cut (`#seq`); `0` keeps it all |
| `pathmemory` | 1 GB | an explored path or callback probe ends (`ended = "memory"`) once the Lua heap holds this much more than when it started: the guest's objects, which a path cannot let the collector free (it puts them back); `0`: no limit. The engine's history is not counted: a path frees what it no longer refers to and stores the rest to disk past `memory`, as the run does (since 2026-10-14; until then a path that kept its history live ended here). With `spill = false` the path's live history is counted too |
| `maxhistory` | 100,000 | a chain deeper than this (counting only what is not yet emitted) is cut half of `maxhistory` back from its newest entry, along every chain that feeds it: each entry that far back becomes an origin (its inputs named by seq), what is behind it can be freed, and every entry in between is counted again, so a walk keeps between half of `maxhistory` and `maxhistory` of the newest entries of each chain it follows (until 2026-10-12 the newest entry became the origin and all of the chain was lost: E2; until 2026-10-13 only the deepest input's chain was cut, so a node fed by two -- `acc = acc + i * 3` -- stayed past the limit and every later node cut again, a stall: E9). One cut visits at most 8 × `maxhistory`/2 entries; a graph wider than that is cut where the visit stops. `stats().historycuts` counts the cuts; `0`: no limit |

Options are a level's own. A level `vregs`/`vcontext` make starts with level
1's options (and its `pure` functions); `only` is never carried over — its
virtual functions are level 1's. `memory` is per level, so two levels may hold
twice as much history. An unknown `calls` value raises
`symbolic.options: calls must be "c", "symbolic" or "all"`. There is no
`dedupe`: every symbolic jump is explored every time it runs. A VM runs every
virtual instruction through the same few handlers, so "once per address" would
explore the first virtual branch each handler meets and skip all the others.
The log keeps every iteration exactly as it ran; `decompile` fuses a loop only
afterwards, from its repeated blocks. History cannot be
turned off: `history = false` raises `symbolic.options: history cannot be
turned off -- it is the extraction; ...`.

#### `symbolic.symbolize(LX, mode)` → seq

**Purpose.** From a handler: make the instruction the thread is stopped on part
of the symbolic graph, whether or not anything symbolic reached it.

| mode | the instruction becomes | its register operands |
|---|---|---|
| `0` | transparent (an origin its destination carries) | keep whatever they had |
| `1` | concrete, now (with whatever history it has) | keep whatever they had |
| `2` | transparent | each becomes a fresh origin first |
| `3` (or `4`) | concrete, now | each becomes a fresh origin first |

Returns the node's sequence number.

#### Nesting maxima: `-1` none, `0` no limit

Every `xxx_nested_max` — `symbolic.jcc`'s, `symbolic.callbacks`',
`symbolic.vip`'s, the ones the jcc callback returns and reads, the `*nest`
options — counts the levels of its kind explored **inside** a path, and reads
the same way (owner, 2026-10-14):

| value | inside the path |
|---|---|
| `-1` | none of that kind |
| `0` | no limit: as deep as the paths go |
| `n` | `n` levels |

Left out (`nil`) is `-1`. Anything below `-1` raises. Until 2026-10-14 `0`
meant none and there was no "no limit": a setup written before then that
passes `0` for none must pass `-1` now. However the maxima are set, a path
starts no further path past 64 nested ones (each is a `luau_execute` on the
native stack with a snapshot under it). Instructions are never unlimited: a
path's `limit` is always a number of instructions, and a `limit` of 0 turns
`symbolic.jcc`, `symbolic.callbacks` or `symbolic.vip` off — nothing explored,
probed or asked — until it is called again with a limit above 0.

#### `symbolic.jcc(LX, limit [, cb_nested_max, jcc_nested_max, vip_nested_max [, cb]])` → true | false, reason

**Purpose.** Two forms.

- `symbolic.jcc(LX, limit)`, from a handler stopped on a conditional jump (any; it
  need not be symbolic): run the side the program will not take, for at most
  `limit` instructions (default 2000), then put everything back and let the
  program take its real side. Returns `false, reason` when not stopped on a
  jump.
- `symbolic.jcc(LX, limit, cb_nested_max, jcc_nested_max, vip_nested_max [, cb])`, anywhere:
  explore **every** symbolic jump from now on (the `autojcc`, `jcccbnest`,
  `jccnest` and `jccvipnest` options), `limit` instructions a path. On such a
  path, `jcc_nested_max` counts the levels of the jumps met that are explored
  in turn, inside it: `-1` explores the run's own jumps only, `1` also the
  jumps on those paths, and so on, `0` all of them; past it a path takes its
  jumps as they fall until its `limit` runs out. `cb_nested_max` counts the
  levels of the callbacks handed to C on such a path that are
  [probed](#callback-inspection-symboliccallbacks), and `vip_nested_max` the
  levels of its writes to the VIP that are put to
  [`symbolic.vip`](#symbolicviplx-location-execute_limit-jcc_nested_max-callback_nested_max-vip_nested_max-callback--true)'s
  callback: `-1` none (see [Nesting maxima](#nesting-maxima--1-none-0-no-limit)).
  Everything explored inside a path gets the same `limit`; each nested path
  has one level less of its own kind. Stopped on a jump, it also explores that
  one. `cb`, optional, is the **jcc callback** (below); leaving it out removes
  the one the level had. `(LX, limit, cb_nested_max, jcc_nested_max, cb)` — a
  function fifth — is still taken, with `vip_nested_max` left out (`-1`).
  (Owner, 2026-10-12: jumps and callbacks are nested apart, and each of `jcc`
  and `callbacks` says how deep both go inside its own explorations. Until
  then the third argument was today's `jcc_nested_max`, and a callback on a
  jump's path was probed by `callbacks`' own rules. 2026-10-14:
  `vip_nested_max`, and `-1`/`0` as they read now.)

See [Branch exploration](#branch-exploration-symbolicjcc).

**The jcc callback.** Whenever the jcc handler is about to explore a symbolic
jump's other side — a jump of the run, or one met on an explored path that the
nesting allows — it asks `cb(context, instructions, register_history)` first,
with the [standard context](#the-context) of the jump (`context.event` is `"jcc"`,
`context.kind` `"symbolic"`) and `context.jcc`: `pc`, `target`, `fallthrough`,
`taken` (the side the program will take), `explore` (the side that would be
explored), `seq` (the jump's entry), `limit`, `cb_nested_max`,
`jcc_nested_max` and `vip_nested_max` (what it would be explored with — the
nested maxima count the levels below that path, `-1` none, `0` no limit),
`level` (0 for a jump of the run, n for one on a
path n jump explorations deep) and `vmlevel`. On a callback probe's thread
`context.thread` is the probe's thread, and the callback is asked by the
debugger session of the run's thread it came from.

`instructions` and `register_history` are the jump's own C-symbolic walk, in
the shape [`symbolic.vip`](#symbolicviplx-location-execute_limit-jcc_nested_max-callback_nested_max-vip_nested_max-callback--true)'s callback is
handed a write's (owner, 2026-10-14): `instructions` is what `csymcb` gets for
one event — `strings`, `bytes`, `code`, `entries` (the jump first, then what it
read, as the output has them; each with `history`, its place in
`register_history`, its register's local `name`, and each operand's `index` and
`name`) and `events` — and `register_history` is the walk's pathway, the same
tables, with each step's `status`. So a callback decides on exactly what the
jump compared: which context it read, which constant, which history. The jump
goes to the output as ever; the callback is handed copies.

What it returns decides:

| returns | the other side is |
|---|---|
| `true` (or nothing) | explored as configured |
| `false` | not explored |
| `{limit, cb_nested_max, jcc_nested_max, vip_nested_max}` (or by those names; one left out keeps what it would have been) | explored for `limit` instructions; on that path the jumps met are explored `jcc_nested_max` levels deep, the callbacks handed to C probed `cb_nested_max` levels deep and the writes to the VIP explored `vip_nested_max` levels deep, with the same limit — whatever the options say |
| `"!"` | **inverted**: the program itself goes the other way — it runs the side it was not going to take, for real — and neither side is explored |

`"!"` changes what the program does: the run continues down the side the
check would have refused (on an explored path, the path does). The jump's entry
is marked `inverted` (its `taken` is the side that ran), and the listing says
`-- jcc: inverted by the jcc callback: the run went where <what held>`. It
works by rewriting the jump's own instruction for that one execution — a step
hook cannot move the program counter, but the VM fetches the instruction after
the hook returns — and the word is put back at the next step: to an
unconditional jump to the other side when the outcome is known ahead (any
conditional jump, loops included: a numeric `for` then skips that turn's index
update, a generic one that turn's iterator call), or to the negated comparison
when a metamethod decides it (`EQ`/`LE`/`LT` and their `NOT` forms, the
`JUMPXEQK*` NOT bit), so the metamethod still runs and its answer is flipped. A
jump nothing decides ahead and that has no negated form (a generic `for` over a
Lua iterator) cannot be inverted; `"!"` is then taken as `true`.

A path explored with its own limits hands them to everything inside it: there,
`true` means those. A `limit` of 0 turns exploration off — the callback is
not asked either (owner, 2026-10-14; it used to be asked even then) — until
`symbolic.jcc` is called again with a limit above 0; to explore only the jumps
it picks, a setup gives a limit and returns `false` for the rest. The typical case is a check
the run fails — an invalid key, which it usually is — whose other side is the
whole program: the callback reads what was just C-symbolized
([`csymlist`](#symboliccsymlistlx-from-to--last--entries)), recognises the key
being fetched and compared, and explores that side deeper and longer than the
rest. On a path, the callback runs on the path's state (which is put back
afterwards); its own code is not part of the path.

```lua
symbolic.jcc(1, 2000, -1, 1, -1, function(context)
    for i, entry in symbolic.csymlist(1, 8) do       -- the last 8, oldest first, from 0
        if entry.extra.vreg == "Env.key" then
            return { 200000, 3, 5 }                   -- the program behind the check, its handlers too
        end
    end
    return true
end)
```

`tests/symbolic_jcccb_runtime.cmake` pins it: `true` explores as configured,
`false` nothing, `{5000, -1, 1}` for a failed key check runs the program behind it
to its end, its own jump explored inside, and `"!"` makes the run itself take
the program's side (and, on a comparison only `__lt` decides, the negated
comparison).

**Internals.** Only schedules: the exploration runs once every handler for the
instruction has returned and the guest frame is on top again (and before any
timer for that instruction is checked). A nested exploration snapshots the
state of the path it is on, and restores to it.

#### `symbolic.csymlist(LX, {from, to} | last)` → entries

**Purpose.** Exactly what level `LX` C-symbolized, in the order it was:
`{from, to}` gives the instructions at positions `from` to `to` of that order
(0 is the first C-symbolized instruction; both ends included), `last` the last
`last` of them, oldest first. The result counts from **0**. Each entry is
`{ address, string, bytearray, extra }` — by index 1 to 4 and by those names:
the instruction's address (where it was in its prototype's code, as hex), its
text (as `symbolized(LX)` gives it), its bytes (4, or 8 with an aux word) and
its symbolic data (the info table, as [Output](#output) describes, plus
`text` and `position`). For a callback that has to see what an event just
C-symbolized — a jcc callback deciding on a jump, a
[`csymcb`](#symboliccsymcblx-callback--previous-callback) callback. Register
history is not in it: what a walk used up is let go.

#### `symbolic.callbacks(LX, limit [, cb_nested_max, jcc_nested_max, vip_nested_max [, cb]])` → previous limit

**Purpose.** Callback inspection: every Lua function the program hands to a C
function — `hookfunction(f, hook)`, `coroutine.wrap(f)`, `task.spawn(f)`,
`signal:Connect(f)`, a `__newindex` callback, any of them — is run at once, **on
a thread of its own** as an event handler is, as an exploration, for at most
`limit` instructions. See
[Callback inspection](#callback-inspection-symboliccallbacks). `0` turns it
off.

**Only a function a C function may keep to call later is probed** (owner,
2026-10-13; O5). Every builtin the engine classifies leaves it out -- it calls
the function at once (`pcall`, `table.sort`, `string.gsub`: run for real
anyway) or only reads or stores it (`rawset`, `table.insert`,
`setmetatable`) -- and so do `setfenv`, `table.foreach`/`foreachi`, the
`debug.info` / `getinfo` / `traceback` / `getconstants` / `getprotos` family
and the executor's `getinfo`, `getconstants`, `getupvalues`, `getprotos`,
`setupvalue`, `setconstant`, `islclosure`, `iscclosure`, `isexecutorclosure`,
`isnewcclosure`, `clonefunction`, `getfunctionhash` and `newcclosure`. What is
left is the environment's own API (`Connect`, `task.spawn`, an `OnInvoke`,
`coroutine.wrap`, `hookfunction`, ...). Until then a Luraph sample had every
closure it made probed as it went to `setfenv`, before its upvalues were
filled, and most of those probes died in Luraph's own code. Inside a probe, `cb_nested_max` counts the levels of the callbacks it
registers that are probed in turn (`-1`: only the ones the run registers),
`jcc_nested_max` the levels of its jumps that are explored and
`vip_nested_max` the levels of its writes to the VIP that are (`-1`: none;
`0`: no limit — see [Nesting maxima](#nesting-maxima--1-none-0-no-limit)), each
with the same `limit` (the `callbacknest`, `callbackjccnest` and
`callbackvipnest` options). `(LX, limit, cb_nested_max, jcc_nested_max, cb)`
is still taken, with `vip_nested_max` left out.

**The callbacks callback.** `cb`, optional, is asked before each probe as
`cb(context, instruction_history, register_history, func)` (owner,
2026-10-14; it was `cb(context, func)`): `context` is the
[standard context](#the-context) of the instruction that handed `func` over,
with `context.callback` — `argument` (which argument of the call `func` was),
`seq` (the call's entry), `limit`, `cb_nested_max`, `jcc_nested_max` and
`vip_nested_max` (what the probe runs with), `level` (0 for a callback the run
registered, n for one registered n probes deep) and `vmlevel`; `func` is the
function about to be probed. `instruction_history` and `register_history` are
the walk of the call that registered it, exactly as the jcc callback is handed
a jump's: the call first. When the call is an event (a T-sym reaches C) that
walk went to the output and the callback is handed copies; when it is not, the
walk is captured as [`symbolic.vip`](#symbolicviplx-location-execute_limit-jcc_nested_max-callback_nested_max-vip_nested_max-callback--true)'s is — used,
not output — and let go once the callback has seen it, so a second
registration is not handed what the first was; and if the probe symbolizes
something, the call's own entry is output. Every probe of one call is handed
the same walk.

**What it returns: `true | false, ...`.** The first result says whether `func`
runs at all; the rest are what it is called with (`true` alone: no arguments).
`false`, `nil` or nothing: the probe does not run and nothing is recorded. A
first result that is not a boolean is reported on stderr (`symbolic.callbacks:
the callback answers first whether the function runs ...`) and the probe does
not run — an old-style callback that returned the arguments alone. Without a
callback every probe runs, with no arguments. It may change `func` first —
its upvalues (`debug.setupvalue`), constants (`debug.setconstant`), inner
prototypes (`debug.setproto`) — for the probe only: those are put back with
everything else when the probe ends. Anything else it changes stays changed.
Leaving `cb` out removes the one the level had.

```lua
symbolic.callbacks(1, 5000, 1, 1, -1, function(context, instructions, history, func)
    local call = instructions.entries[1]            -- the call that registered func
    -- signal:Connect(func): a NAMECALL, func after self (argument 2)
    if call.opcode == "NAMECALL" and context.callback.argument == 2 then
        return true, "player", 42                   -- run it, with what the event would pass
    end
    return false                                    -- leave the others alone
end)
```

#### `symbolic.vip(LX, location, execute_limit, jcc_nested_max, callback_nested_max, vip_nested_max, callback)` → true

**Purpose.** Virtual jumps that no conditional jump makes (owner, 2026-10-14).
A VM can branch without a Luau conditional jump: compute the condition with
arithmetic on the registers involved, index a jump table with the result, and
write what it reads to the virtual instruction pointer (VIP).
[`symbolic.jcc`](#symbolicjcclx-limit--cb_nested_max-jcc_nested_max-vip_nested_max--cb--true--false-reason)
never sees that. `symbolic.vip` names the VIP, hands **every write to it** to
`callback` with the instructions that computed the new value, and — when the
callback guesses what the branch was — explores the write as a jump's other
side: the VIP given another value.

`location` is where the VIP lives: a register (its number, from a handler;
`{register = n, proto = fn}`; `{local = "vip", proto = fn}`, only while it is
that local), an upvalue (`{upvalue = n, proto = fn}`) — each of the innermost
activation of `fn` on the thread — a table slot (`{table, key}`) or a buffer's
bytes (`{buffer, offset, width}`, a little-endian number, `width` 1 to 8).
`execute_limit` is a path's instructions (instructions are never unlimited);
`0` turns the VIP off, as `symbolic.vip(LX, nil)` does, until it is named again
with a limit above 0. `jcc_nested_max`, `callback_nested_max` and `vip_nested_max` are
what is explored inside such a path — its jumps, the callbacks it hands to C,
its own writes to the VIP — read as [nesting maxima](#nesting-maxima--1-none-0-no-limit)
(`-1` none, `0` no limit). `callback` is required. A level has one VIP: naming
another replaces it, and `symbolic.vip(LX, nil)` → whether there was one
removes it.

**A write.** As each step begins, once the last instruction's writes are in
place, the engine compares what the VIP holds — the write that put it there,
and the value — with what it held at the last step. A change is a write (a
write the engine did not see, by a C function or the debugger, is one too,
with no history); history that only left memory is not. An activation's first
sight is only noted. Writes are looked for on the run, and on a path while its
VIP budget allows (`symbolic.jcc`'s, `symbolic.callbacks`', this one's).

**The callback: a C-symbolic event whose output is the callback.** (Owner,
2026-10-14.) A write to the VIP is a C-symbolic event exactly like any other —
the engine's own walk runs from it, by the same rules and in the same order,
and everything it reaches is used — except that the instructions it extracts
are not written to the C-symbolic output: they are handed to the callback.
Once the step's handlers have run, `callback(context, symbolic_data,
register_history)` is called with the [standard context](#the-context) of the
instruction after the write (`context.event` is `"vip"`) and `context.vip`:
`value` (what was written), `previous` (what the VIP held, when it is not an
object), `seq` and `previousseq` (the two writes' entries; 0 for one with no
history), `writepc` (the writing instruction), `pc`, `where` (`"register"`,
`"upvalue"`, `"slot"` or `"buffer"`), `limit`, `jcc_nested_max`,
`cb_nested_max`, `vip_nested_max` (what a path would be explored with),
`level` (0 for a write of the run, n for one on a path n VIP paths deep),
`path` (on an explored path of any kind), `vmlevel`, `writes` (so far) and
`history` (`#register_history`).

`symbolic_data` is what a [`csymcb`](#symboliccsymcblx-callback--previous-callback)
callback is handed for one event: `{ level, count, strings, bytes, code,
entries, events }` — each instruction's text, its bytes, all of them back to
back in the `code` buffer, and `entries`, each instruction's
[info table](#output) with `text`, `codeoffset` and `codesize`, in the order
the output would have had them: the write first, then its inputs depth first,
the last operand's chain first. `events` is this one event: `{ seq, index,
entry, pathway }`.

`register_history` is that event's pathway: every step of the walk, in walk
order, each with its `status` (`"surfaced"`; `"voided"`, `"poisoned"` or
`"forgotten"` under [`history_void`](#symbolichistory_voidlocation-mode-index--count) /
`history_forget`). A surfaced step is the same table as its entry in
`symbolic_data.entries`. On top of what `csymcb` gives, each entry says where
it is in `register_history` (`history`) and the local its register is
(`name`, where the debug info has one), and each of its `operands` the step it
came from (`index`) and its register's local (`name`).

**The walk does not go into history already used**, as no C-symbolic walk
does: what a C-symbolic event output (a call with T-sym arguments, a vread's
key) or an earlier write's callback was handed. Such an operand keeps its link
(`seq` for a T-sym, `history` for a register's history) and has no `index`.
Once the callback returns, **the whole chain the walk went through is
eliminated**, as an event's is once the level's callback has seen it: no walk
goes through it again. Every write to the VIP is computed anew, so each one
hands over only its own computation: a plain increment `vip = vip + 1` is one
entry, the `ADDK`, whose `vip` operand links to `context.vip.previousseq`; a
computed jump only its new instructions. Later events stop at what the
callback used, so the VIP's handler code never reaches the output through
them, and the listing names a value that comes from it with a placeholder
(`expr_N`). When no stop can be made for the callback (no debugger session,
or one four stops deep), the event still happens and its history is still
eliminated.

**What it returns.**

| returns | the run |
|---|---|
| `"ignore_jcc"` (or nothing, or anything that is not a table) | goes on as normal |
| `{value, "condition"}` (or `{value = ..., condition = ...}`) | explores the write as a jump's other side: the state is saved, the VIP is given `value`, and the program runs on from the instruction after the write for `execute_limit` instructions, nesting as the maxima allow; then everything is put back and the run goes on. Without a condition it is `VIP ~= <value>` |

The path is listed under a `vjump` entry made at the write, as the side not
taken, under the negation of the condition the callback gave — printed as it
is:

```lua
-- virtual jump: the VIP set to 6 (the run wrote 4), up to the limit; ended: return after 36 instruction(s)
if not (R[1] >= R[3]) then
	R[1] = 99
	return R[1]
end
```

`explored()` has it with `kind = "vip"` (its `jcc` is the vjump entry), and
`stats(LX).vip` counts `writes`, `asked` and `explored` since it was declared.
A buffer VIP's value is a number (anything else ends the path at once,
`ended = "error"`), and a read-only table's slot cannot be given one.

```lua
symbolic.vip(1, { ["local"] = "vip", proto = vm }, 2000, -1, -1, -1, function(context, data, history)
    for _, entry in data.entries do                       -- the write first
        for _, operand in entry.operands do
            if operand.name == "below" then                 -- the JLT handler's comparison
                return { context.vip.value == 4 and 6 or 4, "R[a] >= R[b]" }
            end
        end
    end
    return "ignore_jcc"
end)
```

`tests/symbolic_vip_runtime.cmake` pins it on a toy VM whose JLT reads its
destination from a jump table: every write is put to the callback, the first
JLT's event has the `csymcb` shape with the write first, its pathway the same
tables, the locals named, every index naming what it says, and what the
`rshift` call already output linked by seq, not walked; no entry is handed over
twice, and every increment is one entry; `{6, "R[1] >= R[3]"}` lists the path
that returns 99 under its condition while the control (`{4, ...}`, what the run
wrote) loops instead; `vip_nested_max` `-1`, `1` and `0`; and `symbolic.jcc`'s
`vip_nested_max` asks about the writes on a jump's side.

#### `symbolic.vmexit(LX)` → was it already / `symbolic.vmenter(LX)` → was it

**Purpose.** Real mode. Call `vmexit()` when an analyzer knows the VM has left
virtual operation — it is running code of its own that is not virtualized
(obfuscated host code, a native helper, a decoder) — and `vmenter()` when it
comes back. Both return whether real mode was on.

From the guest's next instruction after `vmexit()` returns (the debugger's own
code never counts):

- **Every instruction is a concrete event as it runs** — a `history` entry with
  `real = true`, its operation, its inputs and the register it wrote, emitted
  at once with the history its inputs had (so a walk back can still reach what
  ran before `vmexit`). An instruction that writes no register — a store, a
  jump, a return — is an entry of its own with the registers it reads.
- **Nothing it writes is linked into history.** A register, table slot, buffer
  run or upvalue it writes moves on to its **next index** as usual — `a[0]`
  before, `a[1]`, `a[2]` in real mode, `a[3]` after: the indices stay
  continuous — but that state leads nowhere. A later entry that reads it
  (`sub(R3[2], 5)`) has no history behind it, so a C-sym walk ends there.
- **There is no T-sym.** No symbol is read, no vcontext location is
  recognised, and no other event, exploration or callback probe fires: the
  instructions are the output. A register real mode writes loses any symbol it
  held.

`vmenter()` turns automatic C-symbolization off again: T-sym, events and
history commits as before. `stats()` reports `realmode` and
`realinstructions`. In [`decompile`](#decompiled-output-symbolicdecompile)
each real-mode instruction is a comment where it ran:
`-- [real] ADD R4 R5 R6 ; add 37, 30`.

```lua
-- the analyzer knows this routine runs unvirtualized: real mode while it runs
local helper
helper = xdebug.hookfunc(nativeHelper, function(...)
    symbolic.vmexit(1)
    local result = helper(...)
    symbolic.vmenter(1)
    return result
end)
```

`tests/symbolic_realmode_runtime.cmake` pins it: a whole call in real mode, and
a switch in the middle of one function with the indices checked across it.

#### `symbolic.origin(LX, register)` → info | nil

From a handler: the symbol a register of the stopped frame holds —
`{ seq, kind, label, value, concrete, history }` — or `nil` when it is concrete.
The probe for "is this a vreg read?".

#### `symbolic.history(LX, register | local [, limit])` → string
#### `symbolic.history(LX, table | buffer [, key | bit [, limit]])` → string

From a handler: the history of a register of the stopped frame (by number, or
by the name of a local live there) and of everything it came from. Given a
table or a buffer, the same is printed for each of its slots that has a
history, or for the one named (a buffer by any bit a write covers). The output
has one line per register, table slot and buffer slot, each write as
`operation(inputs)[index]{references}`. That is the walk C-sym would take, up
to `limit` entries (default 256):

```
R5: load(global buffer.readu8)[3]{1}->call(buffer.readu8[B4[16][0]], R6[3], R7[2])[4]{1}
B4[16]: load(16, R8[0])[0]{1}
T5[1]: load(R16[4])[0]{1}->load(T5[4][0])[1]{2}
R3/17: load(global tostring)[1]!->call(tostring, R4/17[1])[2]!
```

`{n}` counts the later entries that read a state; what holds it as its current
state (a register, a slot, a buffer run) is not counted. It is shown while the
entry is in memory. `*` marks a T-sym entry (a value of the virtual program),
`!` one already C-symbolized (where a walk now stops), `~` one a walk used up
but a [voided write](#symbolichistory_voidlocation-mode-index--count) kept from the
output (shown with what lies behind it until the level's
[callback](#symboliccsymcblx-callback--previous-callback) has seen the walk),
and `[?]` a state written by something the engine did not see. A register of an activation other than the
one the walk started in also says which: `R3/17` is register 3 of activation
17. Registers do not say a call depth: they did (`R5@2`, the entry fields
`level`/`vlevel`/`destlevel`, `; level 3, virtual level 2` in the text) until
2026-10-11, when the owner withdrew it — inside a VM there is no depth, a
virtual call only moves the virtual pc. A table is `T<n>`, a buffer `B<n>`, a declared
container `Stk#<n>`, and a function environment `env#<n>`. A slot is
`T3[13]` or `T3["name"]`, a buffer slot is its first bit (`B4[96]`), and a
library callee is named by its library (`buffer.readu8`, `table.remove`).

#### `symbolic.symbolized(LX [, format [, from [, count]]])` → entries

All emitted entries (from index `from`, at most `count` of them), each
`{ info, payload }`; `format` 1 (default) gives the annotated assembly text, 0
the instruction bytes — both made from the entry's stored bytes as it is read.
See [Output](#output). Entries are appended in bursts, one burst per concrete
event.

**Read a large output a page at a time.** The output is on disk past its
budget, but every entry `symbolized` hands out is a Lua table of its own: the
whole of a 3-million-entry run is 4.6 GB of them (measured on a Luraph v15 run,
whose `decompile` itself took 450 MB). Take `count` entries at a time —
`symbolized(1, 1, from, 100000)` — and let each page go before the next.

#### `symbolic.decompile(LX [, { minblock = n }])` → sources, assemblies

The virtual program as Luau, **one per thread**, each rebuilt from that
thread's output table alone: every concrete event a
statement in execution order; a block of `minblock` (default 20) or more
instructions that occurs twice or more is a function its copies call; the same
block back to back, split by a jcc, is a loop on that jcc; the run's side of a
jcc just goes on, and the side it did not take, when explored, is
`if not (<what the jcc evaluated to>) then ... end` there. Then the
decompiler's declaration pass. See
[Decompiled output](#decompiled-output-symbolicdecompile).
`symbolic.compile(LX)` is the same routine (its earlier name). Write it with
`writefile` from an [`xdebug.fend`](#xdebugfendcb--nothing) callback. There is no
`symbolic.assemble()` any more: `symbolized()` is the data.

It returns two tables, `sources[n]` and `assemblies[n]` for thread `n`: the
Luau source, and the assembly it was decompiled from — the same
reconstruction, before it became Luau. Threads are numbered as their output
tables are ([Output](#output)): 1, 2, ... in the order they first
C-symbolized something, so with one thread `sources[1]` is the program. There
is always a table 1, a header and nothing else when nothing was output.

```lua
xdebug.fend(function()
    local sources, assemblies = symbolic.decompile(1)
    for thread, source in sources do
        writefile("devirtualized." .. thread .. ".lua", source)
        writefile("devirtualized." .. thread .. ".asm", assemblies[thread])
    end
end)
```

**Why per thread** (owner, 2026-10-12). Two threads that run in turn —
coroutines resumed one after the other, `task.spawn`ed handlers — write their
entries one after the other into the whole output, so a single log of them
interleaved two programs instruction by instruction: no block repeated, and
no statement order held. Each thread's table holds its own entries only, in
the order its thread made them. `tests/symbolic_threadout_runtime.cmake` runs
one VM on two coroutines resumed a virtual instruction at a time and on the
main thread, and requires three programs, each whole, in order and alone.

The assembly is decompiled with the listing, not beside it: while the source
is written, each statement, call, loop, function, explored side and callback
is marked as a region, and the assembly names the lines of the listing each
one became. So the two read side by side — a line `; [n] <text>` in the
assembly is line `n` of `source`, word for word.

It has the listing's structure, the repeated regions already folded as the
listing folds them, with the instructions in place of the Luau:

- each function found by repetition is printed once, `F1:` ... `END F1`, under
  a banner with its lines in the listing, its size, how often it is called and
  its parameters and results; each copy is `CALL F1` (with the statements and
  instruction range that copy covered);
- each loop is one iteration between `LOOP` and `ENDLOOP`, with how many
  iterations ran and the jcc that splits them; the run is `main:` ... `END main`;
- under a jcc, each side explored is `EXPLORE taken|fallthrough (pc n)` ...
  `END` (with how the probe ended), or a comment that it was not explored, or
  that the [jcc callback](#branch-exploration-symbolicjcc) inverted
  it; under a call, each callback probe is `CALLBACK argument n` ... `END`.

A statement is the instructions C-symbolized for it since the statement
before, in execution order, in columns: `#seq  opcode  operands  ; note` —
the same instructions `symbolized(LX)` gives, so the `#n` of an operand is the
line marked `#n`. `[real]` marks an instruction [real mode](#symbolicvmexitlx--was-it-already--symbolicvmenterlx--was-it)
performed, `[not performed]` a call a probe did not. History entries (how a
concrete operand came to be) are not lines of their own, as they are not
statements of the listing.

Above each statement are the lines of the listing that are its own — not the
lines of a part inside it, so a jcc lists its comment and its `if ... then` /
`end` while the side explored inside lists its body. A container's opening
line carries its span (`LOOP    ; [28-36] repeat`,
`EXPLORE fallthrough (pc 46)    ; [8-24] if R2 < R1 then`,
`CALLBACK argument 1    ; its body [15-21] local R1 = 30`). Where a statement
has no line of its own, the assembly says why:

| annotation | means |
| --- | --- |
| `; [n] <line n>` | the line(s) the statement became (at most 8, then `... N more line(s)`) |
| `; written inside [a-b] <line a>` | a call the listing folded into the statement that uses its result (`print(f(x))`) |
| `; [n] until ...    (the loop's condition)` | the jcc that splits a loop's iterations: it is the loop's `until` |
| `; (no line of its own in the listing)` | nothing in the listing came from it |
| `(no statements: function(...) end in the listing)` | a callback probe whose body produced no statement |

```
; ======================================================================
; F1  [2-10] function F1()
; 24 instructions, called 4 times; 0 parameter(s), 0 result(s)
; ======================================================================
F1:
    ; [4] R3 = R1 + R2
    #355     GETTABLE      R9 R2 R10             ; read R[1] = 3
    #357     GETTABLE      R10 R2 R11            ; read R[2] = 4
    #358     ADD           R8 R9 R10             ; + #355, #357
    #359     SETTABLE      R8 R2 R7              ; write R[3] := #358 (7)
    ...
END F1

main:
    ; [14] -- jcc: the run went where not (R2 < R1) (the other side was not explored)
    #338     GETTABLE      R7 R2 R8              ; read R[2] = 4
    #340     GETTABLE      R8 R2 R9              ; read R[1] = 3
    #341     JUMPIFNOTLT   R7 R8 +34             ; if (#338, #340) jumps
    ; the other side was not explored
    ; [15] F1()
    CALL F1    ; a copy of it: 6 statement(s), instructions #342 to #409
    ...
    LOOP    ; [28-36] repeat
    ; 3 iterations of the same 27 instructions, split by the jcc #784; one iteration:
        ; [30] R8 = R13 * R12
        ...
        ; [36] until not (R11 < R12)    (the loop's condition)
        #781     GETTABLE      R7 R2 R8              ; read R[11] = 1
        #783     GETTABLE      R8 R2 R9              ; read R[12] = 3
        #784     JUMPIFNOTLT   R7 R8 +34             ; if (#781, #783) falls through
    ENDLOOP    ; until the jcc #784 goes the other way; [36] until not (R11 < R12)
END main
```

`tests/symbolic_repeat_runtime.cmake` checks every `; [n] text` of two
assemblies against line `n` of their listings.

#### `symbolic.explored(LX)` → list

One record per exploration: `id`, `kind` (`"jcc"`, `"callback"` or `"vip"`), `level`
(how deep it ran inside other explorations of its kind: 1 is a jump or a
callback of the real run, or a callback on a jump's path), `parent` (the
exploration it ran inside, if any), `thread` (the output table what it
symbolized is in; 0 when it symbolized nothing on a thread that had output
nothing yet), `jcc` (the jump's
seq), `call` and `argument` (for a callback: the call that received it and
which argument it was; for a VIP path, its `vjump` entry), `proto`, `pc`, `vpc`, `explored`
(`"taken"`/`"fallthrough"`/`"callback"`), `ended`, `error`, `instructions`,
`symbolized`, `endpc`, `endopcode`, `endline`, `endproto`, `trace`.

#### `symbolic.stats(LX)` / `symbolic.clear(LX)`

`stats(LX)` → `{ level, enabled, voided, poisons, forgotten, tsymstates, removed, instructions, nodes, live, symbolized, dropped,
heapshadows, containers, explorations, vip, threads, historynodes, rcfreed,
reclaims, held, gctime, livebytes, spilled, spilledbytes, segments,
segmentloads, loadedbytes, slots, buffers, bufferruns, outputsegments,
outputstored, outputstoredbytes, outputloads, outputbytes, outputreadinbytes,
outputindexbytes, instance_events, sc_events, sc_converted, traced_instances }`:
entries created
(`nodes`, of which `historynodes` were history), live after the last trace and
their bytes, freed by count (`rcfreed`, over `reclaims` safe points, `held` kept
by an instruction in flight at the last), and seconds spent tracing (`gctime`).
Then the disk store: records and bytes written, segment files, segments read
back (1 MB chunks), and bytes of them in memory now (the read-in region). Then the table
slots with a history, and the buffers with one and their runs of bits. Then the
C-symbolic output's segments: how many, how many on disk and their bytes (the
index's stored pages and runs among them), segments read back, bytes in memory
and in its read-in region, and the bytes of its index in memory. Then
[instance tracing](#instance-tracing-and-sc-symbolic-events): the instance
events made, the SC-symbolic ones among them and how many of those were
C-symbolized, and the instances it watches. With a
second argument, `stats(LX, true)`, a `memory` table also says what each of the
engine's stores holds in bytes, the process's committed bytes (`process`), the
Luau heap (`luaheap`) and the host's part of it (`luahost`), the host's
collections (`hostcollections`, `hostfreed`, `hostgctime`; see
[Invisibility](#invisibility)) and the guest's buffers (see
[Memory and the disk](#the-model)); `stats(LX, "heap")` also walks the heaps. `voided` counts the entries
walks used up without surfacing ([`history_void`](#symbolichistory_voidlocation-mode-index--count),
[`history_forget`](#symbolichistory_forgetlx-location-index--count)), `poisons` the voided indices the level
holds and `forgotten` the forgotten ones, `tsymstates` how many T-symbols carry
[limits](#symbolictsym_statuslx-container--limits--limits--nil), `removed` the slots and buffers
[`tsym_remove`](#symbolictsym_removelx-location---count) took out of its context.
`clear(LX)` drops the level's output and its exploration records
(registrations and live symbols stay); its callback starts again from nothing.

### Locations

The typed descriptors are listed under
[`vcontext`](#symbolicvcontextlx-descriptor---id-). These untyped forms are still
accepted; in `vcontext` a register or upvalue form means the **container held
there**, in `vregs` the register or upvalue **itself** — the ambiguity the typed
form removes.

| form | means | accepted by |
|---|---|---|
| `n` | register `n` of the frame a handler is stopped in (its prototype, every activation) | vcontext, vregs, vpc |
| `{register = n [, proto = P] [, name = s]}` | register `n` of every activation of `P` | vcontext, vregs, vpc |
| `{upvalue = n [, proto = P] [, name = s]}` | upvalue `n` (1-based) of every closure of `P` | vcontext, vregs, vpc |
| `{local = "x" [, proto = P] [, name = s]}` | the register of local `x` in `P` (needs `-g2`), **while `x` is live**: before the local's scope starts its register holds a call's temporaries or what an earlier frame left there, so a container rule matches nothing there, and a register vreg is read and written only in scope — and by the instruction that initializes it | vcontext, vregs, vpc |
| a table or buffer, or `{t, name = s}` | that object, by identity | vcontext |
| `{t, key [, name = s]}` | one table slot | vregs, vcontext |
| `{b, offset, width [, name = s]}` | a byte range of a buffer | vregs |
| `{fn, index}` | upvalue `index` of closure `fn` | vregs |
| a function | each of its upvalues | vcontext |

`P` is a Lua function, a profile address string (`"000001F3A2B0C8D0"`, this run
only), or a **fingerprint** table — `{sizecode=, maxstack=, params=, vararg=,
nups=, sizek=, sizep=, name=}`, any subset — matched against every prototype as
it first runs. Without `P`, the location refers to the prototype a handler is
stopped in.

### What becomes symbolic

Per instruction, before it executes (its results are committed with their real
values at the next step at the same call depth):

- **Registers.** `MOVE`, arithmetic, `CONCAT`, `NOT`/`MINUS`/`LENGTH`,
  `AND`/`OR`, the K forms: a node when any input is T-sym.
- **Tables.** A load from a context table is a vread; from any other table, a load
  node whose inputs are the table, the key and — if a T-sym was stored at that
  slot — the stored node (so values pass through the VM's scratch tables), and
  the write the slot's value came from. A store into a context table is a
  vwrite; into any other table (one that came out of a vreg included), the slot
  is shadowed and its history records the write.
  A `__index`/`__newindex` written in Lua runs as traced code and receives its
  operands' symbols as parameters; its return is the load's value.
- **Upvalues.** Shadowed whether open (the stack slot) or closed (the upvalue
  itself); values captured by `CAPTURE VAL` are shadowed on the new closure.
- **Globals.** A declared global is matched by name wherever code reads or
  writes it: `GETGLOBAL`/`SETGLOBAL`; `GETIMPORT` (`a.b.c` with `a` declared is
  a vread of `a` and one load per further name); an index of an **environment
  table** — the running closure's environment, the thread's globals, or a table
  either reaches through `__index` — so `getfenv().x` and `getgenv().x` are
  reads of `x`; and `rawget`/`rawset` on such a table. A field of the same name
  in any other table is not the global.
- **Declared slots through the raw functions.** `rawget(t, k)`/`rawset(t, k, v)`
  on a declared `{t, k}` slot are a vread/vwrite, the same as `t[k]`.
- **Calls.** [The call rule](#the-model) decides whether a call is an event. A
  concrete call is a boundary: its results are the call (`r37_2526` in the
  listing). A Lua call is transparent: arguments flow into the callee's
  parameters (varargs too), the callee is traced, and its return symbols flow
  back — joined to a call node, so a statement using the result shows the call.
  A result the callee returned **concrete** stays concrete, with the callee's
  history behind it: a VM helper's `return select("#", ...), {...}` hands back
  a count the interpreter loops on, and that loop is not a symbolic jump.
  For the VM's own use of a builtin — a callee that is concrete — the engine
  models `unpack`/`table.unpack`, `select`, `rawget`, `setmetatable`, `assert`,
  `pcall`/`xpcall`, and `rawset`, `table.insert`, `table.move` and the
  `buffer.read*`/`write*` accessors on a declared container or a registered
  buffer or range: they move vregs (*plumbing*), so their effect is in the
  vreads and vwrites they produce rather than in a call statement. `rawset`,
  `table.insert` and `table.move` into anything else are ordinary native
  calls. `select("#", ...)` is a count, never symbolic. When the *virtual
  program* calls the same builtin (the callee is a T-sym), it is an ordinary
  call.
  **The VM's `pcall` is a call of what it calls.** (owner, 2026-10-12; E7)
  `pcall(f, ...)` / `xpcall(f, h, ...)` with the builtin and `f` both concrete
  and `f` a Lua function — Luraph v15's wrapper running its interpreter — is
  no call event and puts no jump on its status: `f`'s parameters take the
  arguments' symbols, and what comes back is what `f` returned, the status
  concrete. (It was a `call pcall` event, so every virtual call read
  `pcall(<interpreter>, ...)` followed by four jumps on its results.)
- **The `debug` library.** See the next section.
- **Branches.** A conditional jump with a T-sym condition is a concrete event;
  the instructions after it are attributed to it until the next one.
- **Everything else** writes concrete values and clears its destinations' shadows.

Every shadow remembers the value it was made for. A slot overwritten by anything
the engine did not decode — a C function, an error unwind, a handler editing a
register — no longer holds that value, and is concrete again.

#### The `debug` library is not a way around it

`debug.setlocal` and `debug.setupvalue` change a register or an upvalue without
any instruction writing it, and `debug.getlocal`/`getupvalue` read one without
any instruction reading it. Untracked, a VM could move a vreg's value through
them and the engine would see neither the read nor the write. So the engine
models them (the guest's own calls; a handler's calls are the operator's and are
not traced):

| call | when the slot it names... | becomes |
|---|---|---|
| `debug.getlocal(level \| fn, n)`, `debug.getstack(level, i)` | holds a T-sym | a T-sym: the value returned carries the slot's symbol (through a `debug.getlocal(name)` move node when `moves` is on) |
| | is a declared vreg | a vread of it |
| `debug.getupvalue(f, i)` | holds a T-sym / is a declared vreg | a T-sym / a vread, as above |
| `debug.getlocals(level \| fn)`, `debug.getupvalues(f)` | per local / upvalue | the table's entries carry each slot's symbol |
| `debug.setlocal(level \| fn, n, v)`, `debug.setstack(level, i, v)`, `debug.setupvalue(f, i, v)` | holds a T-sym | a **concrete event**: a statement `debug.setlocal(name) = <v>` is output, with `v`'s history |
| | is a declared vreg | a vwrite of it |
| | holds nothing symbolic | transparent: the slot takes `v`'s symbol, as a `MOVE` into it would |

The slot is found as the VM finds it: the frame a level names or the innermost
frame running `fn`, the local live at that frame's pc (`luaF_getlocal`), the
upvalue's open stack slot or its closed value. `debug.getupvalue` follows the
executor convention — one result, the value — so the symbol is that result;
`debug.getlocal`'s is the second (`name, value`).

### Instance tracing and SC-symbolic events

(owner, 2026-10-16) Instance identity and parentage were the last concrete
information the engine did not symbolize: `workspace.Part.Name = "x"` was no
event unless a T-symbol reached it, and an instance the program built and
never used was no different from one it put in the game. Now an operation on an
Instance is an event by **what it does to the DataModel**, at every level
(`symbolic.options(LX, { instances = false })` turns it off). The engine asks
the environment about instances through an oracle (`InstanceOracle`,
`src/SymbolicEngine.hpp`) and sees every DataModel change the environment makes
(`noteModelEvent`), so nothing is hooked from Lua. **No symbolic event comes
from host state**: the debugger's own code is never traced (a hook the setup
puts on `print`, an instance it makes, connects or parents, is no event), and a
DataModel change it makes -- in the setup, in a callback, in an added method's
host body -- is never noted, so it cannot make the guest call it stopped at
read as a change (`tests/symbolic_hoststate_runtime.cmake`).

**Where an instance stands.** *In game*: `game` or a descendant of it now, or
it was when the program last changed it (one taken out of `game` stays
C-symbolic). *Watched* (parent-monitored): the program made it out of `game`.
*From a C-symbolic event*: watched, but made by a C-symbolic event (a T-sym
`Instance.new`), or its SC creation was C-symbolized since. Anything else is
*none*: an instance the program never made and never changed in `game`.

**What is an event.** The instance is the one a call is a method of (a
namecall's receiver, a method closure's first argument, a signal's instance) or
the one a store writes into:

| operation | in game | watched | none |
|---|---|---|---|
| `Instance.new(class, parent)` (or a method that makes an instance, `Clone`) | C-symbolic when what it made is in `game` | SC-symbolic when it is not; the instance is watched from then on | |
| a property store (`obj.Name = "x"`, `obj.Parent = p`) | C-symbolic | SC-symbolic | nothing |
| a method that changes it or something in it (the DataModel changed under it during the call: `Destroy`, `ClearAllChildren`, `SetAttribute`, ...) | C-symbolic | SC-symbolic | nothing |
| an effect: fires, waits or sends (`FireServer`, `FireClient`, `FireAllClients`, `InvokeServer`, `InvokeClient`, `Fire`, `Invoke`, `WaitForChild`, `Wait`, `Kick`, `Teleport`, `SetCore`, `SetCoreGuiEnabled`, `firesignal`, `fireclickdetector`, `fireproximityprompt`, `firetouchinterest`) | C-symbolic | nothing: it changes no instance state | nothing |
| a query (`FindFirstChild`, `Raycast`, `GetChildren`, a property read) | nothing — it is in history; `vreg = workspace:FindFirstChild("Part")` is a vwrite and traces it | nothing | nothing |
| a registration: hands it a Lua function (`Connect`, `Once`, `BindAction`, `BindToRenderStep`, ...) | C-symbolic, the function probed at once | SC-symbolic, the function **deferred** | nothing, never probed |

An instance event's walk is a C-symbolic walk like any: the call (or store) with
its receiver and arguments, and every register's history back to where it
began — `workspace.Part` is traced through the index that reached it. Its
results carry no T-symbol: what the program does with an instance is decided
by these rules, not spread by T-symbols. A call or store that is a T-sym event
already is left as it is.

**SC-symbolic (shadow-concrete) events.** An event that would be C-symbolic if
something else held. Its walk runs exactly as a C-symbolic event's — traced, its
history used up, its entries output in their place — but each entry is marked
with the SC event's id, and until the event is **C-symbolized** it is a shadow:
`symbolic.decompile` leaves it out. Listings show the mark: an entry's info has
`sc` (the id) and `shadow` (whether it still is one). The csymcb callback is
handed SC walks like any, marked so. An SC event is C-symbolized when:

1. **A C-symbolic walk depends on it.** A later event's walk reaches an entry
   an SC walk made or used: a vwrite of the instance, a call it is an argument
   of. Every SC event that made or used that entry is C-symbolized — all the
   operations on an instance use its register, so `vreg = p` brings `p`'s
   creation and changes with it — and each C-symbolizes the SC events its own
   walk stopped at, so its history line is whole.
2. **Its instance reaches `game`.** On every parent change the engine looks at
   the instances it watches; each now in `game` (itself or through an ancestor
   parented there) has every SC event about it C-symbolized, in place.

**Callbacks on instances.** A function handed to an instance is simulated
(`symbolic.callbacks`) only where its registration is C-symbolic, because then
the registration is in the output and a generated function for it is required:

- in `game` (`workspace.ChildAdded:Connect(f)`), or made by a C-symbolic event:
  probed at once, as `signal:Connect(function(...) <what the probe found> end)`;
- on a watched instance (`Instance.new("BindableEvent").Event:Connect(f)`):
  **deferred**. When the instance becomes C-symbolic — it reaches `game`, or its
  creation is C-symbolized by a dependency — every function still connected is
  probed, one after another, and its registration **resurfaces** where it was
  made: the listing reads `event:Connect(<generated>)` at its place, with no
  continuity error. The probes run at the next step's end, on whichever thread
  made the instance C-symbolic, but each writes into the output table of the
  thread that registered it, under its own registration. The callbacks
  callback is asked about each, with the registration's walk, as for any. One
  disconnected by then is not simulated; its registration still resurfaces
  when its instance reaches `game` (every SC event about the instance does),
  with the function as it is (`event:Connect(fn_XXXX)`);
- on any other instance: never.

A callback member stored on an instance (`OnInvoke = f`) is a property store
under the table above; it is not probed (as before).

**Every level.** An instance event is not tied to a level's T-symbols, so every
enabled level makes it and every level's callbacks callback (and jcc callback)
is asked about the same event. That is intended; a callback that must act once
should keep its own note.

#### A redirect hook is C-symbolic

`hookfunction(print, function(...) ... end)` returns nothing a vwrite could
hold, so without a rule its effect would never surface. `hookfunction` and
`replaceclosure` of a C function the environment exports — `print`, `warn`,
`table.sort`, anything not the guest's own (a `newcclosure` wraps a guest
function: that one is the guest's, and symbolized normally) — and
`hookmetamethod` of such a metamethod are C-symbolic events, T-symbols or not,
and the hook is probed by every level's callbacks callback: the listing reads
`hookfunction(print, function(...) <what the probe found> end)`. Every redirect
is in plain sight.

`tests/symbolic_instances_runtime.cmake` runs one block per rule (made in game;
never in game; parented later; a subtree; deferred and immediate Connects; a
vwrite depending on an SC creation; a query and an effect; a remote out of
game; a hook) and its control with `instances = false`.

### Branch exploration (`symbolic.jcc`)

The not-taken side of a jump is run **for real, in place**: the engine snapshots
the thread, points the jump's frame at the other target, runs the interpreter
re-entrantly from inside the step hook, and when the path ends puts everything
back exactly — then the program takes its real side. What the path symbolized is
kept, marked `speculative` with its exploration id, and attributed to the jump.

**What is restored.** The thread's whole stack, every CallInfo, `top`/`base`, the
C-call counters, status, `namecall`; every table the path wrote — through any
instruction, any `__newindex` chain, or a mutating builtin (`table.insert`,
`remove`, `sort`, `move`, `clear`, `freeze`, `rawset`, `setmetatable`) — restored
to its exact **layout** (array and hash sizes, node order, free pointer,
metatable, readonly flag), so `#t` and `pairs` order are unchanged; every buffer
the path wrote; every closed upvalue it wrote, and open upvalues on other
threads' stacks; upvalues it opened are closed and unlinked, and ones it closed
are reopened. The engine's own shadows are journaled and rolled back too. The GC
does not run during the path, the interrupt (the scheduler, deadlines) is held
off, and timers neither count the path's instructions nor fire on it. The
engine's own history is kept on the path as it is on the run: an entry
nothing refers to any more goes (owner, 2026-10-13; O3), and past `memory` the
oldest history goes to disk, read back where a walk meets it (owner,
2026-10-14). What the snapshot and the journals will put back -- the shadows,
the heap, slot and buffer histories as they were, the T-symbol limits changed
-- are roots, so none of it is freed or moved; a slot or buffer history the
collection prunes on a path is journaled first and put back. A walk reads a
stored entry at the moment it meets it, so it C-symbolizes the same entries in
the same order wherever the history is (it used to walk what was in memory
first). The debugger's own garbage -- a callback's context and data on the path
-- is freed after each callback, the path's snapshot being among the
collector's roots. What `pathmemory` still ends is a path whose Lua heap grows:
the guest's objects stay in memory until the path is put back.

**What a path may not do.** Anything whose effect lives outside that state:

| the path... | outcome |
|---|---|
| calls a C function not known to be pure or mutating-and-restorable | replaced by a stub returning nothing, the call recorded as `skipped` (or the path ends, with `skipimpure = false`) |
| calls `pcall` / `xpcall` | a call, not a callback: a Lua function it calls runs as the path's own code (owner, 2026-10-12; E4 — they were stubbed, so no path and no callback probe could enter a Luraph v15 virtual function, whose wrapper `pcall`s its interpreter); a C function is decided by the rows above, an impure one replaced by the stub, so the protected call returns `true` |
| calls `print`, `task.*`, coroutines, Instance methods, `math.random`, hooked functions... | as above |
| enters debugger code (a hook body) | ends: `debugger-code` |
| stores into userdata/strings/vectors/buffers by index, or into a table whose `__newindex` is a C function | ends: `userdata-store` / `c-newindex` |
| returns from the frame of the jump | ends: `return` (after symbolizing the return) |
| raises | ends: `error`, with the message |
| runs `limit` instructions | ends: `limit` |
| holds `pathmemory` more Lua heap than when it started (the guest's objects; history goes to disk) | ends: `memory` |
| (the jump's outcome needs a metamethod or a generator to decide) | not explored: `undecidable` |

Pure builtins are all of `string`, `math` (except `random`/`randomseed`),
`bit32`, `utf8`, `vector`, the `buffer` reads, `table.concat`/`pack`/`unpack`/
`find`/`create`/`clone`/`maxn`/`getn`/`isfrozen`, and `type`, `typeof`,
`tostring`, `tonumber`, `rawequal`, `rawlen`, `rawget`, `next`, `ipairs`,
`pairs`, `select`, `getmetatable`, `getfenv`, `newproxy`, `error`, `assert`;
add more with `options({ pure = {...} })`.

**Nested exploration.** With `symbolic.jcc(LX, count, cb_nested_max, jcc_nested_max, vip_nested_max)` a symbolic jump
met on an explored path is explored too, from that path's state: the explored
side of the explored side. `jcc_nested_max` is how many such levels: `-1`
explores the run's own jumps only, `0` every level there is. Each nested path snapshots the path it is on and puts
it back when it ends, so the outer path carries on exactly where it was. Past
`jcc_nested_max` a path takes its jumps as they fall, until its `count` runs out —
in `decompile` such a jump is `-- jcc: the run went where ... (the other side
was not explored)`. `explored()` says where each one ran (`level`, `parent`),
and `symbolic.decompile(LX)` nests the `if` blocks of the sides not taken the same
way — so three levels of branches reached only down untaken sides come out as
three nested blocks. `tests/symbolic_jccnest_runtime.cmake` runs one program at
`jcc_nested_max` -1, 1, 2 and 0 and requires each to see exactly as deep as it
may (0, no limit, the whole program).
A callback handed to C on an explored path is probed `cb_nested_max` levels
deep, with the path's limit (`tests/symbolic_cbthread_runtime.cmake`).

**An error ends a path, not the run.** Whatever a path raises — a stubbed call's
missing result, arithmetic on a register the real run never filled — ends that
exploration (`ended = "error"`, with the message) and the program goes on as it
would have. A path that stops part-way still shows the shape of what it reached.

`tests/symbolic_rollback_runtime.cmake` explores every branch of a guest whose
untaken sides reshape tables, write globals, upvalues and buffers, swap
metatables, create closures, call `print`/`math.random`/`task.spawn`/coroutines,
and fail — and requires its output to be byte-identical to a run with no
debugger. It found that `table.move` with an explicit `nil` destination writes
argument 1; every table and buffer argument of a mutating builtin is saved now.

### Callback inspection (`symbolic.callbacks`)

A VM that hands a virtual function to the host — an event handler, a hook, a
deferred task — leaves the VM there: when the host calls it, the VM is entered
again with new state, and context crosses with the arguments. A run that never
fires the event never shows that code. So with `symbolic.callbacks(LX, limit,
cb_nested_max, jcc_nested_max, vip_nested_max [, cb])`, every Lua function passed to a C
function is **run as soon as it is handed over**: on a thread of its own, with
the arguments the callbacks callback gives (none without one), as an
exploration of up to `limit` instructions, with exactly the rollback a branch
exploration has. What it symbolizes is kept and attributed to the call that
received it; then everything is put back and the program goes on — the
program's output is byte-identical to a run without it.

- **Its own thread** (owner, 2026-10-12). Roblox starts an event handler on a
  new thread: nothing of the code that fired the event is on its stack —
  `debug.info(2, "f")` is `nil` there — and it has only what the function
  carries, its upvalues and its own environment. A probe does the same: a new
  thread of the same Lua state (`lua_newthread` of the registering thread, so
  the same globals, and every hook and global applies as before), run on the
  same OS thread, with no parallelism, and an engine state of its own (its
  registers' shadows start empty). An upvalue still open on the registering
  thread's stack is that thread's register, so T-syms and history cross
  through it both ways. What the probe C-symbolizes goes in the output table of
  the run's thread it came from, at the call that received the function. The
  thread is reset and let go when the probe ends.

- **Which calls.** Any C function the program calls with a Lua function among
  its arguments — `hookfunction`, `coroutine.wrap`, `task.spawn`/`delay`,
  `setmetatable` with a method, anything. Builtins that call the function right
  away anyway (`pcall`, `xpcall`, `table.sort`, the pure library) are left out:
  it runs for real. Debugger functions are never probed. **A function handed to
  an instance** (`signal:Connect`, `BindAction`, ...) follows
  [instance tracing](#instance-tracing-and-sc-symbolic-events) (2026-10-16):
  probed only where its registration is C-symbolic — the instance is in `game`
  or came from a C-symbolic event — deferred until then when the program made
  the instance out of `game`, and never otherwise.
- **Nesting.** A callback registered inside a probe is probed in turn, inside
  it, `cb_nested_max` levels deep (`-1`: only the ones the run registers);
  past that it is left alone. A jump inside a probe is explored
  `jcc_nested_max` levels deep, so a handler's branches come out too, and a
  write to the VIP `vip_nested_max` levels deep; the jcc callback is asked
  about them as about any. Both counts, and the limit, are the outermost
  exploration's: `symbolic.callbacks`' for a callback the run registered,
  `symbolic.jcc`'s for a callback handed over on a jump's explored path — or
  what the jcc callback returned for that path.
- **Errors.** A probe that raises ends there — `explored()` says `ended =
  "error"` with the message — and the program carries on as it would have.
  What the probe reached before the error is still output.
- **Output.** A callback that symbolized something is written into the call
  that received it, as a function: `R8 = R7(function(...) ... end)`. One that
  symbolized nothing is `function(...) end`. A call that is no event by itself
  is output only when its callback symbolized something.

`tests/symbolic_callbacks_runtime.cmake` hands a toy VM's virtual functions to
`coroutine.wrap`, which never calls them, with `callbacks(count, 1, 1)`: a
level-1 handler with a branch of its own (explored inside the probe), a level-2
handler it registers, a level-3 one past `cb_nested_max` (never run), a handler
that raises, and a plain function with nothing symbolic in it.
`tests/symbolic_cbthread_runtime.cmake` gives the probe its arguments from the
callbacks callback, which also changes a constant the function closes over:
the probe runs on a thread that is not the registering one, whose outermost
frame is the function's closure, it sees the arguments and the constant, and
the program's own later call of the function does not; `jcc_nested_max` and
`cb_nested_max` each gate their kind.

### Output

**Each thread has its own output table** (owner, 2026-10-12); together they
are the whole output, which `symbolized(LX)`, `csymlist` and `csymcb` read in
the order it was made. Threads are numbered 1, 2, ... in the order they first
C-symbolized something, and every entry says which table it is in (`thread`).
A walk's entries go where its event's thread is, history made on another
thread included; a callback probe writes into the table of the run's thread
that registered the function. `symbolic.decompile(LX)` rebuilds each table
apart, one program per thread; `clear(LX)` starts the numbering again.

`symbolic.symbolized(LX)` returns entries `{ info, payload }`:

| `info` field | meaning |
|---|---|
| `seq` | execution order (global, all threads) |
| `thread` | the output table it is in: its thread's number |
| `kind` | `vread`, `vwrite`, `op`, `load`, `store`, `call`, `jcc`, `return`, `origin`, `move`, `history` (with the operation in `label`: `load`, `add`, `index`, `call`, ...), or `vjump` (a write to the [VIP](#symbolicviplx-location-execute_limit-jcc_nested_max-callback_nested_max-vip_nested_max-callback--true) explored with another value: `label` the condition, `value` the values) |
| `virtual` | `true` for a T-sym entry, `false` for a history entry |
| `dest`, `version` | the register it wrote and which write of it (`"R3"`, `2`) |
| `object`, `slot`, `slotversion` | the table or buffer it wrote (`"T3"`, `"B4"`, `"Stk#5"`), the slot (`"T3[13]"`, `"T3[\"name\"]"`; a buffer's is the first bit it wrote, `"B4[96]"`) and its index in that slot's history |
| `opcode`, `pc`, `line`, `proto`, `address` | the Luau instruction (its opcode read from its stored bytes), and its address in its prototype's code |
| `frame` | the activation it ran in (a serial per call) |
| `vpc`, `vfunc` | the virtual pc and virtual function (with `symbolic.vpc`) |
| `vframe` | the activation of the frame the vpc rule matched (its frame serial) |
| `deps` | the seqs of the entries it consumed, history included |
| `operands` | in order: `{ seq = n [, result = k] }` for a symbolic operand (`result` = which return of a call), `{ value = "..." }` for a concrete one; either with `register`/`version` (the state read, `R5`/`2`), `history` (the entry that state came from) or `slot` (an object slot read, `T3[13]`, at `version`) |
| `vreg`, `container` | for a vread/vwrite: its label (`Stk[3]`, `Env.print`, `Mem[4]:u32`, `debug.setlocal(b)`) and container id |
| `value` | the value read, written, loaded or returned |
| `label` | callee / operation / method name, for other kinds |
| `object`, `key` | for a vread/vwrite: the table or buffer itself (while it lives) and the slot's key (a number, string or boolean) |
| `event` | `true` on the C-symbolic event itself — the entry its walk started from; the others are its history |
| `taken`, `target`, `fallthrough` | for a jcc: the outcome and both targets (instruction indices, from its bytes) |
| `calleeframe` | for a call into Lua: the activation it created |
| `speculative`, `exploration` | produced on an explored path |
| `real` | an instruction run in real mode ([`vmexit`](#symbolicvmexitlx--was-it-already--symbolicvmenterlx--was-it)) |
| `skipped`, `plumbing`, `hoststore` | a stubbed call; a builtin the VM moved vregs with; a store a C `__newindex` received |
| `inverted` | for a jcc: the jcc callback inverted it (`"!"`), so `taken` is the side the program was not going to take |
| `sc`, `shadow` | an entry an [SC-symbolic event](#instance-tracing-and-sc-symbolic-events) output: its id, and whether it is still a shadow (left out of `decompile`) or was C-symbolized |

`payload` is the instruction as annotated assembly
(`ADD R8 R9 R10 ; + #3, #4`) or, with format 0, its bytes (4, or 8 for a
two-word instruction). An entry is stored as those bytes and its symbol
information (see [Memory and the disk](#the-model)); the text is made from them
when the entry is read. An entry no longer carries `closure`, `depth`, `thread`
or the scope fields (`jcc`, `branch`, `first`, `jccpc`, `scopepc`, `jccdepth`,
`jccframe`).

### Decompiled output (`symbolic.decompile`)

`symbolic.decompile(LX [, { minblock = n }])` turns those entries into Luau, through
the same AST and declaration pass as [`--decompile`](../README.md). **It does not
use the call depth.** Inside a VM there is none: everything is one dispatch
loop, and a virtual call only moves the virtual pc to the start of the callee.
So the structure is rebuilt after the run from the log alone (the owner's
design, 2026-10-11):

- **The log.** Every emitted entry is an instruction (a `history` entry is not,
  unless real mode made it one). A statement — a vwrite, a call, a jcc, a
  return, a store a C `__newindex` received — with the instructions made for it
  since the statement before it is one step, weighing that many instructions.
  The statements of the run, and of each explored path, are in execution
  order.
- **Functions.** A block of `minblock` (default 20) or more instructions that
  occurs two or more times in the run **exactly the same** — the same
  operations on the same virtual registers and constants; the values flowing
  in may differ, and which table instance a register file or an argument pack
  is does not count — is a function, `F<n>`, numbered by when the run first did
  it. It is printed once; every copy, the printed one included, becomes a call.
  What the block reads from before it are its parameters (`arg1, ...`, passed
  as each copy had them, and a constant that differs between copies is one
  too); what the code after a copy reads from inside it are its results
  (`local F3_2, F3_2_2 = F3(...)`, the function ending in `return`). A block
  never starts with a jcc: a jcc just before the function's code stays above
  the call. Only the run's own log decides what repeats — an explored path
  re-runs the code after its jcc, so a block the run did once would look
  repeated — but a copy on an explored path is a call all the same. Longest
  blocks are taken first; a shorter one repeated inside the printed copy of a
  longer one becomes a call inside it.
- **Loops.** The same block back to back, each copy split from the next by the
  same jcc, is one loop on that jcc's registers:
  `repeat <one iteration> until not (<what held at the jcc>)`, with a comment
  giving the iteration count. An iteration shorter than `minblock` still makes
  a loop when enough of them run back to back to make two blocks of
  `minblock`. Copies back to back with no jcc between are calls, not a loop.
  Loops are found first, inner ones before the loops around them.
- **JCCs.** A symbolic jump may be the VM's own (an opaque predicate) or the
  virtual program's, and nothing tells the two apart, so the run's own side is
  not wrapped in an `if`: the listing simply goes on the way the run went. When
  the other side was explored, that path is
  `if not (<what the jcc evaluated to>) then <the code that ran there> end`,
  after a comment saying it is a jcc evaluation up to the probe's limit, and
  nested as the explorations nested (a double negation is folded):

  ```lua
  -- jcc evaluation, up to the limit: the side not taken; ended: return after 22 instruction(s)
  if Stk0 < 2 then
  	return Stk0
  end
  ```

  One that was not explored is
  `-- jcc: the run went where R1 < R2 (the other side was not explored)`.
- **Registers.** A register file printed in one place only — a Luraph
  activation's own, inside the function it ran — is that place's locals
  (`local Stk3`). One printed in several places — a flat VM's single register
  file, or a caller's that a function's block writes and the code after the
  call reads — is the VM's state, so its registers are globals (`R10`).
- **Containers.** A slot of a container reached through an upvalue — shared by
  every activation, like the virtual upvalues or the globals — stays indexed
  (`Up[0]`, `Env.print`); a declared global is itself (`counter`); a buffer vreg
  is a local named after its range (`Mem_4_u32`).
- **Calls.** A C call used once is written where it is used (`print(V1)`),
  otherwise named by its site with all its results
  (`local r37_2526, r37_2526_2 = Stk6(Stk7, Stk8)`) — and so is one a function
  takes or returns, so that it runs where it ran. A call a path did not perform
  is followed by `-- (probe: not performed)`; a closure the VM built is `V<n>`
  (the virtual function, by first appearance); a `debug` write is the call it
  was (`debug.setlocal(b, V1 + 1)`).
- **Returns.** The virtual program's own return is a comment where the run went
  on past it (`-- returns Stk1`); at the end of an explored path or a callback
  it is the `return` it was.
- **Callbacks** are functions in the call that received them
  ([Callback inspection](#callback-inspection-symboliccallbacks)).

`decompile` also returns that reconstruction as Luau assembly, before it
became Luau — see [`symbolic.decompile`](#symbolicdecompilelx---minblock--n---sources-assemblies).

The header says how much was found:
`-- symbolic.decompile(): thread 1: 740 entries, 60 statements; 1 function(s) and 1 loop(s) rebuilt from blocks of 20+ instructions repeated; 0 probe(s)`.
The result parses: every test that writes one runs it back through
`--decompile`, and `tests/symbolic_repeat_runtime.cmake` runs one — a flat VM's
— and requires it to print what the program printed.

### Events: `jcc`, `symjcc` and `timer`

`xdebug.connect("operation", cb, "jcc")` fires on every conditional change of
control flow (the fifteen jump forms, both numeric for-loop tests, the generic
for-loop test, `CMPPROTO`); `"symjcc"` only on those whose condition is a T-sym.
Both put a `context.jcc` table on the context: `pc`, `target`, `fallthrough`,
`taken` (predicted, absent when a metamethod or generator decides it),
`symbolic`, and `levels` — the [VM levels](#vm-levels-nested-vms) it is
symbolic at (`{1}`, `{2}`, `{1, 2}`; `symbolic` is true when any is). Call
`symbolic.jcc(LX, limit)` there to explore it at level `LX`. For whole-program
exploration prefer the `autojcc` option: it explores natively, with no handler
per jump.

`xdebug.connect("timer", cb, "clock" | "count", amount)` is the way to bound a
run; it is described with the other connect kinds in
[`connect("timer", ...)`](#timers). For symbolic
execution what matters is the order: a timer for an instruction is checked only
after every registration's handler for it has run **and** any exploration
scheduled for it has finished, so a timer handler sees the output complete up to
that instruction, and `fexit` from it ends the run with nothing half-done.

### Performance

Measured 2026-10-10 on a 27-million-instruction loop whose accumulator is
live for the whole run. This is the worst case: every instruction is a write,
and none of the history can be let go.

| mode | time | vs `--debugger` |
|---|---|---|
| no debugger | 0.09 s | — |
| `--debugger`, nothing registered | 0.80 s | 1.0x |
| `accelerate`, history cut at the horizon (`spill = false`) | 11.2 s | 14x |
| `accelerate` (the default: past half its memory, history goes to disk) | 18.8 s | 24x |

In the default run, 24 million entries were freed by count and 1.5 million were
written to disk. The IronBrew fixture devirtualizes in 0.24 s. The
history is the extraction, so there is no cheaper mode that still recovers
anything. To keep the cost to the VM, enable the engine from the hook that
captures the vregs rather than at the start of the run. A *wrong* context guess
that makes the VM's dispatch symbolic is the other expensive case, because every
instruction then makes a T-sym node. Profile first (the profiler does not need
the engine enabled), and put a timer on any run you are not sure ends.

### Pitfalls

- **Inlining.** At `-O2` (the default, as on Roblox) Luau inlines small local
  functions into their callers; an inlined function's prototype never runs, so no
  rule naming it matches. Obfuscated VMs are rarely small enough; your own test
  programs are. Call them through a table, or run with `-O1`.
- **Addresses change every run.** Use fingerprints across runs.
- **A rule names a register, not a local.** If the VM reuses the register for
  something else, the rule follows the register. `{local = ...}` resolves to the
  register live at the stopped pc.
- **Super-operators.** An obfuscator that fuses several virtual instructions
  into one handler advances its pc inside the handler; attribution follows the
  pc value at each node, so a fused handler's statements spread over consecutive
  vpcs as they should.
- **`-O2` folds.** A constant upvalue or local may be folded into the code that
  uses it; writing it then changes nothing (the same effect as for
  `debug.setlocal`).
- **Explorations are paths, not proofs.** A path runs with the real state of the
  moment; a stubbed impure call returns nothing, so a path that depends on its
  result usually ends in an error. That is expected.
- **An empty output is not "nothing ran".** Output only exists at concrete
  events. A binding that never makes a vwrite, a C call with a symbolic
  register, or a symbolic jump produces nothing however much it tracked; check
  `stats().nodes` (tracked) against `stats().symbolized` (output) before
  concluding the context is wrong.
- **A timer cannot interrupt C.** Timers are checked on guest instructions. A
  guest sleeping in `task.wait` or inside one long C call runs none, so a clock
  timer fires on its first instruction afterwards, not at the deadline.
- **Where history stops.** It stops at a value written by a C function other
  than the table and buffer library, and at a value passed between coroutines.
  It stops at a buffer written by `buffer.writestring` with a number instead of
  a string, and past 4,096 slots in one `table.insert`/`remove`/`move`/`sort`/
  `clear`. With `spill = false` it also stops at anything past the horizon
  (`#seq`). The 65,536 most recent table slot writes and closed upvalues are
  kept as roots, and older ones lose their link. When more than 65,536 runs of
  buffer bits are live, the buffers written longest ago lose theirs.
- **The disk store grows with the run.** Stored history is never rewritten:
  what a long run stores stays on disk until the process exits. A walk deep
  into stored history reads segments back one at a time, which is disk-bound;
  `stats().segmentloads` says how often it happened.
- **History starts when the engine is enabled.** `accelerate(true)` records
  every write from that instruction on, bound or not. Enabled at the start of
  the run, it also records the way into the VM. Enabled from the hook that
  captures the vregs, it does not. `accelerate(false)` clears it.
- **Every level is a whole engine.** Each [VM level](#vm-levels-nested-vms)
  runs on every instruction and keeps its own history: two levels cost about
  twice one, in time and in memory (`memory` is per level). A level's callback
  builds a full context each time it is called — once per instruction that
  C-symbolized something there — so on a level with a lot of output it is the
  callback, not the engine, that dominates. Remove it (`csymcb(LX, nil)`) once
  it has found what it was looking for.

### The engine's invisibility

`symbolic` is held in the registry, in the debugger's memory category, and placed
into the debugger's environment explicitly, exactly like `xdebug`; the guest
cannot name it, enumerate it, find it with `getgc`, or reach it through
`debug.getregistry()`. `tests/debugger_stealth_runtime.cmake` runs its attacker
a fourth time with the engine accelerating, profiling and exploring, and requires
all 338 observations to match a run with no debugger. An exploration leaves no
trace in program state — the rollback test proves that — but it does take time,
and strings it interns are allocated in the debugger's category (timing and GC
accounting, outside the threat model, as for the debugger itself). Modelling the
`debug` library reads the guest's calls; it never changes what they return or
write.

### Worked example: IronBrew 2

`tests/fixtures/symbolic_ironbrew_obfuscated.lua` is IronBrew 2.7.0's output for
`symbolic_ironbrew_source.lua`; `symbolic_ironbrew_setup.luau` devirtualizes it
using only what a profile run reported (see its header), and
`tests/symbolic_ironbrew_runtime.cmake` checks the listing, which the setup
writes with `writefile` from `xdebug.fend`. Parts of it, next to the source:

```lua
-- source                               -- symbolic.decompile(1)[1]
repeat                                  -- loop: 15 iterations of the same 5 instructions, split by a jcc; it went on while not (Stk13 < 20)
  acc2 = acc2 - 3                       repeat
until acc2 < 20                             Stk13 = Stk13 - 3
                                        until Stk13 < 20

local c = 0                             -- F11: 20 instructions, called 2 times
return function(step)                   function F11()
  c = c + (step or 1)                       local Stk0 = Stk10
  return c                                  local Stk1 = Up[0]
end                                         -- jcc evaluation, up to the limit: the side not taken; ...
                                            if not Stk0 then
                                                Stk2 = 1
                                                Stk1 += Stk2
                                                Up[0] = Stk1
                                                V6_Stk_0 = Stk1
                                                Stk1 = Up[0]
                                                return Stk1
                                            end
                                            Stk2 = Stk0
                                            Stk1 += Stk2
                                            Up[0] = Stk1
                                            V6_Stk_0 = Stk1
                                            Stk1 = Up[0]
                                            -- returns Stk1
                                        end
```

The loop came from an explored path, where it ran 15 times; on the run it ran
five times, short of two blocks of 20 instructions, so it stays unrolled there.
`Up[0]` is the virtual upvalue `c`, shared by every activation; `V6_Stk_0 =
Stk1` is IronBrew's upvalue proxy writing the captured `c` back into
`counter`'s (virtual function V6's) register file; `step or 1` is the jcc on
`Stk0`, whose other side was explored. The counter ran its block twice the
same way (`c(5)`, `c(10)`), so it is a function; `c()` took the other side
and is not a copy.

`fib(10)` is recursion, and only exact copies make a function: each `fib(k)`
does a different amount of work, so there is no single `fib`. What repeats is
each whole subtree, `fib(8)` twice, `fib(7)` within it and once more, and so
on: functions `F1` to `F9`, each calling the smaller ones, with each descent
down `n - 1` fused into a loop on `n < 2`:

```lua
repeat
	local Stk1 = Up[0]
	local Stk2 = Stk0 - 1
	r6_1615 = Stk1(Stk2)
	Stk0 = Stk2
	-- jcc evaluation, up to the limit: the side not taken; ended: return after 22 instruction(s)
	if Stk0 < 2 then
		return Stk0
	end
until Stk0 < 2
```

`r6_1615 = Stk1(Stk2)` is the virtual program calling its own virtual
function: IronBrew's `CALL` handler calls the closure the VM built, before the
callee's code (which follows it in the log, as the callee ran).

### The tests that pin it

| test | pins |
|---|---|
| `symbolic-api` | every routine above does what this section says (33 checks), including that `decompile()` parses, `compile()` is the same, and `assemble` is gone |
| `symbolic-calls` | the call rule (C-closure + T-sym register; a constant `print` and a discarded Lua call never appear; a used Lua call appears inside its statement) and the `debug` get/set modelling |
| `symbolic-timer` | `count` and `clock` timers end an endless run, and the listing survives the `fexit` |
| `symbolic-threads` | 300 coroutines each get an engine, and lose it when collected, while their output stays |
| `symbolic-spill` | under a 2 MB budget, most of a 90,000-entry history goes to disk in 64 KB segments and comes back, within a 128 KB read-in region, when the walk reaches it; the output (itself in 256 KB segments, most stored to disk) is identical to keeping it all in memory; the files are gone after the run. The same context declared at a second level: it spills to its own segments and C-symbolizes exactly what level 1 does |
| `symbolic-history` | `symbolic.history` names registers `R7` (another activation's `R7/17`), with no call depth. Slices reach back to constants. Table-index histories (`T3[13]: load(R7[3])[0]{1}`) and per-bit buffer histories (a read inside a write, a read over two writes, `writebits`) are in their format. `table.sort`/`remove`/`move` write slots, including `load(nil)`. A store into a vreg's table is not an event but is in the slice that reads it. A branch nothing used is kept apart; nothing is emitted twice. Replaced states are freed by count and never while reachable (`SYMBOLIC_RCCHECK`). `history = false` is refused, and disabling the engine clears the history. |
| `symbolic-reuse` | 3000 short-lived tables whose addresses the allocator reuses: each is a table of its own and its first slot write is index 0 (a freed table's slot history at the same address went on before: 97) |
| `host-gc` | 40,000 `csymcb` callbacks over a guest that allocates nothing: the host's own collection frees its sentinel table and nearly all the callbacks' contexts and datas, keeps the host's part of the heap under 32 MB, and leaves the guest's weak table exactly as it is with no debugger |
| `symbolic-budgets` | history: 1.2 M live entries under a 16 MB budget stay within it (free slots given back); the output: 420,000 entries of three interleaved threads under a 4 MB output budget stay within it, the index's pages and seq runs on disk, and each thread's program is byte for byte that of a run in memory; the files are gone after the run |
| `symbolic-storage` | the C-symbolic output in 4 KB segments: 21 of 23 stored to disk and read back; `symbolized`, `csymlist` of the oldest entries, the listing and the assembly byte for byte those of a run that kept it in memory; the files are gone after the run |
| `buffer-store` | buffers under `--buffer-memory 4 --buffer-write 1 --buffer-readin 1`: 32 of them through the file, freed and its space reused, copied to and from memory buffers and through a string, their pages let go and read back; the program prints what it prints with every buffer in memory |
| `heap-store` | the rest of the Luau heap under `--heap-memory 8 --heap-write 1 --heap-readin 1`: tables, strings and closures past the budget placed in chunks of the file, two thirds freed and reused, the pages let go and read back; the program prints what it prints with the heap in memory, and the file goes with the process |
| `debugger-hostlimits` | the depth at which the guest's recursion overflows, calling a Lua function, `math.floor`, `getfenv`, `debug.info`, `error` and `newproxy` at the bottom, is the same with no debugger, with the stealth wrappers, with the Lua function, `math.floor` and `newproxy` hooked (each hook having run), with a `calls` monitor naming `math.floor` (having fired) and with a 500-frame-deep error monitor that itself does not overflow |
| `debugger-errorkinds` | the error monitor stops on a VM error, `error()`, a missing member (`__index`) and a refused assignment (`__newindex`) a pcall swallows, and not on one a debugger hook body raises |
| `debugger-errmon-frames` | an error monitor whose handler goes 200 frames deep, at errors pcall catches on the top level and in a coroutine: every pcall returns what it returns without the debugger (the thread's running frame used to point into a freed array) |
| `symbolic-pcallmove` | on a path, `pcall`/`xpcall` of a Lua function run it (`pcall(print)` stubbed, `true`); a VM's own `pcall` of its interpreter is no call and no jump; `table.move` into the declared register file is a vwrite of each slot |
| `symbolic-maxhistory` | a 5,000-step accumulation under `maxhistory = 1000`: the walk keeps 1,000-4,000 of the newest entries, the cuts are counted, and the listing reads the value; and 200,000 steps of `acc = acc + i * 3` (two chains feeding each node, E9): a few hundred cuts, not one per node |
| `symbolic-onlyjcc` | two virtual functions with a symbolic jump each: without `only` both are put to the jcc callback and explored; with `only = { main }` only main's is (O4) |
| `symbolic-cbsinks` | virtual functions handed to `setfenv`, `table.insert`, `debug.info` and `coroutine.wrap`: only the one `coroutine.wrap` keeps is probed (O5) |
| `symbolic-pathmemory` | a failed key check's other side explored whole under `pathmemory = 256 MB`: the side that only makes garbage and the side that keeps every table both return (its history goes to disk), the side that keeps 10 KB strings ends `memory` (the Lua heap); a 40,000-step chain walked back whole; with 8 MB of history (stored and read back) and with 4 GB (nothing stored) the same entries are C-symbolized in the same order |
| `symbolic-vip` | a toy VM whose JLT reads its destination from a jump table, its `vip` local named with `symbolic.vip`: every write goes to the callback (49), the first JLT's write is a C-symbolic event whose output is the callback (`symbolic_data` in `csymcb`'s shape, the write first; `register_history` its pathway, the same tables; the locals named; what the `rshift` call already output linked by seq, not walked), and what a callback was handed is eliminated (no entry handed twice, each of the 26 increments one entry); `{6, "R[1] >= R[3]"}` lists the path that sets R1 to 99 and returns under `if not (R[1] >= R[3]) then` while the control `{4, ...}` loops; `vip_nested_max` -1, 1 and 0 ask as deep as they may; `symbolic.jcc`'s `vip_nested_max` asks about the writes on a jump's side; bad arguments raise |
| `symbolic-cbhistory` | the jcc callback is handed each jump's walk (the jump first, the R[1] it read, the constant it compared) and explores only the one against `"secret"`; the callbacks callback is handed each `Connect` call's walk (a BindableEvent made in workspace, so each is a C-symbolic registration) with the function fourth, runs the first with `true, 7` and declines the second with `false`; nothing is handed twice |
| `symbolic-hoststate` | the setup hooks guest exports (`print`, `game.__index`) at setup time and from a callback, makes, connects and parents instances from a callback, and changes `workspace` while the guest is stopped at a `FindFirstChild`: no instance event, no SC event, no watched instance, nothing output, no probe asked |
| `symbolic-instances` | instance tracing, one block per rule: made in game (C), never in game (left out), parented later and a subtree (C-symbolized in place), a Connect deferred until its instance reaches game (resurfaced before what came after it) and one in game probed at once, a vwrite depending on an SC creation, a query (no event) and an effect (an event), a remote out of game (nothing), `hookfunction(print, ...)` (C, probed); listings mark SC entries; the control with `instances = false` has none of it and probes every Connect |
| `roblox-property-signals` | without the debugger: a same-value write fires neither `Changed` nor the property's signal; a handler re-setting a new value runs 80 times, then Roblox's re-entrancy error; Infinite Yield's enableshiftlock ends |
| `symbolic-globals` | every descriptor type parses; a declared global through `GETGLOBAL`/`SETGLOBAL`, the environment table, `rawget`/`rawset` and `GETIMPORT`; `vcontext_update` moving it and `nil` voiding it |
| `symbolic-rollback` | explorations leave the program byte-identical to a run with no debugger |
| `symbolic-toyvm` | a hand-written VM, devirtualized with both table and register contexts |
| `symbolic-ironbrew` | the IronBrew 2 devirtualization above, written with `writefile` from `fend` and parsed back: functions from repeated blocks, fib's descents and the source's `repeat` as loops; no store into a table the virtual program holds in a vreg is a statement |
| `symbolic-jccnest` | `jcc(LX, count, -1, jcc_nested_max)` at -1, 1, 2 and 0 explores exactly as deep as it may (-1: the run's own jumps only; 0, no limit: the whole program), each side not taken a nested `if not (<what held>) then ... end`, and the program is unchanged |
| `symbolic-jcccb` | the jcc callback: `true` explores as configured, `false` nothing, `{limit, cb_nested_max, jcc_nested_max}` (`{5000, -1, 1}`) for a failed key check (found with `csymlist`) runs the program behind it to its end and is asked again on the path with the limits it gave; `"!"` inverts the key check on the run (the guest prints its program's output, the entry is `inverted`, the listing says so) and a comparison only `__lt` decides (the negated comparison runs); `csymlist` by position and by `last`, from 0, matches `symbolized` |
| `symbolic-levels` | a VM inside a VM: L2 declared from inside L1's `csymcb` callback, from L1's vwrite of the inner register file (`object`, `key`, `rawvalue`, before the store runs); each level's output names only its own context (L1: the 27 dispatch jumps; L2: the inner program's one jump and two prints); each callback gets every entry once, each on exactly one event's pathway; real mode per level; `decompile(2)` is the inner program and prints what the guest printed; levels are made in order and every routine names one |
| `symbolic-poison` | `tsym_remove` takes a junk slot out of a level's context (no vread, vwrite or format call left) and a register out of T-sym (its print is no event); `history_void` on a table slot's latest write with `mode` 0, 1 and 2 and on a register's by name surfaces nothing, the history before the write, or that and the event; `history_forget` on the slot's ends the walk there; bad modes and indices are refused; the callback sees each walk's full pathway by status, and `history` the voided part (`~`) while it runs |
| `symbolic-tsymlimits` | `tsym_transfers` 2 ends a chain at its third link while moves (passing a value to print, a table store and load back) cost nothing; `tsym_csymlimit` 2 ends a T-symbol after its second event; a second vread is fresh; an explored path's spending is put back; `tsym_status` reads, sets and refuses |
| `symbolic-repeat` | a flat VM (a virtual call only moves the pc): its function and its loop are rebuilt from repeated blocks, a jcc before the function's code stays above the call, copies back to back with no jcc are two calls, registers are the VM's shared state; the listing, run, prints what the program printed; at `minblock` 30 nothing repeats and it still does; decompile's second result is the same reconstruction as assembly (`F1:` once, `CALL F1` at its four copies, the loop between `LOOP` and `ENDLOOP`, `main:`) |
| `symbolic-callbacks` | callback inspection: probes, a branch inside one, the nesting limit, a probe that raises, the empty callback; `callbacks(0)` probes nothing |
| `symbolic-cbthread` | a probe runs on a thread of its own (its jump is asked about off the registering thread, with only the function's closure on its stack), called with what the callbacks callback returned and with the constant it changed, both for the probe only; `cb_nested_max` and `jcc_nested_max` each gate their kind, on `jcc` paths and in probes |
| `symbolic-threadout` | one program per thread: two coroutines resumed a virtual instruction at a time and the main thread each decompile to their own program, whole, in order and alone, and `symbolized()` tags the same entries with the same number |
| `symbolic-tsymreset` | `tsym_reset`: a print of a value read from the context is an event before it and not after it (a register and a table slot), a fresh read of the context is T-sym again, and a coroutine's T-symbols outlive the main thread's reset; the control run keeps all four |
| `debugger-interrupt` | `xdebug.interrupt`: nothing stops until the asking callback returns; `nil` stops the running thread first, then each suspended coroutine and the parked task where it waits; a local written in a suspended thread's interrupt is what it sees when resumed, and its `exit()` unwinds it when it next runs |
| `debugger-firesignal` | `fire_signal` from a calls monitor (a debugger callback) on a BindableEvent's `Event` and a `GetPropertyChangedSignal("Name")`: a wrong value raises naming its type; nothing runs before the callback returns; then the parked `Wait()` wakes and the handler runs with the arguments on its own thread; the engine lists the handler's statements (the executor's `firesignal` from the same callback: nothing listed) |
| `debugger-firesignal-nesting` | `fire_signal` from a 5 ms clock timer, usually inside the previous fire's handler, for 2 seconds: every handler's traceback is one line deep, and the run lasts |
| `debugger-readonlyprop` | `set_readonly_property` on `game.PlaceId`, `ClassName`, `Name` and a member that does not exist reads what was set until the script's own write, which fires `Changed`; a refused write leaves the value set; a wrong target raises |
| `debugger-addmembers` | `add_method`, `add_property` and `add_class`: an added method is a C function under its own name, the more derived class's wins, a removed one is not a member, it raises what its callback raises; a read-only property refuses with the client's message, a writable one fires `Changed` and its own signal (not for the value it holds), `Clone` carries it; a class of the host's is an Instance with every Instance member and its own; the same under `--executor` and `--roblox`; without the setup none exists |
| `debugger-selfdisconnect` | a `calls` monitor that disconnects itself with another registered after it (D2: a segfault), one that disconnects a later registration and connects a new one, and an `error` monitor that disconnects itself: the walk skips nothing, a disconnected registration never fires again, a connected one is live from the next call |
| `debugger-linespoof` | a multi-line guest reads its lines (debug.info, errors, a traceback) and loads a three-line chunk without a name: without the debugger the real lines; with it every line is 1 and the chunk is named as one line while the debugger's watch reads line 8; with `xdebug.line_spoofing(false)` exactly what it reads without the debugger |
| `debugger-lifecycle` | `end`/`onend` for finished, errored and suspended threads; `fend` once, after deferred work; `fexit` calling `fend` with its reason |
| `symbolic-realmode` | `vmexit`/`vmenter`: every real-mode instruction an event as it ran, its writes indexed continuously and leading nowhere, nothing outside real mode reaching into it |
| `symbolic-luraphshape` | a toy VM shaped like Luraph 14.7: a self-patched opcode and constant read as code (`"code"`; the control run without it shows the symbolic dispatch), the vpc rule on a wrapper suspended in `pcall(interpreter)` when the engine was enabled (its activation has a serial; its helper's `...` is not its argument), a helper's concrete count staying concrete, and a virtual function the host enters twice as a metamethod being both runs, each with its return; the listing parses; `only = { main }` keeps the other function's events out while main's statements stay |
| `debugger-registers` | every local of a stopped frame names its register and the register names it back, at each instruction and in a callbacks probe's context, with no slot past the frame's; a write through a local, a register, a coroutine and a write stop's `value` reaches the one slot; a record kept past its stop writes nothing |
| `debugger-stealth` | the guest cannot observe the engine (338 observations) |
| `hook-live-frame` | a function hooked while it runs (from a callee, or suspended in a coroutine) finishes as itself and later calls reach the hook; inside a debugger hook, `debug.info(2, "f")` is the function that called the hooked one |
| `hook-forward` | a concealed hook on each of `getfenv`, `setfenv`, `debug.info`, `debug.getinfo`, `debug.traceback`, `error`, `assert` that forwards `orig(...)` leaves the guest's output unchanged |
