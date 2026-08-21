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
| `report` | The last table passed to `resume`/`step`. `nil` until one is. Unchanged by a stop that passes nothing. |
| `resume(t)` / `step(t)` / `exit(s)` / `fexit(s)` | What happens next. |
| `callback(path)` | Swap in a different callback script for the next stop. |

`print`, `xdebug`, `debug.*`, and the rest of the executor surface all work,
but they come from the debugger's **own** environment, not the debugged
script's. When a session starts, the script's environment is flattened -- its
own table plus everything its `__index` chain reaches -- and copied into a
table that only the debugger uses. A program that later replaces `print`,
empties a library, or shadows a global to detect being watched changes what it
sees, not what the callback sees.

The snapshot is shallow, so the tables it names are the same objects: a script
that mutates `string` in place is still visible, and identity comparisons
against the rest of the host still hold. Copying deeply would break those.

The environment persists for the life of the session. Globals the callback
defines survive across every later stop -- which is how a callback keeps state
between stops, as `checksDone` does in the tests -- and are invisible to the
debugged script. Reaching the script's environment is what `xdebug.getfenv()`
is for.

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
| `getlocals(level or function)` | Locals of another frame, same record shape. `0` is the stopped frame. A function that is not running answers with its declared locals. |
| `setlocal(level or function, index, value)` | Explicit local write, same numbering |

### Passing a function instead of a level

Anywhere a level selects a frame, the function running in that frame can be
given instead — usually you know *which function* you mean and not how deep the
stack happens to be. `context.fn` makes that immediate:

```lua
context.getlocals(context.fn)                 -- same as context.getlocals(0)
context.setlocal(context.fn, 1, "patched")    -- write its first local
```

The innermost live frame running that function is used, so a recursive function
resolves to its current invocation.

A function that is not on the stack has no frame, so `getlocals` falls back to
the locals its prototype declares — names and register slots, with `live = false`
and no value — exactly as `debug.getlocals` does. `setlocal` returns `false`,
since there is no storage to write into.

Records from a live frame carry `live = true`, so the two cases never have to be
guessed at.

The same applies to the `debug` library — see
[the `debug` library additions](#the-debug-library-additions).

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

`resume` and `step` differ in more than the next line. `resume` turns stepping
**off**: the program runs on, and the callback is entered again only if an armed
breakpoint fires. `step` leaves it on, so the next line is a stop whether or not
anything is armed.

That matters for a callback that is waiting for something to come into
existence -- a global the script has not assigned yet, a table it builds later.
Resuming until it appears never gets a second stop, because resuming is what
stopped the stepping:

```lua
local env = xdebug.getfenv()
if type(env.target) ~= "function" then
    step({})   -- not resume({}): resume would end the walk here
    return
end
```

A `--debugger` run with no breakpoints armed and a callback that always resumes
therefore stops exactly once, on the init call.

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

### Ending a callback without deciding

None of these calls is required. A callback that simply returns lets execution
continue, exactly as `resume()` would — the debugger never blocks waiting for a
decision. A callback that *raises* also continues: the error is reported as
`debugger callback error: ...` and the run carries on, with later stops still
firing.

The one thing to know is that `report` only changes when a table is actually
passed. Returning without `resume`, or calling `resume()` with no argument,
leaves the previous report standing rather than clearing it:

```text
stop #1  report=100    <- from resume({count = 100})
stop #2  report=1      <- from resume({count = 1})
stop #3  report=1      <- returned without resume: unchanged, not nil
```

A callback that reads `report.count` and forgets `resume` on some path therefore
sees a repeated value rather than `nil`. A pending `step()` is unaffected: it
still fires once, even if the callback that receives it returns without calling
anything.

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

## The script's environment, hooks, and ordering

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

| Call | Result |
|---|---|
| `xdebug.hookfunc(f, hook)` | Like `hookfunction`, but concealed: `debug.getproto`, `debug.getconstant`, `debug.getupvalue`, `debug.getlocal` and their plural forms keep answering for the **original** function. |
| `restorefunction(f)` | Put a hooked function back. Always returns `nil`. Also spelled `restoreclosure`, and `xdebug.restorefunc`. |
| `xdebug.ishooked(f)` | Whether `f` is hooked at all. |
| `xdebug.isdbghooked(f)` | Whether `f` was hooked from debugger level. |

A hook installed from the debugger is the debugger's to undo. A plain script
calling `restorefunction` on one does nothing -- and because the return is
always `nil`, it cannot tell that from having restored something. Ask
`xdebug.ishooked` if you need the answer.

```lua
local target = xdebug.getfenv().probe
xdebug.hookfunc(target, function() return "replaced" end)

xdebug.ishooked(target)     --> true
xdebug.isdbghooked(target)  --> true
debug.getconstants(target)  --> the original's constants, not the hook's

restorefunction(target)     --> nil, and the hook is gone
```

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
writefile("../escape.txt", "x")     --> writefile path must stay inside the workspace folder
writefile("C:/tmp/escape.txt", "x") --> writefile path must stay inside the workspace folder
```

This is scoped to callbacks, not to the debugger being enabled: the program
being debugged still gets the virtual filesystem, and a `--debugger` run writes
nothing to disk unless a callback asks it to. The two are told apart by the same
check that excludes the debugger from the environment log, so "inside a
callback" means one thing throughout.

### `xdebug.envlog()`

Turns the environment log on and off while the program runs, from inside a
callback. It does not need `--env-log`: a `--debugger` run can switch logging on
by itself.

```lua
xdebug.envlog(channel, on [, mode])
```

| Argument | Values |
|---|---|
| `channel` | `1` C-function calls, `2` globals that resolved to `nil`, `3` reads of environment table members |
| `on` | `true` / `false`, or `"all"` to switch every channel on at once |
| `mode` | `"file"`, `"debug"`, or `"xdebug"`. Defaults to `"debug"` |

The mode decides where an event goes:

| Mode | Writes `log.txt` | Stops the debugger |
|---|---|---|
| `"file"` | yes | no |
| `"debug"` (default) | no | yes |
| `"xdebug"` | yes | yes |

`"debug"` is the reason this exists: an event hands control straight to the
callback, so you can inspect the frame that read a missing global or touched
`string.rep` at the moment it happens, rather than reading about it afterwards.
Each event stops at the next line, the same stop `step()` produces.

```lua
if context.event == "init" then
    -- stop every time the program reads a member of an environment table
    xdebug.envlog(3, true, "debug")
    resume()
    return
end

print("touched the environment at", context.line)
resume()
```

Returns `true` when applied; `false` means the run has no capture to configure.

A break-requesting mode (`"debug"` or `"xdebug"`) also returns a second value
when nothing could observe the stop:

```lua
local ok, note = xdebug.envlog(3, true, "debug")
--> true, "configured, but no debugger callback is set to break into"
```

That case is easy to reach by accident, because `--executor` builds a debugger
whether or not `--debugger` was passed -- so the channel arms, the events are
recorded, and the stops go nowhere. Treat a first return of `true` on its own as
*configuration accepted*, not as *stops will arrive*.

#### Recognising a channel stop

A stop raised by a channel arrives with `context.event == "envlog"` and
`context.name` set to what triggered it -- `owner.member` for channel 3, the
function name for channel 1, the missing global for channel 2. Without that a
channel stop is indistinguishable from ordinary stepping (`event == "step"`),
and a callback that filters on the event or kind discards every one of them,
which looks exactly like the channel never stopping at all.

```lua
if not armed then
    armed = true
    xdebug.envlog(3, true, "xdebug")   -- log to file and stop
end

if context.event == "envlog" and context.name == "math.abs" then
    for name, record in pairs(context.locals) do
        print(name, record.value)
    end
end
resume()
```

```
ENVLOG-STOP name=string.rep       line=2  locals=yes
ENVLOG-STOP name=table.concat     line=3  locals=yes
ENVLOG-STOP name=coroutine.create line=8  locals=yes
```

Two things silently produce no stops:

- **A finite cap.** `--env-log <n>` stops recording *and* breaking once `n`
  entries are reached, part-way through the run. Use `--env-log 0` when relying
  on breaks.
- **`-O1` or above.** The compiler fuses library member reads into imports, so
  `string.rep` performs no table lookup at runtime and channel 3 has nothing to
  observe. Channel 3 is only meaningful at `-O0`. `--executor` forces `-O0`,
  `--roblox` defaults to `-O1`, so pass `-O0 -g2` explicitly when comparing the
  two modes -- otherwise one side records nothing for reasons that have nothing
  to do with what the program did.

No handle to `log.txt` exists unless something is being written to it: it is
opened on the first channel that needs it, and closed again when file logging is
turned off or every channel is disabled. `xdebug.envlog(3, false)` disables one
channel.

The debugger is excluded from all environment logging, in every mode. Calls,
table reads and missing globals inside a callback are the debugger inspecting
the program, not the program touching its environment, and are never recorded or
broken on. `xdebug` itself is excluded from channel 3 for the same reason.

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
| `debug.getlocal(level or function, index)` | `name, value` of a named local, Lua 5.1 style. `nil` when there is no such local. |
| `debug.getlocals(level or function)` | Every local of a frame, as a plain table of the values plus `n`. Each is also keyed by its name. |
| `debug.setlocal(level or function, index, value)` | Write a named local. Returns the name written, or `nil` when there is no such local. |
| `debug.gethook()` | `hook, mask, count`. |
| `debug.sethook(hook, mask, count)` | Install a hook. No arguments clears it. |
| `debug.getregistry()` | The Luau registry table. |
| `debug.addressof(value)` | `"0x..."` identity for anything reference-shaped, `nil` for a scalar. Aliased as `debug.getaddress` and the global `getaddress`. |
| `debug.setproto(func, index, replacement)` | Replace a child prototype. **`--unsafe` only.** |

These sit alongside the pre-existing `debug.getstack`, `debug.setstack`,
`debug.getupvalue(s)`, `debug.setupvalue`, `debug.getconstant(s)`,
`debug.setconstant`, `debug.getproto(s)`, `debug.getinfo`, and `debug.traceback`.

#### Delivery: the next instruction

A channel break fires on the **next instruction**, not the next line change.
That distinction matters: `step()` means "the next source line", but a channel
break reports something that already happened, so it must not wait for the line
to move.

It is also what makes the feature usable on protected scripts, which routinely
put their entire body on one line. If stops waited for a line change, a
one-line chunk could never deliver one -- while a line breakpoint on that line
would fire normally, making the channel look broken when it was only waiting
for something that never comes.

```lua
-- everything on a single line, as an obfuscated chunk usually is
local a=string.rep("x",2) local b=table.concat({1},",") local c=math.floor(1.5)
```

```
3 accesses -> 3 stops, each named:
  stop event=envlog name=string.rep
  stop event=envlog name=table.concat
  stop event=envlog name=math.floor
```

Every access gets its own stop; none are coalesced.

#### Arming late

`xdebug.envlog` can be called from any stop, not only the init call, and takes
effect immediately. That matters when a program is slow under stepping: run the
expensive phase at full speed, then arm the channel from a line breakpoint once
execution is near the point of interest.

```lua
if N == 1 then xdebug.addbreak("line", {line = 412}) resume() return end
if N == 3 then xdebug.envlog(3, true, "xdebug") end   -- live from here
```

Stepping is only enabled while something wants it, so a line breakpoint alone
costs far less than a channel that breaks on every member read.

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

A function that is **not** running still answers, because its prototype carries
the names it declares even though its values are gone:

```lua
local function test()
    local hi = "123"
end
test()                          -- returns; no frame left

for _, l in debug.getlocals(test) do
    print(l.name, l.value, l.live, l.register)
end
--> hi   nil   false   0
```

Each record gains `live`, which is `true` when it was read from a real frame and
`false` when it came from the prototype. A non-live record has no `value` — there
is no frame to read one from — and carries `register`, the slot the local
occupies when the function does run. `debug.getlocal(f, n)` behaves the same way,
returning the declared name with a `nil` value.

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
