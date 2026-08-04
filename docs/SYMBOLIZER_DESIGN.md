# Symbolizer design

> Historical document: this describes the removed pre-1.7 provenance symbolizer. Public `--symbolize` now uses the disk-backed CLPURE1 tracer documented in [PURE_SYMBOLIZER_FORMAT.md](PURE_SYMBOLIZER_FORMAT.md).

The symbolizer observes Luau 0.731 VM debug-step callbacks and finalizes the previous instruction after its post-state is available. Its implementation reads private Luau VM structures and therefore remains pinned to the matching source version.

## Consolidated configuration

All former symbolizer-specific switches are represented by the nineteen positional values of `--symbolize [...]`:

1. instrument every finalized executed instruction;
2. emit CLRBIN instead of the text trace;
3. include complete VM context in retained text events;
4. permit non-pure direct transfers;
5. direct-transfer age limit;
6. ordinary local-symbol invalidation age;
7. symbolized table-vreg entry lifetime;
8. vreg lifetime learning;
9. vreg output-reinforcement threshold;
10. pair-symbolize companion operands;
11. vreg-derived register lifetime;
12. VM interrupt-check guard;
13. live Medal decompilation;
14. segmented live decompilation;
15. short-lived variable-creation symbolization age;
16. arithmetic-operation symbolization;
17. optional decompiler comments;
18. no primary symbolization output; and
19. automatic LLVM optimization.

Field 17 defaults to true; other trailing values default to false/zero. Zero means unlimited for transfer, local, table-vreg, register-vreg, and interrupt bounds. A zero output-reinforcement threshold disables that filter, while a zero variable-creation age disables creation symbolization.

## Symbol roots and lineage

Persistent symbolic locations include global slots, upvalues, and table/userdata fields. Register symbols refer to immutable write-history nodes so overwrites do not corrupt earlier provenance.

The offline Roblox environment exposes the exact metatable identity used by its Instance userdata. The symbolizer compares the post-instruction userdata metatable directly, without invoking script metamethods from the debug hook. This makes Instance values first-class symbolic roots while keeping Vector3 values, signals, connections, and unrelated userdata outside the Instance path.

Instance lineage is retained for:

- `GETGLOBAL`/`GETIMPORT` loads such as `game` and `workspace`;
- `GETTABLE*`/`GETUDATAKS` property or child reads such as `game.Workspace.Part`;
- `NAMECALL*` resolution such as `game:GetService(...)`;
- explicit-self calls such as `game.GetService(game, "Players")`;
- Instance return values from recognized calls;
- Instance-valued parameters entering Luau functions, including entries without a reconstructable caller `CALL`; and
- any otherwise unhandled register write whose exact post-state value is an Instance.

Callable members obtained from an Instance are treated like captured native functions for call-origin analysis. Their first Instance argument/self remains symbolized, and emitted semantics distinguish `INSTANCE_INDEX_READ`, `INSTANCE_NAMECALL_RESOLVE`, and `INSTANCE_FUNCTION_CALL` from ordinary table or script calls.

Exact Instance roots and their direct register transfers are persistent; ordinary local invalidation and vreg expiration do not discard them while the register still contains the Instance userdata.

A direct register/table/global/upvalue transfer normally propagates only when the source is marked pure. Tuple field 4 disables only that purity gate. Tuple field 5 can reject an otherwise valid direct transfer when its previous transfer epoch is too old.

Transforming operations retain origin chains and snapshot the destination's concrete post-instruction value. Primitive operations are type-aware: numeric arithmetic over numbers, string length, boolean logic, and primitive string/number concatenation can remain pure, while values that may invoke table/userdata metamethods stay conservative. Tuple field 10 additionally promotes an unsymbolized companion operand into a pair root when a symbolic operation consumes both values.

## Local and vreg expiration

Tuple field 6 expires ordinary nonpersistent register symbols after more than the configured number of finalized instructions without relevant use. Persistent global and upvalue slots are exempt.

Tuple field 15 creates a short-lived symbol whenever an instruction creates or overwrites a register value, script global, upvalue, or table entry. The configured age is measured from that creation and covers that many subsequent finalized instructions. A new creation resets the age; creation-only register, global, upvalue, and table symbols are discarded after it expires. If the value already has stronger native, Instance, or vreg lineage, the creation marker augments that lineage instead of replacing it.

A symbolized table-vreg entry has its own lifetime beginning at the current table write. Tuple field 7 sets that lifetime; the entry is discarded lazily on its next lookup after expiry. Overwriting the entry always starts a new lifetime and resets its output-reference count. A long-running virtualizer can execute millions of decoder instructions between useful accesses, so field 7 should be zero when retaining dormant table lineage is more important than bounding symbol state.

A value loaded from a persistent table or userdata slot is marked vreg-derived. Tuple field 11 governs this register-resident lineage separately. Overwrite, expiry, or a new symbolization starts a new lifetime and resets its output-reference count. A zero lifetime leaves either kind of vreg active until overwrite.

When tuple field 8 is true, every real access to a finite table-vreg entry and every reuse of a finite register-vreg by a native-symbolization trigger multiplies that lifetime's configured age by 1.1, rounded up and saturating at the integer limit. Analyzer-only provenance lookups do not count as accesses. Zero remains unlimited and is never changed by learning.

Tuple field 9 is a dynamic output filter. Each vreg/table-entry read increments only the current symbol lifetime's count. A positive threshold accepts the threshold-reaching and later instructions for dynamic disassembly/reassembly and live decompilation; earlier rejected events remain in the text trace with `output_reinforcement: non reinforced`. A zero threshold preserves unfiltered output. Static `--disassemble` does not have runtime symbol lifetimes and is not affected.

## Event selection and context

With tuple field 1 false, text events use the normal symbolic-access slice. With field 1 true, every finalized instruction is retained in the text trace. A positive field 9 still gates whether an event enters CLRBIN-backed dynamic reassembly and either live-decompiler stream; ordinary tracing remains complete.

Tuple field 3 does not change symbolic selection. It adds every live frame, register state, raw active stack value, and recent-instruction window to each retained text event.

Read and write lists deduplicate a register within one finalized instruction. Numeric loop handling preserves old-index and step provenance and treats `A+2` as Luau's visible loop index. Generic `FORGLOOP` outputs are captured from the post-instruction control/value registers rather than copied from the iterator function. Native-call boundary analysis follows immutable write graphs back to definitive table/global/upvalue origins.

String `CONCAT` is always a direct symbolization trigger. Every operand and the concrete concatenation result are recorded, and immutable write history is walked back to each operand's definitive origin. Historical table-load origins promote the corresponding table entry to a table vreg and the consumed register to table-derived vreg lineage. Terminal constants, globals, upvalues, and register origins are retained as normal non-vreg operand roots.

When tuple field 16 is true, the same trigger behavior applies to arithmetic bytecodes and recognized optimized or ordinary native paths under `math`, `bit32`/`bit`, and `vector`. Field 16 does not control concatenation; concatenation remains unconditional.

Compact traces use format version 17 and full-context traces use version 18. Derived-symbol `original` fields describe the concrete post-instruction value; provenance remains in the immutable origin/write graph. Direct concatenation, math, and variable-creation events include concrete operand values and discovered origins.

## Backtrace

`--backtrace` is intentionally separate from the tuple because it is an auxiliary artifact shared by symbolization and pure reassembly. It records every finalized instruction and exports numeric provenance/history structures to `control-flow.txt`.

## Execution guard

Tuple field 12 decrements on Luau interrupt callbacks. It protects against unbounded execution but is not an exact bytecode-instruction count.

## Live decompilation

Tuple field 13 captures a complete execution stream and starts its only full decompiler pass after execution finishes. No decompiler work occurs on the VM/debug-step thread. The 15-second periodic worker exists only when tuple field 14 selects segmented output.

With tuple field 14 false, the final pass builds `decompiled.lua` from the complete cumulative execution stream, beginning at its first accepted record, and atomically replaces the prior file. Full output does not synthesize disabled `print` or other native calls. When field 17 is true, direct symbolization triggers are interleaved as sparse `-- symbolize:` comments at their matching stream positions; field 17 false removes those optional annotations. Concrete native arguments and return values remain in the text trace. With field 14 true, the symbolizer records the first accepted observation of each executed `(prototype, PC)` plus accepted runtime-resolved native/Instance calls. Successful periodic passes advance independent instruction/call cursors and publish only the new slice as `decompiled-seg-N.lua`. Segmented runtime calls are placed in a disabled block so resolved calls such as `print(...)` are visible without replaying side effects.

Field 18 disables the primary `symbolization.txt` or `reassembly.bin` writer while leaving in-memory tracing, live-decompiler capture, `control-flow.txt`, and pure-reassembly behavior independent. Stale primary files are removed before execution so they cannot be mistaken for current output.

Field 19 requires field 13 and selects a boolean LLVM O2 pipeline rather than an arbitrary pass count. Medal first emits execution-order Luau assembly to a private temporary file. In full mode, the symbolizer attaches compact post-state evidence to opaque result writes: strings are interned, table pointers become address-keyed proxy identities, exact repeated facts are deduplicated, and distinct values are capped per `(prototype, PC, register, kind)` (4,096 strings, 64 tables, 256 other primitives). The optimizer processes bounded blocks, lifts register values into typed SSA, promotes known table slots through LLVM memory, and represents unsupported or dynamically unsafe instructions as ordered side-effect barriers. After LLVM's standard `default<O2>` pipeline, sink values and barrier IDs are converted back to Lua assembly. Wide results use sequential scratch evaluation and 64-wide publish batches so generated source remains below Luau's register limit. Only the fully lowered file is atomically published. A missing/incompatible LLVM C API or any failed lowering aborts the pass instead of publishing unoptimized output under an optimized label.

At a `CALL`, captured immutable native-function identity is a fallback root when ordinary register/table lineage has expired. Identity-resolved calls participate in the same argument-origin discovery, native return-value symbolization, trace selection, vreg learning, and output-reinforcement decision as lineage-resolved native calls.

At finalization the runtime invalidates any segmented periodic generation, requests cooperative cancellation, and immediately starts a fresh final pass. Full mode has no periodic generation to cancel. Unique temporary paths plus serialized publication ensure an obsolete segmented pass cannot overwrite the final result. In segmented mode, cursor advancement happens only after successful publication, so a failure cannot discard pending records.

## Output commit cadence

Unless field 18 suppresses the primary artifact, normal symbolization artifacts are republished on five-second checks while the VM executes and once more at finalization. Text output is appended from an in-memory buffer; backtrace, CLRBIN, and pure assembly files are fully rewritten. Each publication creates or opens the file, writes and flushes it, then lets the stream close before execution continues, so viewers observe committed contents rather than a permanently open stream.
