# Live decompilation pipelines

> Historical document: this describes the removed pre-1.7 provenance/segmented symbolizer. Public `--symbolize` now uses the CLPURE1 tracer documented in [PURE_SYMBOLIZER_FORMAT.md](PURE_SYMBOLIZER_FORMAT.md). The text below is retained only for legacy implementation archaeology.

Tuple field 13 enables live decompilation. Tuple field 14 selects segmented output:

```text
# Complete cumulative execution stream to decompiled.lua
custom-luau --symbolize [true,false,false,false,0,0,0,false,0,false,0,0,true,false,0,false] script.luau

# Incremental execution slices to decompiled-seg-N.lua
custom-luau --symbolize [false,false,false,false,2000,10000,0,false,0,false,0,0,true,true,0,false] script.luau
```

Field 14 requires field 13 to be true.

Fields 17 through 19 respectively control optional comments, suppress the primary symbolization artifact, and enable the LLVM optimization round-trip. Field 17 defaults to true; field 19 also requires field 13.

## Scheduling and thread ownership

The Luau VM and symbolizer remain on the script's execution thread. Medal parsing, optional LLVM optimization, and source emission run on a separate `std::jthread`; no decompiler work is performed from the debug-step callback.

Full mode starts no periodic decompiler. It captures the complete output-eligible execution stream and runs exactly once after the script finishes.

When field 14 enables slices, a periodic cycle is:

1. Wait 15 seconds.
2. Obtain a thread-safe snapshot of the segmented stream.
3. Decompile that snapshot on the worker thread.
4. Write a unique temporary file, flush and close it, then atomically publish the completed artifact.
5. Begin the next 15-second wait only after the pass finishes.

Periodic passes do not overlap. A slow pass does not create queued catch-up runs.

## Full non-segmented mode

When field 14 is false, the symbolizer stores a compact record for every output-eligible logged instruction. With field 9 at zero, records are never filtered or deduplicated: executing one loop instruction 10,000 times contributes 10,000 ordered records. After execution finishes, the final worker snapshots the stream from record 1 through the last completed record, decompiles it from the beginning, and atomically replaces `decompiled.lua`.

The original bytecode remains available for decoding constants, operands, closures, and sparse call-width facts. The generated source itself is dynamic: it represents paths actually logged after symbolization began, in execution order. Code that ran before the trap or never executed is not invented.

Normal symbol lineage is not required to recognize an immutable host function at a `CALL`. The symbolizer also compares the concrete pre-call function identity with the native environment captured before execution. Full output does not turn these observations into synthetic calls. Concrete arguments and native return values remain in `symbolization.txt`, while only direct symbolization triggers are interleaved at their matching execution positions:

```lua
-- symbolize: STRING_CONCAT_SYMBOLIZATION CONCAT arg1=R4 value="Decent haul" arg2=R5 value="." ... result=R3 value="Decent haul."
-- symbolize: MATH_SYMBOLIZATION ADD arg1=R7 value="137" ...
-- symbolize: VARIABLE_CREATION I42 LOADK lifetime=25 R3 type=string value="Decent haul." ...
```

Concatenation symbolization is always enabled. Math symbolization requires tuple field 16, and variable-creation symbolization requires a positive field 15. Their sparse decompiler annotations are emitted only when field 17 is true. These comments identify the real instructions that created or combined values without fabricating a `print` that did not occur at that location.

The full artifact intentionally has no report wrapper:

- no `__decompiled_slice_*` helper functions;
- no coverage or runtime-call appendices;
- no snapshot header or per-instruction sequence/PC comments;
- no synthetic disabled native calls; and
- no deduplication of repeated PCs.

Runtime frames are given unique table namespaces such as `__frames[27].v3`, avoiding collisions without creating thousands of simultaneous Luau locals. A logged return remains visible but cannot terminate later records. A call return is emitted as:

```lua
--[[return]] __frames[27].v0(...)
```

Non-call return values remain visible after a `--[[return]] -- values:` marker. They are not fed through a newly created closure, so large dynamic streams do not consume Luau's closure limit merely to neutralize returns.

Large full passes stream source directly into a pass-specific temporary file. The emitter does not retain a second full source string in memory, and the final worker moves the completed instruction/value vectors out of the symbolizer instead of copying them. Without field 19 that file is published after cancellation checks; with field 19 it becomes private LLVM input and a second streaming temporary receives the lowered optimized Lua. Only the final completed file is atomically renamed over `decompiled.lua`.

## LLVM auto-optimization

Field 19 is boolean and uses LLVM's standard O2 pipeline. It is not a count of repeated passes. It requires a compatible LLVM C API library; on Windows the loader checks `CUSTOM_LUAU_LLVM_C`, the executable directory, standard LLVM installations, and Visual Studio 2022 LLVM tool directories.

The round-trip is trace-aware and bounded for very large output:

1. Medal streams the complete execution-order Lua assembly to a private temporary file.
2. In full mode, high-signal opaque writes also carry bounded concrete post-state evidence. Dynamic strings are interned once as `__observed_strings[N]`; runtime table pointers become persistent proxy tables keyed as `__observed_tables["0x..."]`.
3. Bounded blocks lift register assignments into typed LLVM SSA values.
4. New and observed tables receive stable address identities. Known, nonescaped slots use LLVM loads/stores so promotion and store forwarding can run normally.
5. Calls, returns, control-flow observations, metamethod-sensitive expressions, and unsupported dynamic operations become ordered external barrier calls. LLVM cannot delete or reorder them across one another.
6. LLVM runs `default<O2>` on each block.
7. Optimized sinks are converted back to Luau assignments; table identity and old-register evaluation order are preserved. Large simultaneous results use sequential scratch writes and at most 64 destinations per publish assignment, staying below Luau's register limit. Barrier IDs restore the original dynamic instructions in order.

Only representable operations are simplified. Barriers remain visible because replacing a dynamic Luau operation with native arithmetic without proving its type could incorrectly remove a metamethod or side effect. Processing in bounded blocks also prevents an execution trace hundreds of megabytes long from becoming one multi-gigabyte in-memory LLVM module.

Concrete evidence is bounded independently of the instruction stream. Equal `(prototype, PC, register, kind, value)` facts are retained once. Each site/register may retain up to 4,096 distinct strings, 64 table identities, or 256 other primitive results; later over-limit values are counted in the final diagnostic. Ordinary global/table loads retain string and table facts, while calls, fastcalls, varargs, concatenation, length, and generic iterator results may retain primitive facts as well. This keeps virtual-machine dispatch loops from multiplying the same evidence into multi-gigabyte source while preserving recovered payload strings.

The hexadecimal table key is the traced process's pointer identity. Generated Lua never dereferences that address; it uses an ordinary proxy table so repeated observations of the same address preserve aliasing.

The LLVM input and output are private pass-specific files. If LLVM is missing, rejects the generated IR, cannot lower an optimized value back to Luau, or observes cancellation, publication fails and the prior completed artifact remains untouched.

## Correctness rules for runtime evidence

- Full output starts with the first output-eligible instruction logged by the current run and retains every later eligible record in vector order.
- Repeated PCs remain repeated source operations.
- Direct symbolization annotations use the same output-eligibility decision as their matching instruction and are emitted at that instruction's stream index.
- Resolved native-call arguments and results remain trace evidence; full mode does not convert them into executable or disabled source calls.
- Segmented output alone deduplicates instruction bodies by `(prototype, PC)`.
- With field 9 positive, only the threshold-reaching and subsequent reads in the same vreg/table-entry symbol lifetime enter either stream. The text trace labels earlier events `non reinforced`; overwrite, expiry, and re-symbolization reset the count.
- An unknown dynamic width is represented as unknown; it is not silently converted to zero or one.
- Multiple equal observations strengthen a hint. Conflicting observations disable that width rather than selecting one arbitrarily.
- Known native signatures may constrain widths without runtime evidence, but variable-result APIs such as `pcall`, `select`, `next`, `coroutine.resume`, and pattern functions remain conservative unless observed reliably.
- `CALL.B == 0`, `CALL.C == 0`, `GETVARARGS.B == 0`, and `RETURN.B == 0` may use a reliable producer/consumer fact; otherwise the emitter preserves a conservative representation.

This is a dynamic decompile of the Luau instructions that actually executed. When the input is a custom bytecode virtualizer, those instructions primarily implement the virtual machine. Recovering the original function boundaries and structured control flow requires a VM-specific virtual-instruction lifter and state reconstruction; substituting LLVM by itself does not perform that devirtualization.

String concatenation always walks each operand's immutable write history and promotes any recoverable table-load origin into a table vreg. With field 16 enabled, arithmetic bytecodes and recognized `math`, `bit32`/`bit`, and `vector` native operations do the same. With field 15 set to `N`, each newly created register value, script global, upvalue, and table entry is followed for `N` subsequent finalized instructions; use a small value on large virtualized traces because every creation can add a trace event and a sparse decompilation annotation.

## Segmented mode

When field 14 is true, the symbolizer maintains two append-only streams:

- the first observation of each executed `(prototype index, program counter)` instruction body; and
- every runtime-resolved native or Roblox Instance call, including the observed argument values.

The first successful pass starts from cursor zero and writes `decompiled-seg-1.lua`. After publication, the instruction and call cursors advance. The next periodic pass sees only records appended after those cursors and writes `decompiled-seg-2.lua`, followed by `decompiled-seg-3.lua`, and so on.

Instruction PCs are mapped back into the original valid Luau chunk and emitted as non-invoked helper functions grouped by prototype. Frame and thread identifiers remain in discovery comments, but transient frames do not split one executed prototype into unrelated helpers. Jumps and branches are represented as observed-target comments when an isolated slice cannot safely reconstruct the complete surrounding control-flow graph.

High-signal calls (`print`, `warn`, `error`, `host.log`, `io.write`, and Roblox Instance calls) are duplicated immediately after the snapshot header in a short disabled block, before the complete runtime-call transcript. This keeps payload behavior visible even when a virtualizer performs tens of thousands of decoder-library calls first:

```lua
if false then
    print("observed at runtime")
end
```

If an obfuscator moves a native function through opaque tables or closures and symbolic lineage no longer names it, the symbolizer compares the actual pre-call function identity with the native environment captured before execution. This fallback keeps indirect calls such as `print(...)` visible in the transcript without classifying arbitrary script closures as native calls.

This makes resolved calls such as `print(...)`, Instance namecalls, and their captured arguments visible without replaying their side effects when someone opens or runs the segment file. Expressions that cannot be rendered safely as Luau call syntax remain comments.

Only a successful, non-cancelled publication advances the cursors and segment number. A failed pass therefore retries the same pending slice rather than losing it.

## Final-pass cancellation semantics

When segmented script execution ends, the runtime advances a generation counter and requests cooperative cancellation of the periodic worker. The stale worker polls that generation while parsing, emitting, optimizing, and immediately before publication, so it abandons obsolete output. Full mode has no periodic worker.

A fresh final worker starts immediately instead of waiting for an old segmented pass to finish. In full mode this is the only worker and it writes `decompiled.lua`. In segmented mode it deliberately resets both cursors to zero and writes the next numbered file as a cumulative, self-contained snapshot of every instruction body and call observed through program completion. Segment numbering advances for every completed decompiler pass; with comments enabled, an empty periodic interval contains its snapshot header and an explicit no-new-instructions message, but the final file never degenerates into only the small tail since the last interval.

Unique temporary paths and serialized publication prevent a stale pass from replacing a final result. The runtime joins both workers before script execution returns, so every reported artifact has been flushed and closed.

## Failure behavior

A cancelled or failed pass removes only its own temporary files and preserves completed artifacts. Medal and LLVM diagnostics are retained for the CLI. Decompiler failure does not discard `symbolization.txt`, `reassembly.bin`, `control-flow.txt`, or `reassembly.luauasm`; field 18 deliberately suppresses only the first two primary alternatives.
