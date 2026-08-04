# Pure symbolizer format

`--symbolize [disassemble,decompile,llvm,branch-depth]` records every executed Luau VM instruction in `symbolization-pure.bin`. `--symbolize-pure` remains an accepted spelling for compatibility, but it selects the same implementation. The file is an analysis container, not a chunk accepted by `luau_load`.

## Runtime model

The debug-step callback reads the active frame, stable prototype ID, program counter, exact instruction word, and AUX word when present. It also emits compact structural bits for frame entry/resumption/exit, calls, returns, backward loop edges, numeric and generic loops, closure definitions, table definitions, local-lifetime starts, and conditional branches.

The callback does not snapshot register values, tables, strings, symbolic histories, or provenance graphs. Records are buffered in 1 MiB and streamed to disk. Final prototype-based decompilation reads the original compiled chunk and sparse call-width hints; it does not expand the complete execution log into an in-memory record vector.

Tuple field 4 is an integer. Zero disables autonomous reconstruction. A positive value selects its side-branch depth. It does not add a provenance sidecar to the primary execution and does not change the `CLPURE1` binary layout. After the first decompile and optional LLVM pass, an isolated secondary VM activates the immutable value/provenance graph.

Each secondary write node contains its destination version, prior destination version, exact source-node versions, operation identity, observed value, and executed-instruction index. Main edges do not consume depth. Math partner operands, Lua-script call arguments attached to a return edge, and the table/index operands attached to a `GETTABLE` origin consume one level. Scripted returns never terminate an origin search; they lead through the returned register version toward constants, table loads, or native C-closure return values. Only native C-closure call results are terminal call-return origins.

A `CALL` marker means an activation site. A function definition is identified only by `NEWCLOSURE` or `DUPCLOSURE`, and its block ends according to that prototype's bytecode. Pairing every `CALL` with a later `RETURN` would be incorrect for native calls, recursion, coroutines, tail calls, and errors.

Luau can fuse an Instance `NAMECALL` with its immediately following `CALL` and omit a debug-step callback for the latter. When the next observed PC proves that paired call executed, the tracer inserts its exact static `CALL` word into `CLPURE1`, preserving complete runtime instruction order.

## CLPURE1 container

All integers are little-endian. The fixed header is 72 bytes:

| Offset | Size | Field |
|---:|---:|---|
| 0 | 8 | Magic `CLPURE1\0`. |
| 8 | 4 | Container version, currently `1`. |
| 12 | 4 | Options/completion flags. |
| 16 | 4 | Signed Luau VM completion status. |
| 20 | 4 | Record encoding, currently `2`. |
| 24 | 8 | Executed instruction-record count. |
| 32 | 8 | Original compiled Luau bytecode size. |
| 40 | 8 | Encoded instruction-record byte count. |
| 48 | 8 | Runtime call-hint count. |
| 56 | 4 | Luau version string size. |
| 60 | 4 | Chunk-name string size. |
| 64 | 4 | Execution-error string size. |
| 68 | 4 | Reserved, zero. |

The payload contains the Luau version, chunk name, unchanged compiled root chunk, instruction records, sparse call hints, and optional execution error in that order.

Header flag bits are:

| Bit | Meaning |
|---:|---|
| 0 | End-of-run dynamic disassembly requested. |
| 1 | Final structured decompilation requested. |
| 2 | LLVM end optimization requested. |
| 3 | Container finalized. |
| 4 | Trace callback failed. |
| 5 | Script ended with a nonzero VM status, including Escape cancellation. |
| 6 | Execution was marked timed out. |

## Instruction records

Each record begins with a control byte:

| Bit | Meaning when set |
|---:|---|
| 0 | Reuse the preceding frame serial. |
| 1 | Reuse the preceding prototype ID. |
| 2 | Derive PC from the preceding instruction width. |
| 3 | A four-byte AUX word follows the instruction. |
| 4 | An unsigned LEB128 structural mask follows the instruction/AUX. |
| 5-7 | Reserved and required to be zero. |

Unset reuse fields are unsigned LEB128 values. The exact four-byte instruction and optional AUX word follow. Prototype ID `0xffffffff` denotes code outside the compiled root chunk.

Structural-mask bits are:

| Bit | Marker |
|---:|---|
| 0 | Function frame entered. Followed by parent-frame serial. |
| 1 | Existing frame resumed after another frame/coroutine ran. |
| 2 | One or more frames exited. Followed by exit count. |
| 3 | Call site. |
| 4 | Return site. |
| 5 | Backward loop edge. Followed by target PC. |
| 6 | Closure/function definition. |
| 7 | Table definition. |
| 8 | Debug-local lifetime begins after this instruction. |
| 9 | Numeric-for setup or latch. |
| 10 | Generic-for setup or latch. |
| 11 | Conditional branch. |

`symbolization-pure.luauasm` renders sequence, frame, prototype, PC, these markers, and the exact decoded instruction on each line.

## Runtime call hints

Each call hint has a 28-byte prefix: prototype ID, PC, signed argument count, signed return count, 64-bit observation count, and a 32-bit resolved-callee byte length. The named number of UTF-8 bytes follows the prefix. `-1` means missing or conflicting width evidence. An empty target means no stable native identity was observed. Hints refine dynamic-width call sites and recover stable native C-function paths without retaining ordinary runtime values.

## End-of-run outputs

- The binary container is always written.
- Tuple field 1 writes the dynamic marked disassembly.
- Tuple field 2 decompiles the complete compiled prototype tree once. Functions are emitted once at their closure sites; loops and branches are structurally reconstructed; transient runtime activations are not emitted as `__frames` tables.
- Tuple field 3 runs the LLVM O2 Luau lowering on the reconstructed assembly before `decompiled.lua` is atomically published. Unsupported dynamic operations remain ordered barriers.
- Positive tuple field 4 runs the secondary depth-limited provenance pass, writes the filtered direct slice to `autonomous-reconstruction.luauasm`, optionally passes that slice through a second LLVM O2 pass, and publishes `decompiled.lua` without dispatcher tables or provenance comments.

Unless explicitly overridden, `--symbolize` compiles at `-O0 -g2`. This preserves source branches and debug-local lifetimes that optimized bytecode may erase.

Pressing Escape while the console owns the input cancels at the next VM instruction poll. The trace is finalized first, then requested disassembly, LLVM, and decompilation outputs run normally. The process exits with status 130 after publishing partial-run artifacts.
