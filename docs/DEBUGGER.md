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

`--debugger` requires a setup script. Everything the engine exposes lives on one
name, `xdebug`, in the debugger's own environment.

**The guest can never see it, in any mode.** `xdebug` is not a global: the table
is held in the Lua *registry*, which script code cannot reach, and is placed into
the debugger's callback environment explicitly. The setup script, its handlers,
and the hooks they create get it; the program being debugged does not.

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
- [connect and disconnect](#connect-and-disconnect)
- [The context](#the-context)
- [Control flow](#control-flow)
- [Threads](#threads)
- [The environment, hooks, and concealment](#the-scripts-environment-hooks-and-ordering)
- [The `xdebug` surface](#the-xdebug-surface)
- [The `debug` library additions](#the-debug-library-additions)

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
raise.

Because they read the instruction stream, they can only see what the compiler
actually emitted -- and at the default optimization level a call to a library
global is lowered to a *fastcall* that runs the builtin inline, with no `CALL`
instruction and no dispatch through the closure. `tostring(x)` would be
invisible to `monitor calls` and unhookable, while `print(x)` was neither. So
attaching `--debugger` compiles the guest with the library roots and the bare
builtin globals declared mutable, which turns those back into ordinary calls and
ordinary global reads. It costs speed and it is why a debugged run is not
bytecode-identical to an undebugged one; it is what makes "what did it touch"
answerable. Constant folding is untouched, so an operation that the compiler
evaluated outright -- `1 + 2` -- still has no instruction to stop on.

## Operation names

The full set `connect("operation", cb, op)` accepts:

```
add  sub  mul  div  idiv  mod  pow  unm  len  concat  not  and  or
index  newindex  namecall
eq  lt  le  noteq  notlt  notle  if  ifnot  eqk
```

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
| `line`, `source` | where the stop is, `-1` line when unknown |
| `name`, `hits`, `id` | the registration that fired |
| `value`, `old`, `key` | the value being written, the previous one, the member touched (per kind) |
| `constants` | the stopped prototype's constants (writable) |
| `instruction` | the raw instruction word |
| `a`, `b`, `c` | the instruction's A, B and C operand bytes |
| `aux` | the following AUX word, only on two-word instructions, else `nil` |
| `env` | the running closure's environment (writable) |
| `fn`, `stacklevel` | the stopped function, and the level raw `debug.info` needs for it |
| `frames`, `locals`, `upvalues`, `registers` | the frame, numbered from the stopped frame |
| `getlocals(fn)`, `setlocal(fn, i, v)` | read/write locals, live or from a prototype |
| `globals`, `registry`, `thread`, `traceback` | the surrounding state |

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
  Register `N` is `registers[N + 1]`, and the value is its `__value` field.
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
| `context.locals`, `context.getlocals(level)` | an **array of records**: `name`, `index`, `level`, `depth`, `__value`, `live` |
| `debug.getlocals(level or fn)` | the values, plus `n`, **also keyed by name** |

So a context local is `ctx.locals[i].name` and `ctx.locals[i].__value` -- not
`ctx.locals[name]`. Iterating the context form with `pairs` and printing the key
gives `1, 2, 3, ...` and printing the entry gives a table address, neither of
which is an error and both of which look like missing names.

`context.getlocals(n)` takes a **frame level** counted from the stopped frame,
so `getlocals(1)` is the caller. That is the cheap way to walk outward: the
callback fires once and reads several frames, rather than watching more events.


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

The debugger is per-thread. The setup script runs once, on the main thread, and
the registrations it creates live in that thread's session; a coroutine the
guest spawns starts clean. Two coroutines are two separate executions, and a
registration follows the thread it was created on. (Extending a registration to
cover coroutines the guest spawns is a planned refinement.)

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

## Costs and limits

- **Most registrations make the VM single-step.** `watch` (table, variable,
  global), `execution`, `operation`, `monitor calls` and `monitor globals` all
  decode every instruction on the thread. Instance and buffer watches, and
  `monitor error`, do not -- they are reported from their own interception
  points and cost nothing until they fire. A setup that registers only those
  never turns stepping on at all.
- **`--debugger` steps the whole program**, including the parts you are not
  watching. That is the price of covering the first frame.
- **`--debugger` does NOT compile the guest differently.** It used to be
  documented here that library globals are declared mutable so builtin calls are
  never folded into fastcalls; that is not what happens, and nothing in the
  compile options does it. What actually changes is `safeenv`. Building a stop
  context hands the callback a live view of the guest's environment, and doing
  so calls `lua_setsafeenv(..., false)` to retire Luau's import cache (so a
  removal through that view is visible). An environment that is not `safeenv`
  makes every `LOP_FASTCALL` **bail** into the ordinary `GETIMPORT`+`CALL` that
  follows it. So under the debugger a builtin call is normally observed on the
  ordinary call path rather than inline -- and the first call or two, made
  before any context exists, may still run inline. Both outcomes are reported
  exactly once; see `tests/fastcall_call_monitor_runtime.cmake`, which exists
  because they were once reported twice. To keep the guest's own compilation
  and still force real calls, use `--disable-builtins` or `--mutable-globals`.
  Timings below were taken before this was understood.

Measured on a three-million-iteration arithmetic loop, so this is close to the
worst case — a tight loop is almost all instruction dispatch and almost no real
work:

| Mode | Time | Relative |
|---|---|---|
| No `--debugger` | 0.025s | 1.0x |
| `--debugger`, no watches armed | 0.110s | 4.4x |
| `--debugger`, one execution breakpoint | 0.185s | 7.4x |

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
the Lua registry rather than in any globals table, so the program being debugged
cannot reach it in any mode -- see the opening section for why that is not a
mode you can turn off.

| Member | Purpose |
|---|---|
| `connect(kind, callback, ...)` | Register a handler. Returns a registration. |
| `disconnect(registration)` | Remove one. `true` if it was found. |
| `getfenv()` | Full-access, live, writable view of the **guest's** environment. |
| `hookfunc(target, hook)` | Hook a function, concealed from the guest. |
| `restorefunc(target)` | Undo a hook. Always returns `nil`. |
| `ishooked(f)` / `isdbghooked(f)` | Whether `f` is hooked / was hooked from debugger level. |
| `getaddress(value)` | Bare uppercase hex identity (`000001A3FAE56140`, no `0x`) for anything reference-shaped, `nil` for a scalar. **Debugger-only** — the guest never sees it. |
| `secure_call(lvl, func, ...)` | Call `func` with `lvl` frames hidden from the guest. |
| `lock()` / `unlock()` / `islocked()` | Cooperative turn-taking between debugging threads. |

### Every `xdebug` function, in full

The table above is the index; this is the reference. Fourteen functions, all of
them reachable **only from the debugger's own environment**:

```
connect  disconnect  getaddress  getfenv  hookfunc  isdbghooked  ishooked
islocked  lock  restorefunc  secure_call  setrequestform  unlock  useragent
```

*** THE GUEST NEVER SEES `xdebug`, IN ANY MODE. *** The table lives in the
registry, which Lua code cannot address, and is placed into the debugger's
callback environment explicitly. A guest script reads `nil` for `xdebug` and for
`getfenv(0).xdebug` under `--executor`, under `--executor --debugger`, and under
`--roblox --debugger` alike — verified in all three.

This is not incidental tidiness. No real Roblox client has a global named
`xdebug`, so its presence would be a one-index tamper tell, and a sample that
could see the debugger API could call it and disarm the observer. The debugger
is invisible to the program it debugs; `xdebug.getfenv()` is how the debugger
reaches the guest, and there is no route in the other direction.

#### `xdebug.connect(kind, callback, ...)` → registration

Registers a handler and returns an opaque registration object whose metatable is
locked (`__metatable` is `"The metatable is locked"`). The `kind` decides what
the remaining arguments mean:

| kind | extra arguments | fires on |
|---|---|---|
| `"watch"` | a name, then `"read"`, `"write"` or `"access"`, optionally a function or level | a read/write of that variable, table, global or buffer |
| `"execution"` | `"instruction"` or `"line"` | every instruction, or every line change |
| `"operation"` | one or more operation names | the named VM operations |
| `"monitor"` | `"calls"`, `"globals"` or `"error"` | see below |

There are **four** kinds. `"watch"` was missing from this table for a long time
even though it is the one most setup scripts reach for first, and it appears in
the index near the top of this file and in the examples further down -- so the
reference table was the only place that disagreed.

Argument errors are specific rather than generic, which is worth knowing when
you are debugging your own setup script:

- `xdebug.connect: unknown kind '<k>'`
- `xdebug.connect execution: expected 'instruction' or 'line'`
- `xdebug.connect operation: unknown operation '<name>'; expected one of: ...`
- `xdebug.connect monitor: expected 'calls', 'globals' or 'error'`
- `xdebug.connect monitor calls: argument N is not a function`
- `xdebug.connect monitor calls: debugger-environment functions are disallowed`
- `xdebug.connect monitor globals: mode must be 'invalid', 'baseglobals' or 'nested'`

That last pair matters: you cannot ask the call monitor to watch a function that
belongs to the debugger's own environment, because doing so would make the
debugger observe itself.

#### `xdebug.disconnect(registration)` → boolean

Drops a registration and frees its callback. Returns `true` when the
registration was found, `false` when it was already gone. Safe to call twice.

#### `xdebug.getfenv()` → table

A live, writable, full-access view of the **guest's** environment — not the
debugger's. Writes through it are visible to the guest immediately. Iterating it
(`for key, value in xdebug.getfenv()`) lists the whole environment.

This is how a debugger reaches guest globals without going through the guest's
own metatables, which may be hooked or locked against it.

#### `xdebug.hookfunc(target, hook)` → function

`hookfunction`, but **concealed**. Every debug query that asks about the
function answers for the *original*: `getproto`, `getconstant`, `getupvalue`,
`getlocal` and their plural forms. A guest that hooks-checks its own functions
sees nothing.

Contrast the guest-visible `hookfunction`, documented in
[EXECUTOR_API.md](EXECUTOR_API.md#closures-and-hooking) — same mechanism,
no concealment.

#### `xdebug.restorefunc(target)` → nil

Undoes a hook. **Always returns nil**, so the return value tells a caller
nothing about whether a hook was present. Ask `ishooked` instead — the silence
is deliberate.

#### `xdebug.ishooked(f)` → boolean

Whether `f` currently carries a hook.

#### `xdebug.isdbghooked(f)` → boolean

Whether `f` was hooked **from debugger level** specifically, i.e. via
`xdebug.hookfunc` rather than the guest's `hookfunction`. This is the pair that
lets a debugger distinguish its own instrumentation from the guest's.

#### `xdebug.secure_call(lvl, func, ...)` → results of `func`

Calls `func` with the `lvl` frames directly below this one **hidden** from the
guest's own `debug.info` and `traceback` for the duration of the call, then
revealed again on return.

- Frame 1 is the function that called `secure_call`.
- `lvl = 2` also hides its caller.
- `secure_call`'s own `[C]` frame is machinery, so it is invisible too.

The frames are never removed — they are skipped by the stealth walkers. That is
the same spoof `hookfunction` uses, so it **composes with hooks and cannot
corrupt the VM**.

It belongs to the debugger API rather than the guest's: a hook created inside a
debugger callback inherits the debugger environment, so it can reach
`secure_call` while running stealthed against the guest. The guest never sees
the function.

#### `xdebug.getaddress(value)` → string?

A **bare uppercase hex string with no `0x` prefix** — `000001A3FAE56140` — for
anything reference-shaped, and `nil` for a value with no identity.

Verified by running it:

```lua
xdebug.getaddress({})      --> 000001A3FAE56140
xdebug.getaddress(print)   --> 000001A3FAB90D30
xdebug.getaddress("str")   --> 000001A3FAB9AEB0   -- strings ARE reference-shaped
xdebug.getaddress(42)      --> nil
```

Note the third line. Luau interns strings as collectable objects, so a string
has an address here; only numbers, booleans and nil come back `nil`. If you are
filtering on "is this a reference", strings will surprise you.

The point is **identity across time**: two tables sampled at different moments
cannot otherwise be told apart without comparing contents, which is guesswork.
The format matches the addresses the capture artefacts write — `samples.jsonl`,
`frames-N.json`, `heap.jsonl` — so a value seen from Lua joins directly against
them.

**Debugger-only, and deliberately so.** This used to be three guest-visible
entry points — `debug.addressof`, `debug.getaddress` and a bare global
`getaddress` — none of which Roblox has, so each was a surface a script could
fingerprint the emulator by. See
[SAMPLING.md](SAMPLING.md) for the artefacts it joins against.

#### `xdebug.lock()` / `xdebug.unlock()` / `xdebug.islocked()`

Cooperative turn-taking between debugging threads. Debugger sessions are per
thread and every thread here is a coroutine on one OS thread, so this **orders
turns between them rather than guarding memory** from concurrent access. There
is no data race to prevent; there is an interleaving to control.

`lock()` and `unlock()` both return `true`.

**`islocked()` does not report your own lock.** Measured on a single thread:

```lua
xdebug.islocked()   --> false
xdebug.lock()       --> true
xdebug.islocked()   --> false     -- still false, from the thread holding it
xdebug.unlock()     --> true
```

It answers "is another thread holding this", which is the question that is
useful when you are deciding whether to yield. Do not use it to check whether
you already hold the lock — it will always say no.

#### `xdebug.useragent([mode])` → string

Reads, or with `"studio"` / `"player"` sets, the product token the emulator
sends on outgoing HTTP.

**It returns the full user-agent string, not the mode name** — this differs from
`setrequestform`, which returns the mode:

```lua
xdebug.useragent()
--> Roblox/WinInet RobloxApp/0.735.0.7351131 (GlobalDist; RobloxDirectDownload)
xdebug.setrequestform()
--> executor
```

Raises `xdebug.useragent expects "studio" or "player", got "<x>"` on anything
else.

#### `xdebug.setrequestform([form])` → string

Reads, or with `"roblox"` / `"executor"` sets, the overall shape of every
outgoing request. Returns the form in effect.

Raises `xdebug.setrequestform expects "roblox" or "executor", got "<x>"`.

Both of these change what a guest sees when it fingerprints the request it just
made. See [EXECUTOR_API.md](EXECUTOR_API.md#http) for how `request` behaves
without `--online` — note that it does **not** fail, it returns a synthetic
success carrying `"offline":true`.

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
| `debug.getregistry()` | The Luau registry table. |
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
