# C++ Porting Notes

## Scope

The original repository was a Rust workspace with separate crates for AST representation, control-flow analysis, Lua 5.1 deserialization, Luau lifting, SSA-related transforms, restructuring, a local server, and a worker front end. The C++ rewrite consolidates those layers into a smaller native library while preserving the useful pipeline boundaries:

```text
byte span
  → bounded reader
  → Lua 5.1 or Luau parser
  → normalized module / prototype / instruction model
  → control-flow validation
  → structured source emitter or state-machine fallback
  → source, disassembly, and diagnostics
```

The Cloudflare-style worker front end was not translated because it is not a native C++ component. Its local decompilation role is covered by `medal-server`, while embedders can call the C++ library directly.

## Source layout

| Path | Responsibility |
|---|---|
| `include/medal/decompiler.hpp` | Stable public C++ API |
| `src/byte_reader.hpp` | Bounds-checked primitive, string, float, and ULEB128 reads |
| `src/internal.hpp` | Normalized IR, limits, diagnostics, and parser declarations |
| `src/lua51_parser.cpp` | Lua 5.1 header/prototype/instruction parser |
| `src/luau_parser.cpp` | Luau chunk/prototype/instruction parser |
| `src/emitter.cpp` | Source reconstruction, control-flow handling, and disassembly |
| `src/decompiler.cpp` | Public API boundary and exception-to-diagnostic conversion |
| `src/cli.cpp` | File/stdin command-line front end |
| `src/server.cpp` | Bounded local HTTP front end |
| `tests/tests.cpp` | Binary fixture builders, regressions, and malformed-input stress tests |

## Defects addressed during the rewrite

### Parser reliability

The original code frequently used `unwrap`, assertions, indexing assumptions, and explicit unimplemented branches. Those paths could terminate the process on corrupt, truncated, newer, or merely unusual chunks. The public C++ API catches internal parse failures and returns stable diagnostic codes instead.

The reader performs checked arithmetic before every read or allocation-sensitive count. Configurable limits cover input bytes, strings, total string bytes, functions, recursion depth, instructions, constants, and aggregate items.

### Lua 5.1 portability

Lua 5.1 chunks describe their producer ABI in the header. The rewrite honors:

- little- or big-endian encoding;
- 1-, 2-, 4-, or 8-byte Lua integers and `size_t` values where representable;
- four-byte instructions, as required by the official VM;
- four- or eight-byte floating `lua_Number` values;
- one-, two-, four-, or eight-byte integral `lua_Number` values.

Integral 64-bit constants remain integers in the IR so values above `2^53` are not rounded through IEEE-754 `double`.

`SETLIST` with `C == 0` consumes and records its following raw block-index word. Lua closure capture descriptors are treated as closure metadata instead of executable instructions, including the maximum 255-descriptor case.

### Luau format updates

The original parser only recognized a narrower version range and rejected debug metadata. The rewrite accepts stable bytecode versions 3–9, checks type-info versions, handles userdata remapping, parses line/local/upvalue debug data, and recognizes current version-9 additions represented in the upstream format.

All constant indices, child prototype indices, table keys, closure constants, AUX words, jump destinations, line accumulators, and debug ranges are checked. Invalid opcode keys and unknown or experimental versions produce diagnostics rather than arithmetic faults or panics.

### Source generation

The emitter uses valid Lua 5.1 decimal escapes for arbitrary byte strings. It attempts common structured conditionals and numeric loops, but only when the jump layout can be represented safely. Otherwise it emits an explicit program-counter state machine. This is intentionally less pretty than inventing incorrect structured control flow.

The normalized disassembler remains available even when the source reconstruction is not satisfactory.

### Server hardening

The original local service embedded a secret and accepted requests without strong resource controls. The native server instead provides:

- loopback-only default binding;
- optional runtime bearer token;
- timing-resistant token comparison;
- strict Base64 padding checks;
- maximum header and body sizes;
- read/write timeouts;
- a bounded pending queue;
- a fixed worker pool;
- no implicit TLS or public-network claim.

## Intentional differences

- The implementation is C++20 rather than a line-for-line syntax translation.
- Parser and emitter errors are structured values, not process panics.
- The library has no global mutable parser state and can be called concurrently with separate result/options objects.
- The server is optional and is not required to use the decompiler.
- Experimental/future Luau versions are rejected instead of guessed.
- The output banner identifies the format and warns that the source is reconstructed.

## Compatibility note

The `203` opcode-key shortcut is retained because the original Medal workflow expected it. The library default is key `1`, matching ordinary open-source Luau serialization. Consumers should supply the actual key used by their bytecode producer rather than assuming either value universally.
