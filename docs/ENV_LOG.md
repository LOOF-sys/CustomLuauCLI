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
  are shown as `type: address`, using the same addresses `xdebug.getaddress` and
  the other capture artefacts use, so a value here joins against them.

## Recovering a sample's RC4 keys from the log

An RC4 key schedule masks with `bit32.band(_, 255)` twice per iteration, so an
`--envdump` carries it in the clear: 512 consecutive band results whose **even
slots run exactly `0,1,...,255`**. That makes it invertible --

```
key[i % L] = (j_new - j_prev - S[i]) & 255
```

with `S` simulated forward from the identity permutation. No extra instrumentation
and no capture of the key buffer, which is worth knowing because the key need never
exist in one place for this to work.

```
custom-luau --executor --envdump --capture-dir work sample.lua
python tools/recover_rc4_keys.py work/log.txt
```

The repeat period of the recovered stream **is** the key length -- a 44-byte key
appears as a 44-byte period, because `key[i % L]` is all the schedule exposes.

The script also matches each key block against every `string.pack("<f"/">f", x)`
call in the same log, which answers the question that actually matters: *what is
the key a digest of?* On the Luraph sample here it is a digest of *this host's own
answers* -- 33 packed float32s, of which 25 come from twelve `Path2D` queries
plus `GetLength` and 8 from the RNG. See
"The arc-length map IS the anti-tamper check" in `ROBLOX_EMULATION.md`.

On that sample it finds four schedules but only three distinct keys: two share the
Path2D digest, and the other two are 44-byte keys containing no packed float at any
offset, which is what embedded key material looks like rather than a digest.

**Pack boundaries are not on a uniform 4-byte grid.** The packs are concatenated in
call order, each keeping its own endianness. Walking a key block in 4-byte steps
from a fixed origin reads across boundaries and yields half of one value and half
of the next -- which decodes to a plausible float that is wrong by tens of percent.
Two people hit this independently on the same block and both briefly believed in
errors that did not exist. Use the offsets the script reports.

## Dumping the heap, buffers included

The string log answers *what was interned*. It does not answer *what is in memory
right now*, and for a protected sample those are very different questions -- the
decrypted stage lives in a `buffer`, not in the string table.

```
custom-luau --capture-heap --capture-status status.json --capture-dir work sample.luau
```

`work/heap.jsonl` gets one JSON record per line: every live table, and every live
buffer.

```json
{"id":"000001F2...","a":[1,2,3],"h":[["k",{"$s":4}]]}
{"id":"000001F2...","kind":"buffer","len":16777216,"b":"0001020304..."}
```

`len` is the true byte length and `b` is lowercase hex. `status.json` carries
`heap_tables`, `heap_buffers` and `heap_buffer_bytes`; the byte count sums *true*
lengths, so it works directly as a denominator when you are asking what fraction
of a sample's data you actually recovered.

**Buffers are dumped whether or not a table reaches them.** This is the whole
point. The walk visits every GC object, so a buffer held only in an upvalue of a
live closure -- which is exactly where Luraph v15 keeps its decrypted stage, and
where no table points at it -- comes out. Before this it did not, and the dump was
silent about the most interesting object in the process.

Zero-length buffers are skipped, the same way empty tables are.

### The size guard

Hex **doubles** the payload. A single 16 MiB buffer writes a 32 MiB `heap.jsonl` on
its own, and a protected sample holds several large buffers at once -- VM stack,
constant pool, string pool, decrypted stage.

```
--capture-buffer-limit <n>     write at most n bytes of EACH buffer
```

The default is **unlimited**, deliberately: the reason to dump buffers is to catch
the decrypted stage, and truncating it by default would defeat that. Reach for the
limit only when the file size actually bites.

Clipping is never silent. `len` stays the true length and a `clipped` field says
how much reached the file:

```json
{"kind":"buffer","len":16777216,"clipped":4096,"b":"<8192 hex chars>"}
```

so a short record cannot be mistaken for a whole one, and the diagnostics line
reports `(N clipped by --capture-buffer-limit)`. At `--capture-buffer-limit 4096`
that 32 MiB file becomes 16 KiB.

### Catching buffers that are dropped: `--capture-buffer-sweep`

`--capture-heap` dumps at the **end** of the run. A buffer that is decrypted, used
and then dropped is collected before that, so it never appears at all. Measured on
a fixture that decrypts three stages in turn and drops each before the next:

| file | contents |
|---|---|
| `heap.jsonl` (end-of-run) | **empty** -- all three collected |
| `buffers.jsonl` (sweeps) | `STAGE-1`, `STAGE-2`, `STAGE-3` |

Without the sweep you get nothing. Luraph decrypts stages progressively and drops
the earlier ones, so the end of the run is precisely the wrong moment to look.

This is the same problem the string sweep already solves -- see
`stringSweepInterrupts`, *"so a constant that is decoded, used and dropped is still
seen"* -- and it gets the same fix.

```
--capture-buffer-sweep <n>     sweep live buffers every n interrupts
```

Off by default, because each sweep costs a GC walk. Output goes to
`buffers.jsonl`, one record per line, and `status.json` gains `buffer_sweeps` and
`buffer_sweep_records`:

```json
{"sweep":13,"id":"000001F2...","len":16,"b":"53544147452d322d5041594c4f414400"}
```

`sweep` is the index of the sweep that saw it, so states can be ordered. A final
sweep runs at the end, so a buffer alive at exit is in `buffers.jsonl` too.
`--capture-buffer-limit` applies here as well, `clipped` field and all.

**Deduplication is by CONTENT, not address.** Addresses are reused after a
collection, so they identify nothing; hashing the bytes means each distinct *state*
is written once. That includes the states a buffer passes through as it is
decrypted in place, which is usually the interesting part. A buffer that never
changes is written once no matter how many sweeps see it -- in the fixture above,
three stages across 49 sweeps produce exactly three records.

**It is sampling, so it can still miss things.** A buffer that lives and dies
entirely between two sweeps is not seen. The fixture's first version demonstrated
this: a buffer alive for roughly ten instructions was missed at
`--capture-buffer-sweep 2000` and only appeared once it was kept live longer. Lower
`n` narrows the window at the cost of more GC walks.

### It survives an abnormal exit

This matters more than it sounds, because the runs worth dumping never end
cleanly: a protected sample is stopped by `--run-seconds` or dies on its own
anti-tamper check. The dump fires on both, and is regression-tested on both -- the
deadline case asserts elapsed time against the deadline, because an earlier version
of that test died by error before the deadline fired and passed anyway.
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
