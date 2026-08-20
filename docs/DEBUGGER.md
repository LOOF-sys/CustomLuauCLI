# The executor debugger

A breakpoint and watchpoint engine for `--executor`. Every stop runs one Luau
callback script; that script reads and *writes* the interrupted program through
a global called `context`, and decides what happens next with `resume`, `step`,
or `exit`.

```powershell
.\custom-luau.exe --executor --debugger callback.luau target.luau
```

- [Quick start](#quick-start)
- [Command line](#command-line)
- [Arming breakpoints](#arming-breakpoints)
- [The callback environment](#the-callback-environment)
- [`context`: reading the stop](#context-reading-the-stop)
- [`context`: writing back](#context-writing-back)
- [Control flow and `report`](#control-flow-and-report)
- [Threads](#threads)
- [Costs and limits](#costs-and-limits)
- [The `debug` library additions](#the-debug-library-additions)

Everything the engine exposes to the debugged program lives on one global,
`xdebug`; everything it exposes to the callback lives in that callback's own
environment.

## Quick start

`trace.luau` — the callback, run at every stop:

```lua
print(string.format("%s %s at %s:%d  key=%s value=%s",
    context.event, context.kind, context.source, context.line,
    tostring(context.key), tostring(context.value)))
resume()
```

`target.luau` — the program being debugged:

```lua
local config = { mode = "safe" }
xdebug.watch{ kind = "table", name = "config", access = "both" }
config.mode = "fast"
local current = config.mode
```

```powershell
.\custom-luau.exe --executor --debugger trace.luau target.luau
```

```text
write table at target.luau:3  key=mode value=fast
read table at target.luau:4  key=mode value=nil
```

## Command line

| Form | Meaning |
|---|---|
| `--debugger <file>` | Single-step from the first instruction and use `<file>` as the stop callback. |
| `--debugger` | Single-step from the first instruction with no callback yet; the program sets one with `xdebug.setcallback`. |

`--debugger` matters for more than convenience. Luau's interpreter picks its
stepping dispatch loop when `luau_execute` is *entered*, so a watch armed from
inside a running frame cannot affect that frame — it would only start firing at
the next `pcall`, coroutine resume, or scheduler resume. Passing `--debugger`
turns stepping on before the program starts, so watches cover it from the first
instruction.

The callback always runs at maximum privilege — the same surface as
`--executor --unsafe`, including `debug.setproto` — whether or not `--unsafe`
was passed. A debugger callback exists to inspect and rewrite a running program;
gating it against that would defeat the purpose.

## Arming breakpoints

These live on the `xdebug` global, in the program being debugged. All of them
are scoped to the thread that calls them.

| Call | Result |
|---|---|
| `xdebug.addbreak(type, spec) -> id` | Any breakpoint, by type name. The general form. |
| `xdebug.removebreak(type, spec) -> n` | Remove every breakpoint of `type` matching `spec`. Returns how many went. |
| `xdebug.watch(spec) -> id` | A data breakpoint. See the table below. |
| `xdebug.breakpoint{line = N, source = "chunk"} -> id` | Stop when execution reaches line `N`. `source` is an optional substring match on the chunk name. |
| `xdebug.step(true) -> id` | Stop on every line. |
| `xdebug.setcallback(sourceOrFunction)` | Set the callback from a source string or a function. |
| `xdebug.remove(id)` / `xdebug.clear()` | Drop one or all. |
| `xdebug.list()` | Every active watch, with `hits`. |
| `xdebug.enable(bool)` | Suspend or resume stopping without losing the watches. |

`xdebug.watch` takes `{kind =, name =, access =, level =}`:

| Field | Values |
|---|---|
| `kind` | `"table"`, `"variable"`, `"buffer"`, `"instance"`, `"global"` |
| `name` | The name to resolve. Locals are searched first, then globals. |
| `access` | `"write"` (default), `"read"`, `"both"` |
| `level` | Restrict resolution to one stack level. Omit for "any level". |

`level` is what separates two same-named objects. `name` is resolved to an
object *once*, when the watch is created, and the watch then follows that object
by identity — so `config` at level 1 and a different `config` at level 3 are
different watches, and a later rebinding of the name does not silently move the
watch to a new object.

```lua
xdebug.watch{ kind = "table",    name = "config", access = "both" }
xdebug.watch{ kind = "variable", name = "counter" }             -- local writes
xdebug.watch{ kind = "global",   name = "_G_flag", access = "read" }
xdebug.watch{ kind = "buffer",   name = "packet", access = "both" }
xdebug.watch{ kind = "instance", name = "part" }                -- property writes
```

### `addbreak` and `removebreak`

`addbreak(type, spec)` is the general constructor. `type` is one of `"table"`,
`"variable"` (or `"local"`), `"buffer"`, `"instance"`, `"global"`, `"line"` (or
`"execute"`), and `"step"`; `spec` carries whatever that type needs, and may be
omitted entirely for `"step"`:

```lua
xdebug.addbreak("table",  { name = "config", access = "both" })
xdebug.addbreak("global", { name = "flag" })
xdebug.addbreak("line",   { line = 42, source = "target.luau" })
xdebug.addbreak("step")
```

`removebreak(type, spec)` takes back every breakpoint of that type matching what
`spec` names -- a `line` (and optionally `source`) for line breakpoints, a `name`
(and optionally `level`) for the data kinds. An empty or absent `spec` removes
every breakpoint of the type. It returns the number removed, so a caller can
tell a match from a typo:

```lua
xdebug.removebreak("global", { name = "flag" })  --> 1
xdebug.removebreak("table")                      --> every table watch
```

### Naming something that does not exist yet

A breakpoint armed from the init call names things the script has not declared
yet. That is not an error: the watch is created **pending** and its name is
retried as the program runs, binding the moment the name comes into scope.
`xdebug.list()` reports `pending = true` for any watch still waiting, which is
also how a misspelled name shows up -- it simply never binds.

Retries happen when the executing line changes rather than on every instruction,
since a local only comes into scope at a new line and a name search is far too
expensive to run per instruction.

How each kind is detected, because the limits differ:

- **table**, **global**, **variable** — decoded from the store and load
  instructions as they execute (`SETTABLE`, `SETTABLEKS`, `SETTABLEN`,
  `SETGLOBAL`, and their `GET` counterparts). Variables use value-change
  detection instead, because a local is written by many different instructions
  and a call result lands in one with no store instruction at all. This is why
  a variable stop reports both `value` and `old`.
- **instance** — reported from the property accessor, since an Instance write
  never reaches a store instruction. Keyed on the underlying Instance, not the
  userdata, so `cloneref` and freshly-indexed handles still match.
- **buffer** — reported by wrappers over the `buffer` library. Buffers have no
  metatable, so there is no interception point in the VM; but Luau has no
  `b[0] = x` syntax either, so every buffer write goes through that library and
  the coverage is complete rather than partial.

## The callback environment

The callback runs in its own environment. Four names exist only there:

| Global | What it is |
|---|---|
| `context` | This stop. Read and write. |
| `report` | Whatever the previous stop passed to `resume`/`step`. `nil` on the first. |
| `resume(t)` / `step(t)` / `exit(s)` / `fexit(s)` | What happens next. |
| `callback(path)` | Swap in a different callback script for the next stop. |

Everything else falls through to the normal globals, so `print`, `xdebug`,
`debug.*`, and the rest of the executor surface all work.

### The setup call

Before anything else, the callback is run **once per thread, on that thread's
first instruction**, with `context.event == "init"`. None of the stop fields are
set. This is where a script arms its own breakpoints, so the command line only
has to name the file — nothing has to be arranged in the target program:

```lua
if context.event == "init" then
    xdebug.addbreak("table", { name = "config", access = "both" })
    xdebug.addbreak("line",  { line = 42 })
    resume()
    return
end

-- everything below is a real stop
print(context.event, context.kind, context.line)
resume()
```

It runs on the thread's first instruction rather than before the program starts
because a session belongs to the thread that armed it — arming from anywhere
else would put the breakpoints on the wrong thread. The consequence is that
names are not in scope yet, which is what the pending resolution above is for.

Because it is per thread, a program that spawns coroutines gets one setup call
per coroutine, each arming that thread's own session.

### Accurate line information

`--spoof-lines` and `--spoof-source` rewrite a prototype's line table in place so
the *program* cannot see where it really is. The debugger is exempt: the original
line table is captured before the spoof overwrites it, and `context.line`,
`context.source`, and `context.frames` report the true values even while the
program under inspection is being told something else.

```text
--spoof-lines=1
  debugger sees line=2  <- the truth
  script sees line 1    <- the spoof
```

Nothing else is filtered inside the callback environment either: it runs at full
privilege with the complete `debug` surface.

The environment **persists between stops**, so a callback can keep its own state
in ordinary globals:

```lua
seen = (seen or 0) + 1          -- survives to the next stop
print("stop number", seen)
resume()
```

## `context`: reading the stop

Always present:

| Field | Type | Meaning |
|---|---|---|
| `event` | string | `"write"`, `"read"`, `"execute"`, or `"step"` |
| `kind` | string | `"table"`, `"variable"`, `"buffer"`, `"instance"`, `"global"`, `"line"`, `"step"` |
| `name` | string | The watch's name |
| `id` | number | The watch id from `xdebug.watch` |
| `hits` | number | How many times this watch has fired, including now |
| `line` | number | Line of the code that tripped it, `-1` if unknown |
| `source` | string | Chunk name |
| `func` | string | Enclosing function name, `""` if anonymous |
| `what` | string | `"Lua"`, `"C"`, `"main"` |
| `level` | number | Always `0`: the frame that tripped the watch |
| `depth` | number | Absolute stack depth of that frame |
| `thread` | thread | The thread that stopped |
| `traceback` | string | Formatted stack trace |
| `fn` | function | The function that was stopped at |
| `stacklevel` | number | The level raw `debug.info` needs for that frame — see below |

Present depending on the stop:

| Field | When |
|---|---|
| `key` | table, global and instance stops — the key or property being touched |
| `value` | write stops — the value about to be stored. **Writable**, see below |
| `old` | variable stops — the previous value |
| `target` | table stops — the table itself |
| `operation` | buffer stops — e.g. `"writeu32"` |

The live context:

| Field | Shape |
|---|---|
| `frames` | Array of `{level, source, line, name, what}`, innermost first |
| `locals` | Array of `{index, name, level, value}` for the stopped frame |
| `upvalues` | Same shape, for the stopped function |
| `registers` | Same shape, raw register slots — what `debug.getstack` reads |
| `globals` | The real global table |
| `registry` | The Luau registry |
| `getlocals(level)` | Locals of another frame, same record shape. `0` is the stopped frame. |
| `setlocal(level, index, value)` | Explicit local write, same numbering |

### Levels, and why `debug.info(1)` is not what you want

The callback runs on the stopped thread, so its own frame sits on top of the one
that stopped. Counting levels by hand from inside the callback is therefore off
by at least one, and the offset is **not the same for every stop type**:

| Stop | `debug.info(1)` | `debug.info(2)` | `debug.info(3)` |
|---|---|---|---|
| table, variable, global, line, step | the callback | **the stopped function** | its caller |
| instance, buffer | the callback | the accessor's C frame | **the stopped function** |

Instance and buffer stops are raised from inside a C function, which adds a
frame. Rather than work that out, use `context.fn` — it is the stopped function
for every stop type:

```lua
print(context.fn)                          -- always the stopped function
print(debug.info(context.stacklevel, "f")) -- the same function, the long way
```

Everything `context` exposes — `line`, `func`, `frames`, `locals`, `upvalues`,
`registers`, `getlocals`, `setlocal` — is already numbered from the stopped Lua
frame, so `context.frames[1]` is the frame `context.line` refers to and
`context.getlocals(0)` is that frame's locals. The C accessor frame is skipped
for you. Only raw `debug.info` needs `context.stacklevel`.

Iterating is ordinary Luau:

```lua
for _, frame in context.frames do
    print(string.format("  %d: %s:%d in %s", frame.level, frame.source, frame.line, frame.name))
end

for _, l in context.locals do
    print("  local", l.name, "=", tostring(l.value))
end
```

Locals shadow each other, which is why `locals` is an array of records rather
than a `name -> value` map: a map would silently drop every shadowed binding.
To find one by name, search:

```lua
local function localNamed(name)
    for _, record in context.locals do
        if record.name == name then return record end
    end
end
```

## `context`: writing back

Assignments through `context` reach the interrupted thread. They take effect
immediately, while the frame is still live.

**Change a local, an upvalue, or a register** by assigning to a record's
`value`:

```lua
for _, record in context.locals do
    if record.name == "counter" then
        record.value = 999          -- the local is now 999
    end
end

context.setlocal(0, 1, "replaced")  -- same thing, explicit form
```

**Change the value a write is about to store** by assigning `context.value` on a
write stop. The store has not happened yet, so the program commits your value
instead of its own:

```lua
if context.kind == "table" and context.key == "danger" then
    context.value = "SAFE"          -- the table receives "SAFE"
end
```

`context.globals` and `context.target` are the real objects, so writing through
them works the way it normally does:

```lua
context.globals.injected = true
context.target.extra = 1
```

## Control flow and `report`

A callback ends by choosing what happens next. The table passed to `resume` or
`step` arrives at the *next* stop as `report`, which is how one stop tells the
next what it did.

| Call | Effect |
|---|---|
| `resume(t)` | Continue. `t` becomes the next stop's `report`. |
| `step(t)` | Continue, then stop again at the next line. |
| `exit(s)` | Print `s` and unwind **the stopped thread**. |
| `fexit(s)` | Print `s` and tear down **the whole run**. |

### `exit` versus `fexit`

`exit(s)` raises on the thread that stopped. When that thread is the main
script, the run is over — but when the stop happened inside a coroutine, only
that coroutine dies and the rest of the program carries on:

```text
exit() from a coroutine        fexit() from a coroutine
  coroutine dies                 coroutine dies
  MAIN THREAD STILL RUNNING      (main thread unwound where it stood)
  main finished normally
  process exit code 0            process exit code 1
```

`fexit(s)` is the one to reach for when a stop means the run should be over
regardless of which thread noticed. It records the reason, unwinds the stopped
thread, and then stops every other thread the moment it tries to execute — the
VM's interrupt fires at loop edges and calls, and the step hook catches the rest,
so nothing gets a chance to continue. The scheduler stops draining, and the
reason becomes the run's error, so the host exits non-zero with it.

```lua
local n = (report and report.count or 0) + 1
print("stop", n)

if n < 5 then
    step({ count = n })            -- walk line by line for the first few
elseif n > 50 then
    exit("too many stops; giving up")
else
    resume({ count = n })
end
```

`callback(path)` loads a different Luau file and uses it from the next stop
onward, for the current thread only:

```lua
if context.kind == "instance" then
    callback("instance-trace.luau")   -- hand off to a specialised callback
end
resume()
```

Callback scripts are never unloaded. A callback that swaps itself out is usually
still running while it does so, and its prototypes can remain reachable from
anything it installed, so every callback ever loaded stays referenced for the
life of the process.

## Threads

The debugger is per-thread. Each thread gets its own session: its own watches,
its own callback, its own `report`. A watch armed on one coroutine does not fire
on another, and `callback(path)` changes only the calling thread's callback.

This is deliberate — two coroutines are two separate executions, and sharing a
breakpoint set between them would report stops the caller never asked for. A new
thread starts clean; if you want it traced, arm it from inside that thread.

The callback named by `--debugger` seeds every session, so each thread that does
arm a watch starts from the same script.

## Costs and limits

- **Watches make the VM single-step.** Table, variable, global, line and step
  watches decode every instruction on the thread. Instance and buffer watches do
  not — they are reported from their own accessors and cost nothing until they
  fire. A session using only those kinds never turns stepping on at all.
- **`--debugger` steps the whole program**, including the parts you are not
  watching. That is the price of covering the first frame.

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
- **`exit()` unwinds only the thread that stopped.** From the main script that
  ends the run; from a coroutine it kills that coroutine and the program carries
  on. Use `fexit()` when the run should end regardless of which thread noticed.
  Either way the message goes to stdout and surfaces as the run's error.
- **Writing a watched variable from the callback trips that watch once more.**
  Value-change detection cannot tell your write apart from the program's, so the
  next instruction reports the value you just stored. It settles immediately --
  the value is stable by then -- and it cannot recurse, because a watch never
  fires while its own callback is running.

## The `debug` library additions

Separate from the breakpoint engine, `--executor` extends Luau's `debug` library.
These work anywhere in the program, not only inside a callback.

| Call | Result |
|---|---|
| `debug.getlocal(level, index)` | `name, value` of a named local, Lua 5.1 style. `nil` when there is no such local. |
| `debug.getlocals(level)` | Every named local at `level`, as `{index, name, value}` records. |
| `debug.gethook()` | `hook, mask, count`. |
| `debug.sethook(hook, mask, count)` | Install a hook. No arguments clears it. |
| `debug.getregistry()` | The Luau registry table. |
| `debug.setproto(func, index, replacement)` | Replace a child prototype. **`--unsafe` only.** |

These sit alongside the pre-existing `debug.getstack`, `debug.setstack`,
`debug.getupvalue(s)`, `debug.setupvalue`, `debug.getconstant(s)`,
`debug.setconstant`, `debug.getproto(s)`, `debug.getinfo`, and `debug.traceback`.

### `getlocal` and `getlocals`

`debug.getstack` reads raw register slots; these read *named* locals, so they
only answer for names the compiler kept. `level` counts back from the caller,
so level 1 is the function that called it.

```lua
local function inspect()
    local alpha, beta = 11, "two"
    print(debug.getlocal(1, 1))     --> alpha  11
    for _, l in debug.getlocals(1) do
        print(l.index, l.name, l.value)
    end
end
```

Records rather than a `name -> value` map, for the same reason as
`context.locals`: locals shadow each other and a map would drop the shadowed
bindings.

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
not blind the symbolizer.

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
