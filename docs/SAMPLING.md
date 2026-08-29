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
| anything reference-shaped | `{"o":"0x...","tt":<type tag>}` |

The `0x...` form matches the addresses every other capture artefact writes —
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

`xdebug.getaddress(value)` returns the same `0x...` form for anything
reference-shaped, and `nil` for a plain scalar:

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
