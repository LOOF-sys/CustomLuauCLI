# The environment log

`--envdump` records what a script does to its environment -- calls, global
reads, and errors raised under a protected call -- to `log.txt`.

```powershell
.\custom-luau.exe --executor --envdump --capture-dir .\work .\sample.lua
```

Four optional arguments, positional, in this order:

| # | Argument | Values | Default |
|---|---|---|---|
| 1 | entry cap | a number; `0` or omitted = the whole run | `0` |
| 2 | log every C-closure call | `true` / `false` | `true` |
| 3 | global reads | `index` / `global` / `nested` | none |
| 4 | log protected-call errors | `true` / `false` | `true` |

The global modes are:

- **`index`** -- only reads that resolved to `nil`. What the program asked for
  and the environment did not have.
- **`global`** -- every global read, resolved or not.
- **`nested`** -- every global read, plus reads of members of environment tables
  (`string.rep`, `table.concat`).

Each argument is recognised by its own shape -- a number, a boolean, a mode
word -- so a later one can be given without the ones before it, and the two
booleans are told apart by which side of the mode word they sit on:

```powershell
.\custom-luau.exe --executor --envdump 1000 true nested true  .\sample.lua
.\custom-luau.exe --executor --envdump false global           .\sample.lua  # globals only
.\custom-luau.exe --executor --envdump nested                 .\sample.lua
```

The four channels are independent: `--envdump false global` traces globals and
errors with no call log, and `--envdump 0 true index false` traces calls and
misses with no errors. Turning calls off with no global mode logs nothing and is
rejected rather than silently producing an empty file. The cap counts entries;
errors are recorded whether or not it has been reached.

This replaces `--env-log` and `--errlog`. Stopping the debugger on every error
-- what `--errlog` did -- is now asked for from the setup script with
`xdebug.connect("monitor", callback, "error")`; see
[DEBUGGER.md](DEBUGGER.md#connect-and-disconnect).

- [What it is for](#what-it-is-for)
- [The output](#the-output)
- [What counts as the environment](#what-counts-as-the-environment)
- [Errors](#errors)
- [Missing globals](#missing-globals)
- [Reading the output](#reading-the-output)
- [Cost](#cost)
- [Limits](#limits)

## What it is for

Two questions this answers that a script cannot answer about itself:

- **What did it actually touch?** Not what its source appears to call --
  a protected build reaches the environment through metatables, `__namecall`
  and upvalues, and its source is not readable anyway.
- **What failed silently?** A build that wraps its work in `pcall` and discards
  the result produces no output at all when something goes wrong. Those are the
  errors most worth seeing, and they are exactly the ones nothing prints.

## The output

One line per call, appended to `log.txt`:

```text
#1  t.luau:1 pc=5  print("hello", 42)  -> ()  [total 1]
#2  t.luau:2 pc=11  Instance.new("Part")  -> userdata: 00000206D846F580  [total 1]
#3  t.luau:3 pc=18  table.create(2, 0)  -> table: 00000206D6B1FC00  [total 1]
#4  t.luau:4 pc=26  string.upper("abc")  -> (multret)  [total 1]
#5  t.luau:4 pc=27  print("ABC")  -> ()  [total 2]
```

Fields are separated by two spaces and nothing is padded, so the columns do not
line up on the page. That is deliberate: the file runs to millions of lines and
padding every one of them to the widest entry would cost more than it reads.

| Part | Meaning |
|---|---|
| `#1` | Entry number, in completion order |
| `t.luau:1` | The file and line the call was made from |
| `pc=5` | The exact instruction, for a build whose lines are all the same |
| `print("hello", 42)` | The function as the environment names it, and its arguments |
| `-> ()` | What it returned |
| `[total 1]` | How many times that function has been called so far |

The run ends with a tally, so "how many times was this called" does not mean
counting lines in a file that can run to millions of them:

```text
===== environment call totals =====
pcall x2
print x2
Instance.new x1
error x1
string.upper x1
table.create x1
distinct functions called: 6
calls logged: 8
protected-call errors logged: 2
```

Sorted by count, then by name, so the functions a build leans on are at the top.
When a cap was reached the `calls logged` line says so.

## What counts as the environment

Only functions the environment exported. The set is taken before the script
starts, by walking the globals table and the metatables reachable from it.

It is keyed on the underlying C function, not on the closure. The Roblox
environment mints a fresh closure for every method access -- `game:GetService`
hands back a new one each time -- so closure identity would have missed exactly
the calls this exists to record.

A C closure the script builds itself is its own code, not an environment
interaction, and is not recorded. Calling `newcclosure` **is** recorded, because
`newcclosure` is environment surface; calling the closure it returns is not.

Names come from where the function was found rather than from the closure's own
debug name: `table.create`, not `create`. The executor registers most of its
surface under one generic name, and the standard libraries record only the leaf,
so the path is the more useful answer. Metamethod keys are skipped when building
that path -- `luaL_sandbox` puts the real globals behind `__index`, which would
otherwise prefix every single name with it.

Calls are decoded from `CALL` instructions rather than by wrapping functions, so
this sees calls reached through metatables, `__namecall` and upvalues, not only
what happens to be reachable by name.

## Errors

Errors raised under `pcall` and `xpcall` are recorded even though the script
swallows them, along with the error that ends the run if one does:

```text
!  ERROR under protected call  t.luau:5 pc=3  :  t.luau:5: boom
!  ERROR raised by the environment  t.luau:6 pc=4  :  NoSuchMember is not a valid member of DataModel "game"
!  RUN ENDED WITH AN ERROR  :  t.luau:8: attempt to index nil with 'x'
stack backtrace:
t.luau:8
```

An error line starts with `!` rather than `#`, so the two are easy to separate.
Only the first two count towards `protected-call errors logged`; the run outcome
is not a protected-call error.

The three labels say which mechanism saw it, which is worth knowing because no
single one sees everything:

| Label | Source |
|---|---|
| `ERROR under protected call` | The VM's protected-error callback |
| `ERROR raised by the environment` | The environment's own error path |
| `RUN ENDED WITH AN ERROR` | The run's outcome |

**Why more than one.** The VM's callback is gated on the thread being
yieldable:

```c
bool yieldable = L->nCcalls <= L->baseCcalls;
if (yieldable && L->global->cb.debugprotectederror)
```

An error raised inside a C function is not yieldable, so the callback never
fires for it. `game.NoSuchMember = 1` raises inside the property accessor, which
means a plain

```lua
pcall(function() game.NoSuchMember = 1 end)
```

reaches the callback not at all. Nor can it be recovered afterwards: with the
results discarded the call requests zero of them, and `luau_poscall` with
`nresults == 0` never writes the result slots, so the stack holds the function
that was called rather than `false, message`. The environment therefore reports
its own errors at the point of raising, before the stack unwinds.

Wrapping `pcall` and `xpcall` would have caught everything in one place, and was
rejected: a C wrapper is not yieldable, so `task.wait()` inside a `pcall` --
ordinary Roblox code -- would stop working.

An error that reaches more than one mechanism is recorded once.

A non-string error object is recorded as its type, `<table>`, rather than as an
invented message.

### What is still missed

An error raised by the VM itself from inside some C function, in a
non-yieldable context, reaches neither mechanism. Nothing of that shape has come
up in practice, but the boundary is real: this is not a claim of total coverage.

## Missing globals

`--envdump 0 true index true` additionally records every global a script reads
that resolves to `nil`, with the site that read it:

```powershell
.\custom-luau.exe --executor --envdump 0 globals true --capture-dir .\work .\sample.lua
```

```
?  GLOBAL MISS  sample.lua:1 pc=6   :  missingOne
?  GLOBAL MISS  sample.lua:2 pc=14  :  missingTwo
?  GLOBAL MISS  sample.lua:3 pc=22  :  missingOne
```

`global` and `nested` report resolved reads as well, on `=  GLOBAL READ` lines,
and the summary counts them separately.

Misses are **not** de-duplicated. The same name read three times is logged three
times, because how often a build probes for a name -- and from which line -- is
usually the point. Misses count against `max` alongside calls, and the summary
reports them:

```
global misses logged: 4
```

This is what tells you a build is looking for something the environment does not
provide. A probe for a name that is absent is invisible otherwise: the read
returns `nil`, the build takes its other branch, and nothing is called, so
nothing else in the log records it.

### The debugger equivalent

`--envdump` writes a file. To act on the same events in Lua instead -- with the
full context of each one, and control over what happens next -- register a
monitor from a `--debugger` setup script:

```lua
xdebug.connect("monitor", function(context, reason) ... end, "calls", ...)
xdebug.connect("monitor", function(context, reason) ... end, "globals", "invalid")
xdebug.connect("monitor", function(context, reason) ... end, "error")
```

These are decoded from the same instruction stream this log uses, so they see
the same events, including the imported accesses a metatable-based scheme cannot
observe. They need no `--envdump`. Attaching `--debugger` also compiles the guest
with library globals declared mutable, so calls to builtins are not folded into
fastcalls and stay visible here too. See
[DEBUGGER.md](DEBUGGER.md#connect-and-disconnect).

(The older `xdebug.envlog(channel, on, mode)` call is gone; these replaced it.)

(`--log-globals` is gone too. It wrote each missing name once to `globals.txt`,
and `--envdump`'s `index` mode reports the same names with the site that read
each one, so there was nothing left for it to answer.)

## Reading the output

- **Entries are numbered in completion order**, so a call that never returns
  appears *before* the one containing it. In

  ```text
  #7  t.luau:5 pc=3  error("boom")  -> <did not return>  [total 1]
  #6  t.luau:5 pc=31  pcall(function: 0x...)  -> ()  [total 1]
  ```

  `#7` sits above `#6` because the inner call unwound first. That is the
  unwind order, not a mistake.
- **`-> (multret)`** means the call asked for a variable number of results. Only
  the instruction consuming them knows how many, and by the time the frame steps
  again the stack top has moved, so the count is not recoverable. Saying so beats
  printing whatever registers happen to be lying there.
- **`-> <did not return>`** means the call raised.
- **Only the file name is written**, never the directory. Luau embeds the chunk
  name in its error text as well, so a full path would otherwise appear twice on
  every error line and bury the part that varies.
- **Strings are truncated** at 120 characters. Tables and other reference values
  are shown as `type: address`, using the same addresses `debug.addressof` and
  the other capture artefacts use, so a value here joins against them.

## Cost

Decoding calls needs the VM's stepping dispatch, so this is more expensive than
[`--capture-sample`](SAMPLING.md). Measured on a loop making one environment
call per iteration:

| Mode | Time | Relative |
|---|---|---|
| No logging | 0.018s | 1.0x |
| `--envdump`, 200k calls logged | 0.117s | 6.4x |
| `--envdump` | 0.033s | 1.8x |

The cap is the lever. Once it is reached nothing further is formatted or
written and the cost falls back towards the bare stepping floor, while errors
keep being recorded.

## Limits

- **The cap counts calls, not errors.** `--envdump` stops recording calls
  after a thousand; every protected-call error is still recorded.
- **Output is flushed every 128 entries**, and immediately on every error, so a
  run stopped by `--run-seconds` or by hand keeps all but the last few calls.
- **The environment set is fixed before the script starts.** A function added to
  the globals afterwards is not treated as environment surface.
