# CLRBIN reassembly container

> Historical document: CLRBIN belonged to the removed pre-1.7 provenance symbolizer and is not produced by public `--symbolize`. Current traces use CLPURE1 as documented in [PURE_SYMBOLIZER_FORMAT.md](PURE_SYMBOLIZER_FORMAT.md).

Set `--symbolize` tuple field 2 to `true` to write `reassembly.bin`:

```text
custom-luau --symbolize [instrument,true,context,noPure,transferLimit,invalidateLocals,tableVregTime,vregLearning,vregOutputReinforcement,pair,vregTime,maxInterrupts,decompile,segmented,symbolizeVariableCreation,mathSymbolization,comments,noOutput,autoOptimize] script.luau
```

The actual tuple values are positional booleans/integers; the names above only explain the layout.

`reassembly.bin` is a little-endian, versioned analysis container. It embeds the exact compiled Luau bytecode passed to `luau_load`, execution status, interned strings, and fixed-size records for dynamically captured instructions. It is not itself passed to `luau_load`.

## Version 1 header

| Field | Type | Description |
|---|---|---|
| Magic | 8 bytes | `CLRBIN1\0` |
| Format version | `uint32` | `1` |
| Flags | `uint32` | Bit 0 all-instruction instrumentation, bit 1 truncated, bit 2 legacy timeout marker, bit 3 callback failure |
| Final status | `int32` | Luau execution status |
| Reserved | `uint32` | Zero |
| Bytecode size | `uint64` | Embedded Luau chunk length |
| Record count | `uint64` | Dynamic instruction-record count |
| String count | `uint64` | Interned metadata strings |
| Luau source version | length-prefixed bytes | Pinned source version |
| Chunk name | length-prefixed bytes | Executed chunk name |
| Final error | length-prefixed bytes | Empty on success |
| Bytecode | raw bytes | Exact compiled Luau chunk |
| Strings | repeated length-prefixed bytes | String table |
| Records | repeated fixed-size records | Dynamic execution records |

A length-prefixed string begins with a native `uint32` byte length. Version 1 is emitted on supported little-endian Windows targets.

## Record selection

Tuple field 1 controls text-trace selection:

- `false`: capture the normal symbolic-access slice.
- `true`: capture every finalized executed instruction.

Tuple field 9 then controls dynamic reassembly selection. At zero, every event selected by field 1 can enter CLRBIN. At a positive value, only instructions whose current register-vreg and table-entry reads have reached the minimum lifetime-scoped reference count enter CLRBIN; normal text tracing continues and labels rejected events `non reinforced`.

Every accepted record stores the dynamic instruction number, thread/frame identity, proto/source string IDs, raw instruction and AUX words, stack depth, PC, source line, and confirmation state.

Consumers must validate the magic, version, file bounds, bytecode size, string count, and record count before allocation or parsing.

## Integrated decompiler

Tuple field 13 can be true regardless of field 2. With field 14 false, the runtime retains the accepted cumulative execution stream in memory and builds the full `decompiled.lua` from record one once execution ends. Field 2 only decides whether the CLRBIN container is also persisted as `reassembly.bin`; field 18 can suppress that primary artifact without disabling decompilation.

With field 14 true, numbered segment files are instead generated from newly discovered accepted execution PCs and runtime-resolved calls. Segmented output works whether field 1 or field 2 is true or false, while field 9's lifetime-scoped eligibility gate applies to both dynamic output modes. Field 19 applies an LLVM O2 IR round-trip to either full or segmented Lua before publication.
