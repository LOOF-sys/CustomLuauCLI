# Native execution sampling

`--capture-sample N` snapshots the running program every `N` interrupts and
appends one compact record per sample to `samples.jsonl`: the pc, the stack
depth, and each sampled frame's registers and active local names.

```powershell
.\custom-luau.exe --executor --capture-sample 50000 --capture-dir .\work .\sample.lua
```

## Why this is native

Probing a VM-obfuscated build from Lua means hooking whichever primitive that
build happens to lean on. That has two problems, and both get worse as the
samples get harder:

- **The hook point is build-specific.** One build hangs its dispatcher off
  `table.create`; the next barely calls it and leans on `bit32.bxor` instead. A
  probe written against one is useless against the other, so every build costs a
  fresh round of finding a hook.
- **The viable hook points are the hot ones.** The primitives worth hooking fire
  tens of millions of times in a single run, and a Lua hook costs on the order of
  a thousand times a bare call — which distorts the timing the probe exists to
  measure.

Sampling here sidesteps both. It does not care which primitives a build uses, and
it costs nothing at all on any instruction that is not sampled.

## What `N` counts

`N` counts **interrupts**, not raw instructions. The VM raises an interrupt at
loop back edges, calls and returns.

That distinction is in this tool's favour. A dispatcher loop takes its back edge
once per virtual instruction, so for the programs this is aimed at, interrupts
land at roughly the granularity you want anyway — and sampling from the interrupt
path avoids single-step entirely, which would otherwise slow the *whole* run by
several times whether or not a given instruction is sampled.

## The record

One JSON object per line:

```json
{"n":0,"i":50000,"d":3,"f":[
  {"pc":42,"line":118,"proto":"0x1f4a20","fn":"0x2b8140","name":"step",
   "r":[7,{"s":"abc"},{"o":"0x3c0290","tt":5},null],
   "l":{"pc":0,"insn":1,"op":2}}
]}
```

| Field | Meaning |
|---|---|
| `n` | Sample number |
| `i` | Interrupt count when it was taken |
| `d` | Stack depth |
| `f` | Frames, innermost first — see `--capture-sample-frames` |
| `pc` | Index of the instruction **being executed** |
| `line` | Source line for that pc, when the prototype kept line info |
| `proto` | Prototype address — the join key across samples and closures |
| `fn` | Closure address; many closures can share one prototype |
| `name` | Prototype debug name, when it has one |
| `r` | Registers, in slot order |
| `l` | Active local names mapped to their register index |

`l` only lists locals in scope at this pc, so a register reads back as the
variable it currently holds rather than a bare slot number.

### Register encoding

Values are shallow by design. Deep encoding would cost more than the sampling it
exists to make cheap, and an address is enough to correlate:

| Lua value | Encoded as |
|---|---|
| number | the number, inline |
| boolean | `true` / `false` |
| nil | `null` |
| string | `{"s":"..."}`, plus `"cut":true` when truncated |
| anything reference-shaped | `{"o":"00000282736A5960","tt":<type tag>}` |

The address is written with `%p` — on this Windows build sixteen uppercase hex
digits with **no** `0x` (this table used to show a `0x...` form). It matches the
addresses every other capture artefact writes —
`frames-N.json`, `heap.jsonl` — and matches `xdebug.getaddress`, so a value seen
from Lua joins directly against a sample.

## `pc` is the executing instruction

Worth stating explicitly, because the VM makes it easy to get wrong: the
interrupt hook is entered with `savedpc` already advanced past the instruction
being executed, and an outer frame's `savedpc` is a return address pointing after
its call. Both are backed off, so `pc` names the instruction whose registers are
in `r` — not the next one. `line` is resolved from that same index.

This differs from `frames-N.json`, which is written from stops rather than from
the interrupt path and does not apply the same adjustment.

## Options

| Option | Meaning |
|---|---|
| `--capture-sample <n>` | Sample every `n` interrupts. Off by default. |
| `--capture-sample-frames <n>` | Frames per sample, innermost first. Default 1. |

One frame is usually the useful answer: a dispatcher keeps its state in the
innermost frame, and a full stack is mostly noise at sampling volumes.

Output is flushed every 256 samples, so a run stopped by `--run-seconds` or by
hand keeps all but the last few records.

## Tracing environment calls

`--envdump` is the call-level counterpart to sampling: instead of a
periodic snapshot of registers, it records every call the script makes into the
environment -- with its call site, arguments, results and a running total --
along with every error raised under `pcall`/`xpcall`, including the ones the
script swallows.

```powershell
.\custom-luau.exe --executor --envdump --capture-dir .\work .\sample.lua
```

It costs more than sampling, because decoding calls needs the stepping
dispatch. See [docs/ENV_LOG.md](ENV_LOG.md) for the format, the coverage
boundaries and the measured cost.

## Object identity from Lua

`xdebug.getaddress(value)` returns the same bare hex form (`00000282736A5960`)
for anything reference-shaped, and `nil` for a plain scalar:

```lua
local t = {}
xdebug.getaddress(t) == xdebug.getaddress(t)   --> true
xdebug.getaddress(t) == xdebug.getaddress({})  --> false
xdebug.getaddress(5)                          --> nil
```

Without it, two tables observed at different moments cannot be told apart except
by comparing contents, which is guesswork. With it, a table seen from a Lua probe
joins against the `{"o":...}` entries in `samples.jsonl` directly.

It is **debugger-only**: it lives on `xdebug` and is registered only when a
debugger is attached, so a guest script cannot see it. The earlier spellings
`debug.addressof`, `debug.getaddress` and the bare global `getaddress` are gone --
Roblox has none of them, so each was a surface a script could fingerprint.

## Reading a frame in one call

`debug.getlocals(level or function)` returns every named local of a frame in one
call, as `{index, name, value, live}` records — rather than looping
`debug.getlocal(level, 1..n)`. See
[the debug library additions](DEBUGGER.md#the-debug-library-additions).

## The `__cap_*` globals, and the fact that the guest can see them

`--capture-values` installs **five** globals, and `--capture-input` a sixth.
Until now none of them appeared in any document, and two were not even in
`--help`, which promises only `__cap_dump/__cap_note/__cap_strings`.

| global | flag | what it does |
|---|---|---|
| `__cap_dump(tag, value)` | `--capture-values` | serialises `value` into `dump.jsonl` as `{"seq":N,"tag":…,"v":…}` |
| `__cap_note(text)` | `--capture-values` | writes a bare marker record, `{"seq":N,"tag":text,"note":""}` |
| `__cap_strings()` | `--capture-values` **+ `--capture-strings`** | sweeps the interned strings into `strings.txt` at the moment you call it. **Inert without `--capture-strings`** — see below |
| `__cap_gc([functions])` | `--capture-values` | an **array** of live GC objects — tables, plus functions when the argument is truthy |
| `__cap_mem()` | `--capture-values` | current Lua heap in **kilobytes** (`GCCOUNT + GCCOUNTB/1024`) |
| `__cap_input` | `--capture-input` | array of the **contents** of each file the flag named — strings, not paths, in flag order. The flag is repeatable |

### Why `__cap_mem` and `__cap_gc` exist

Luau's sandbox removes `collectgarbage`, so a script has no built-in way to ask
how much it has allocated. These two put that back, deliberately, because the
question matters when running a decryptor:

**indexing a sparse stream at a key with no entry can allocate without bound.**
A guest that watches `__cap_mem()` across a loop can notice that before it
exhausts the host, which is the memory equivalent of `--run-instructions`.

`__cap_gc()` walks the heap directly (`luaM_visitgco`) rather than going through
Lua, so it sees objects a script cannot otherwise reach. Pass a truthy argument
to include functions as well as tables. It reserves stack before pushing, which
matters: the value serialiser behind `__cap_dump` did **not**, and segfaulted on
a table nested about fifty deep until that was fixed.

### `__cap_strings()` needs `--capture-strings` as well

`--capture-values` installs it, but the sweep behind it returns immediately
unless `--capture-strings` opened `strings.txt`. Called with only
`--capture-values`, it does **nothing at all** — no file, no error, no warning.

That is defensible: the output file belongs to `--capture-strings`, and a guest
should not be able to conjure artefacts the operator did not ask for. But it is
worth knowing, because `--help` says `--capture-values` "exposes
`__cap_strings`", which reads as though calling it is enough.

What the pair buys you over `--capture-strings` alone is **timing**. On its own,
the flag sweeps once when the run ends. With both, the guest — or a
`--capture-prelude` hook — can sweep at a chosen moment, which is how you catch
strings that exist only briefly:

```
custom-luau --executor --capture-values --capture-strings script.luau
```

### *** THESE ARE VISIBLE TO THE GUEST, AND NO REAL CLIENT HAS THEM. ***

This is the one thing to know before pointing `--capture-values` at an evasive
sample. The global count under `--executor` goes from **218 to 223** the moment
the flag is passed, and a sample needs only

```lua
if __cap_dump then -- I am being captured
```

to branch. That is not a defect — you cannot hand data out of the guest without
giving the guest something to call — but it is a real trade, and it is the
opposite of how the rest of this host behaves.

**It is LOUDER under `--roblox` than under `--executor`.** All five names appear
in `--roblox server` too, verified — and so does `__cap_input` when
`--capture-input` is given, so the visible set is six across the two flags. That mode is the faithful one: the whole
executor surface is deliberately gated out of it (asserted by
`custom-luau-executor-surface-gated-runtime`), so a script there sees a world
that looks like a client's — until `--capture-values` puts five globals into it
that no client has. Under `--executor` a sample already knows it is not on a real
client, because `getgenv` and a hundred others are sitting there; under
`--roblox` these five are the *only* thing out of place, which makes them a
cleaner signal, not a dirtier one.

The rest of the host behaves the other way round:

- `--envdump` adds **no observable state**: every value a guest can reach is
  identical with it on and off, asserted by `custom-luau-envlog-stealth-runtime`.
- `--capture-chunks`, `--capture-heap`, `--capture-errors`, `--capture-strings`
  and `--run-instructions` add none either — the global count stays at 218 and
  nothing else moves.
- `xdebug` is kept out of the globals entirely, in the registry.

### Timing is a separate question, and none of them are free there

"Adds no observable state" is not "undetectable". Instrumentation costs time, and
a guest can measure time. A 3,000,000-iteration arithmetic loop under
`--executor`:

| mode | elapsed | ratio |
|---|---|---|
| plain | 19 ms | — |
| `--capture-heap` | 38 ms | 2.0x |
| `--capture-chunks` | 42 ms | 2.2x |
| `--envdump 0 true nested true` | 408 ms | **21x** |

So `--envdump` carries a large timing signature even though it leaves no state
behind, and the passive capture flags carry a small one — they still install the
interrupt callback, which runs whether or not it records anything.

This is inherent rather than a defect: you cannot observe without cost. It does
mean a sample that times a known workload can notice, and that a run under
`--envdump` is the easiest of these to spot. Where that matters, prefer a passive
flag, and prefer wall-clock budgets (`--run-seconds`) over assumptions about how
long the guest thinks it has been running.

So if a sample gates on being observed, prefer the passive flags: they see the
chunks, the heap, the errors and the strings without announcing themselves.
Reach for `--capture-values` when you need the guest to hand you something
specific and you have already established the sample does not look.
