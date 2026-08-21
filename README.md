# Custom Luau CLI 1.10.0

Custom Luau CLI is a C++20 host for Luau 0.731. It executes Luau, records exact runtime instruction order, reconstructs structured source with the vendored Medal decompiler, optionally runs an LLVM O2 end pass, and provides an offline Roblox-style compatibility environment.

The Roblox and executor modes are local emulations. They do not attach to, inject into, or modify a Roblox client.

## Build

Requirements:

- Visual Studio 2022 with Desktop development with C++
- CMake 3.25 or newer
- Git when CMake needs to fetch Luau
- LLVM's C API (`LLVM-C.dll`) for the optional LLVM end pass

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
.\custom-luau.exe --disassemble .\script.luau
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

`debug.sethook` is emulated on the Luau VM's single-step callback, which has one
consequence worth knowing: `luau_execute` picks its stepping dispatch loop when
it is entered, so a hook starts firing at the next entry into the interpreter —
a `pcall`, a coroutine resume, or a scheduler resume — not on the next
instruction of the frame that called `sethook`. Any previously installed
single-step callback is chained, so setting a hook does not blind the symbolizer.

### The debugger

`--executor` also carries a breakpoint and watchpoint engine. Every stop runs a
Luau callback script that reads *and writes* the interrupted program through a
global called `context`, and chooses what happens next with `resume`, `step`,
`exit` (unwind this thread) or `fexit` (tear down the whole run):

```powershell
.\custom-luau.exe --executor --debugger callback.luau target.luau
```

It supports execution breakpoints, line-by-line stepping, and read/write
watchpoints on tables, locals, globals, buffers, and Instances — each scoped by
name and stack level, and each per-thread. Breakpoints are armed from Lua
through the `xdebug` global, including from a setup call the callback receives on
the debugged thread's first instruction, so the command line only has to name
the script. The callback runs at full privilege and sees true line numbers even
under `--spoof-lines`. See [docs/DEBUGGER.md](docs/DEBUGGER.md) for the API and
the full `context` reference.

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

`--env-log [max]` is the call-level counterpart: every call into the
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

## Pure symbolization

The old symbolic-provenance implementation has been replaced. Public `--symbolize` now selects the compact, disk-backed instruction tracer:

```text
custom-luau --symbolize [disassemble,decompile,llvm,branch-depth] script.luau
```

The first three fields are booleans. Field 4 is a non-negative integer; all fields default off/zero:

| # | Field | Result |
|---:|---|---|
| 1 | `disassemble` | Write the complete executed instruction stream to `symbolization-pure.luauasm`. |
| 2 | `decompile` | Reconstruct the compiled prototype tree and write structured `decompiled.lua`. |
| 3 | `llvm` | Run LLVM O2 before publishing `decompiled.lua`; requires field 2. |
| 4 | `branch-depth` | Enable autonomous reconstruction when positive and set the maximum side-branch depth; requires field 2. |

Examples:

```powershell
# Compact binary trace only
.\custom-luau.exe --symbolize "[false,false,false]" .\script.luau

# Dynamic disassembly plus structured final source
.\custom-luau.exe --symbolize "[true,true,false]" .\script.luau

# Structured source with the LLVM end pass
.\custom-luau.exe --symbolize "[false,true,true]" .\script.luau

# Exact-version noise filtering, LLVM O2, and direct bytecode replay
.\custom-luau.exe --symbolize "[false,true,true,2]" .\script.luau
```

`--symbolize-pure` remains accepted as a compatibility alias, but help and documentation use `--symbolize`.

Symbolization defaults to compiler `-O0 -g2` when neither level is explicitly supplied. O0 retains branches, constants, and local lifetimes that O1/O2 can legally erase; `-g2` retains the names needed to recover locals and functions. Explicit `-O1`, `-O2`, or `-g0` still override those defaults.

Every other field of `Luau::CompileOptions` has a flag too -- `--coverage`, `--type-info`, `--vector-lib`, `--vector-ctor`, `--vector-type`, `--vector-precision`, `--mutable-globals`, `--userdata-types`, `--disable-builtins` -- defaulting to `-O1 -g1` like Luau and Roblox. See [COMPILATION.md](docs/COMPILATION.md), which also covers what Roblox itself compiles with and why the vector options are a trap here.

The tracer always writes `symbolization-pure.bin`. Its callback records frame/prototype/PC identity, exact instruction and AUX words, and compact markers for calls, returns, frame changes, loop edges, numeric/generic loops, conditionals, closures, tables, and local-lifetime starts. Records use a 1 MiB buffer and stream to disk instead of accumulating one heap object per instruction.

Final source reconstruction is prototype-based, not a flattened replay state machine. Functions remain at their owning closure sites, capture-backed debug locals use normal lexical variables when safe, fresh table-store sequences become table literals, direct and nested calls are folded, and structured loops and branches are recovered. Reused closures receive bounded exact-frame specializations; high-cardinality VM prototypes aggregate their concrete frames into one body instead of exhausting Luau's closure table. The public path does not emit `__frames`, `__pc`, or per-instruction explanation comments.

With field 4 set to zero, the completed primary trace supplies the original compiled prototype tree to the bytecode graph/LLVM round trip (when field 3 is enabled), the resulting Luau bytecode is serialized, and Medal decompiles it once. Full output is never assembled from periodic slices.

When tuple field 4 is positive, the final reconstruction changes to an autonomous runtime slice. The primary run still owns only the compact disk-backed tracer. Its complete Luau bytecode is converted to bytecode graph IR, its safely representable scalar graph is passed through LLVM O2 when field 3 is enabled, and the complete graph is serialized back to executable Luau bytecode. An isolated secondary VM loads and executes that binary bytecode directly, with program output suppressed, while building the immutable register graph. There is no first-pass Medal decompilation, generated-source execution or compilation, dispatcher check, or original-source fallback.

Every secondary register write receives an immutable global node ID and a one-based write index local to its destination register/location. Each edge stores both the exact source node and that source's local write index, plus the prior destination version, operation, observed value, concrete `(function, PC)`, and full executed-instruction index. This distinguishes, for example, `R2[1]` from later `R2[2]` even after the physical VM register is reused. Native C-closure calls and Roblox Instance `__index`, `__newindex`, and `__namecall` operations become roots. The main source edge is followed without consuming depth. Math partners, Lua-script return arguments, and a `GETTABLE` load's exact table/index versions consume one branch level. Lua varargs link to the caller's exact argument versions, and table mutations retain both the exact receiver register and an ordered state chain shared by aliases, parameters, and upvalues. Mutable captures are keyed by Luau's actual shared `UpVal` cell, so writes in one sibling closure are visible to histories read by another. Captures seed exact child-upvalue versions but unused captures do not taint closure identity. Lua-script returns are pass-through nodes rather than terminal origins; only native C-closure returns are call-return origins. Fused Lua `NAMECALL`/`CALL` execution is materialized as a connection event even for void callees, so a selected child mutation is invoked before a native root reads it. Constants and table loads are also terminal origins. Cycles are stopped by exact node identity and shallowest-depth tracking. Instructions and writes outside all rooted chains are discarded.

Executed returns, jumps, loops, captures, closure creation, vararg setup, and conditional operands are retained as sparse structural dependencies in every selected prototype. Observed condition checks remain real condition checks rather than being replaced by constant jumps. This structural carrier preserves lexical function ownership, parameter counts, nested control flow, and selected closure bodies without promoting every executed VM function into the logical result.

Branch depth counts nested side edges, not elapsed instructions. A large value exhausts every dependency connected to a root, including plain-Lua call arguments, but deliberately does not restore executed code that has no path to a native/Instance event. Executable loop and conditional structure is retained separately with one exact operand-history representative per static control site and observed direction; repeated loop iterations are not promoted into independent semantic roots. Every retained write is materialized in executed-instruction order, using a valid debug local name when one survived compilation.

The unfiltered compact stream remains in `symbolization-pure.bin`. `autonomous-reconstruction.luauasm` and the final `decompiled.lua` are built from the complete selected dynamic write graph, retaining its concrete calls, strings, table slots, values, and function-scoped control structure. The static sparse carrier is an internal audit input and is not published as a competing `.structured.*` output. Runtime Luau closures receive stable `generated_N`/`inner_generated_N` identities and exact declared parameter counts; table loads, returns, native aliases, and C-created closures correlate back to those identities instead of becoming `function(...) end`. With LLVM enabled, every prototype is lowered as its own named LLVM function region before both bytecode round trips. Generated output contains no provenance comments, `__frames`, or `__pc` dispatcher scaffolding.

## VM devirtualization mode

The former effect-pruning `--deobfuscate` mode has been removed. It reduced host-interpreter traffic but did not identify virtual instructions or virtual registers, so its output was often just a smaller copy of the VM. The replacement is separate from autonomous symbolization and leaves `--symbolize` behavior and artifacts unchanged:

```text
custom-luau --devirtualize [auto|ironbrew2|luraph|prometheus] script.luau
```

`auto` recognizes three behavioral profiles without depending on randomized variable names or opcode numbers. IronBrew-style interpreters repeatedly fetch numeric instruction records inside one dispatcher and use a distinct numeric table as their virtual-register bank. Luraph-style call-threaded VMs spread table-vreg reads and writes across many short-lived handler frames. Prometheus Vmify uses a persistent scalar virtual PC, host-local vregs, and a flattened branch tree; even its degenerate one-block form is identified from the surrounding closure/upvalue and table-management footprint. The explicit profile names select the corresponding recovery path when automatic evidence is intentionally weak.

For IronBrew, the analyzer divides execution at virtual instruction fetches, replaces register-bank accesses with `registers[index]`, resolves instruction fields to their observed operands, and retains virtual writes, vreg-dependent table effects, native calls, returns, and branches. Native multiple returns are evaluated once through `table.pack` before their individual values are assigned to vregs, so stateful iterators are not accidentally invoked more than once.

For Luraph and Prometheus, every host-register write has an immutable version and every concrete table slot has an exact cross-frame producer. Observable native effects are backward-sliced through those versions. Cross-frame table banks and every detected scalar-dispatch frame are reported as vreg carriers. Deterministic formatting, arithmetic, and concatenation chains are rendered symbolically when their provenance is complete; decoder-heavy or ambiguous chains fall back to their observed value so the recovered program remains executable. The reconstructed bytecode is passed through the LLVM-backed Luau optimizer before `devirtualized.luauc` is published.

The IronBrew recovery is emitted as a virtual-PC state machine. The Luraph and Prometheus paths emit an LLVM-optimized concrete effect program for the executed dependency slice; decoder and dispatcher work is removed, and deterministic expressions are retained where the trace proves them. This output preserves the observed run, but it is not a claim that one execution can recreate unvisited functions or the original source layout. The result writes `devirtualized.lua`, its compiled `devirtualized.luauc`, `devirtualization.ir`, and `devirtualization-report.txt`.

The table-stream lifter is validated against IronBrew 2's execution model, the scalar path against Prometheus Vmify output, and the cross-frame path against Luraph 14.7 traces. All dynamic recovery is limited to paths actually executed by the supplied script and inputs. Comments, erased names, and never-executed branches cannot be reconstructed from one concrete trace; recovering those requires additional inputs or a separate static exploration engine rather than inventing source that was never observed.

Autonomous reconstruction uses an in-memory fast path for immutable write nodes, source edges, table-load snapshots, and control roots. Once available physical memory reaches 756 MiB, all append-only arenas switch together: existing records remain in RAM and every new record is placed in randomly addressable temporary memory-mapped files. No provenance record is pruned or evicted. Each mapping segment is at most 256 MiB, every arena keeps a bounded LRU of segments, and the aggregate active mapping budget uses only memory above a 512 MiB system reserve (244 MiB at the default threshold). Unmapped views remain intact in the backing files and can be remapped for any later history walk. The files are removed only after the secondary pass ends, including normal Windows handle cleanup and immediate unlinking on POSIX. Small live-register indexes and intern tables remain resident so lookups do not turn into full disk scans. `CUSTOM_LUAU_AUTONOMOUS_SPILL_FLOOR_BYTES` can override the 792723456-byte floor; `0` disables automatic spillover.

The pinned Luau graph importer normally rejects a function after 1,000 control-flow blocks, which is too small for VM-obfuscated input. The build uses generated private copies of the importer and its SCCP implementation (without modifying the Luau checkout), raises the default to 262,144 blocks, and corrects the pinned SCCP boolean-immediate and unsupported reverse-constant arithmetic paths. If survivor filtering removes an SSA producer but leaves a consumer, the private importer conservatively restores that input as the original VM register instead of dereferencing a stale phi/projection node. Configure `CUSTOM_LUAU_MAX_BYTECODE_GRAPH_BLOCKS` to impose a different positive ceiling when memory constraints require it.

Normal execution and field-4 value `0` never allocate this provenance graph. The file-backed path is slower, but it preserves exact record indexes and dependency ordering instead of reducing trace fidelity when RAM is tight.

Low RAM during the primary run is expected. Enabling field 1 formats every executed instruction as text; a program that executes tens of millions of instructions can therefore produce a gigabyte-scale `symbolization-pure.luauasm` and spend additional time on disk output before secondary analysis starts.

See [the CLPURE1 format](docs/PURE_SYMBOLIZER_FORMAT.md) for the binary layout and structural bits.

## Escape cancellation

While the runtime console has focus, pressing Escape cancels execution at the next instruction poll. The tracer immediately finalizes the partial execution log and then runs whichever disassembly, LLVM, and decompilation end steps were requested. The process exits with code 130 after artifacts are published.

## What the LLVM pass does

The end pass parses every function in the Luau bytecode container into Luau's bytecode graph IR. Representable constants and scalar operations are lifted through typed LLVM IR and its standard O2 pipeline; Luau's graph constant propagation commits safe rewrites while dynamic calls, metamethod-sensitive operations, and unsupported table behavior remain intact. The autonomous final pass additionally rejects a local rewrite if it removes an already-selected call, mutation, closure, return, or control-flow site. Every function graph is then serialized back into one executable Luau bytecode container before Medal sees it. The private serializer uses full-width constant remap IDs, so functions with more than 65,535 constants cannot silently redirect `GETGLOBAL`, `LOADKX`, or auxiliary operands to unrelated values. The same binary round trip is used for normal output, the autonomous replay input, and the surviving autonomous output.

This is not a universal Lua-bytecode-to-LLVM-to-Lua semantic decompiler. LLVM cannot infer the instruction set of an arbitrary Lua virtual machine from table accesses and indirect calls alone. `--devirtualize` supplies a dynamic dispatcher/vreg lifter for the supported table-register profile; other VM architectures still need their own lifter. Pure symbolization intentionally omits the larger concrete table-identity trace used by that mode so it remains fast and RAM-efficient. It does retain stable native C-function identity at observed call sites, allowing opaque aliases of functions such as `print` or `coroutine.resume` to regain useful names.

## Other modes

```text
custom-luau --reassemble-pure [--backtrace] script.luau
custom-luau --roblox parent.path [--datamodel file parent]... script.luau
custom-luau --executor [--datamodel file parent]... script.luau
```

`--reassemble-pure` is the retained legacy dynamic-assembly exporter. `--backtrace` applies only to that mode. See [PURE_REASSEMBLY_FORMAT.md](docs/PURE_REASSEMBLY_FORMAT.md).

The offline Roblox mode supports Instance userdata, a local DataModel, RBXM/RBXMX mounting, common services and datatypes, signals, and selected task/executor compatibility helpers. It is a compatibility sandbox, not a complete Roblox engine. See [ROBLOX_EMULATION.md](docs/ROBLOX_EMULATION.md).

## Tests

```powershell
ctest --test-dir .\out\build\vs2022-x64 -C Release --output-on-failure
```

The suite covers CLI parsing, compact tracing, structural markers, native-call identity, exact-version autonomous slicing, fused Instance and Lua namecalls, repeated/aggregated closure frames, advanced flattened replay, final-source replay, nested calls, table-constructor folding, control-flow reconstruction, LLVM lowering, wide constant-ID serialization, decompiler cancellation, Roblox emulation, and RBXM/RBXMX loading.

## Third-party components

- Luau 0.731, fetched unless a local checkout is supplied
- Medal Decompiler 2.0.0 under `third_party/medal-decompiler`

See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
