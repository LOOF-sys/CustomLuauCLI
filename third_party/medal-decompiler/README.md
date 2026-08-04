# Medal Decompiler — C++ Port

A dependency-light C++20 library and command-line application for reading and reconstructing source from:

- official Lua 5.1 binary chunks;
- stable Luau bytecode versions 3 through 9;
- keyed Luau opcode streams, including the compatibility key used by the original Medal server.

This repository is a native C++ rewrite of the original Rust workspace. It does not shell out to, embed, or require the Rust implementation.

> A decompiler reconstructs behavior from bytecode. It cannot recover comments, original formatting, or names that were stripped by the compiler, and difficult control flow may be emitted as an explicit state machine instead of idiomatic source.

## What changed

The port replaces unchecked parsing and panic-style failure paths with a bounded reader and structured diagnostics. Important fixes include:

- Lua 5.1 header-driven endianness, integer, `size_t`, and `lua_Number` decoding;
- exact 64-bit integral `lua_Number` preservation instead of routing values through `double`;
- Lua 5.1 `SETLIST C == 0` extended-word support;
- closure descriptor widths up to the format maximum of 255 captures;
- Luau debug metadata support instead of rejecting debug chunks;
- stable Luau bytecode versions 3–9 and type-info versions 0–3;
- Luau integer, table-with-constants, userdata, and double-vector constants/opcodes used by current version-9 chunks;
- checked string, function, instruction, constant, recursion, and total-item limits;
- checked jump targets, AUX words, capture descriptors, table keys, child functions, and debug ranges;
- deterministic Lua 5.1-compatible binary string escaping;
- a structured emitter with a valid state-machine fallback for irreducible or unsafe-to-restructure control flow;
- a bounded local HTTP server with a fixed worker pool, queue limit, body limit, timeouts, optional bearer token, and strict Base64 validation;
- a CMake package that consumers can use with `find_package(medal_decompiler CONFIG REQUIRED)`.

See [PORTING_NOTES.md](PORTING_NOTES.md) for the architecture mapping and a fuller defect list.

## Requirements

- CMake 3.25 or newer;
- a C++20 compiler;
- Visual Studio 2022 with the **Desktop development with C++** workload on Windows;
- Ninja only when using the optional portable Ninja presets.

There are no third-party runtime or parser dependencies.

## Visual Studio 2022 build

### Open-folder workflow

1. Extract the source tree.
2. In Visual Studio 2022, select **File → Open → Folder** and open the repository root.
3. Select the `vs2022-x64` configure preset.
4. Build either the Debug or Release configuration.
5. Run `medal-tests` from Test Explorer, or use the terminal commands below.

Visual Studio reads `CMakePresets.json` directly and groups the targets under `Medal/Libraries`, `Medal/Applications`, `Medal/Examples`, and `Medal/Tests`.

### Developer Command Prompt

```bat
cmake --preset vs2022-x64
cmake --build --preset vs2022-release
ctest --preset vs2022-release
```

The normal Release executables are written to:

```text
out\build\vs2022-x64\Release\medal.exe
out\build\vs2022-x64\Release\medal-server.exe
out\build\vs2022-x64\Release\medal-tests.exe
```

For a static MSVC runtime, replace the configure/build/test presets with:

```bat
cmake --preset vs2022-x64-static
cmake --build --preset vs2022-static-release
ctest --preset vs2022-static-release
```

That preset uses `/MT` in Release and `/MTd` in Debug. The default preset uses the normal DLL runtime (`/MD` or `/MDd`).

A one-command configure/build/test workflow is also available:

```bat
cmake --workflow --preset vs2022-release
```

## Portable CMake build

```sh
cmake --workflow --preset ninja-release
```

Equivalent individual steps:

```sh
cmake --preset ninja-release
cmake --build --preset ninja-release
ctest --preset ninja-release
```

Equivalent manual configuration:

```sh
cmake -S . -B out/build/release \
  -DCMAKE_BUILD_TYPE=Release \
  -DMEDAL_BUILD_CLI=ON \
  -DMEDAL_BUILD_SERVER=ON \
  -DMEDAL_BUILD_TESTS=ON
cmake --build out/build/release
ctest --test-dir out/build/release --output-on-failure
```

## Command-line use

```text
medal [decompile|disassemble|both] [options] <input-file|->
```

Typical commands:

```bat
medal script.luac
medal decompile --format lua51 script.luac -o script.lua
medal both --format luau --key 1 script.bytecode -o script.luau
medal decompile --format luau --key 203 script.bin -o script.luau
medal disassemble --format luau --key 203 script.bin
```

Use `-` as the input or output path for standard input/output:

```bat
type script.bin | medal both --format luau --key 203 -
```

Run `medal --help` for the complete option list.

### Format selection

`--format auto` recognizes the Lua 5.1 signature and otherwise attempts Luau. Explicit selection is preferable when processing untrusted or wrapper-formatted data.

### Luau opcode key

The decoder applies:

```text
decoded_opcode = encoded_opcode * key (mod 256)
```

Official open-source Luau bytecode normally uses key `1`. `--key 203`, or the CLI shortcut `--roblox-key`, is retained for compatibility with the input convention used by the original Medal project. It is not a universal key for every producer or wrapper.

## Local HTTP server

The optional server preserves the original `POST /decompile` workflow while removing the hard-coded secret and adding resource controls.

```bat
medal-server --bind 127.0.0.1 --port 3000 --base64 --format luau --key 203
```

With authentication:

```bat
medal-server --token replace-with-a-long-random-value
```

Routes:

```text
POST /decompile    Base64 bytecode by default, or raw bytes with --raw
GET  /health       Readiness response
```

The server is plain HTTP. Keep the default loopback bind unless a trusted reverse proxy provides TLS and access control. More detail is in [SECURITY.md](SECURITY.md).

## C++ library API

```cpp
#include <medal/decompiler.hpp>

#include <cstdint>
#include <vector>

std::vector<std::uint8_t> bytecode = load_bytecode();

medal::DecompileOptions options;
options.format = medal::BytecodeFormat::Auto;
options.output_mode = medal::OutputMode::Both;
options.luau_opcode_key = 1;

medal::DecompileResult result = medal::decompile(bytecode, options);
if (result.success) {
    use_source(result.source);
    use_disassembly(result.disassembly);
}
```

Every failure is returned through `DecompileResult::diagnostics`; malformed input is not expected to escape as an exception through the public API. See `examples/library_example.cpp` for a complete program.

### Install and consume with CMake

```bat
cmake --install out\build\vs2022-x64 --config Release
```

Consumer project:

```cmake
cmake_minimum_required(VERSION 3.25)
project(example LANGUAGES CXX)

find_package(medal_decompiler 2 CONFIG REQUIRED)

add_executable(example main.cpp)
target_link_libraries(example PRIVATE medal::decompiler)
target_compile_features(example PRIVATE cxx_std_20)
```

Point `CMAKE_PREFIX_PATH` at the install prefix when configuring the consumer.

## CMake options

| Option | Default | Purpose |
|---|---:|---|
| `MEDAL_BUILD_CLI` | `ON` | Build `medal` |
| `MEDAL_BUILD_SERVER` | `ON` | Build `medal-server` |
| `MEDAL_BUILD_TESTS` | `ON` | Build `medal-tests` when `BUILD_TESTING` is enabled |
| `MEDAL_BUILD_EXAMPLES` | `OFF` | Build the library API example |
| `MEDAL_WARNINGS_AS_ERRORS` | `OFF` | Promote compiler warnings to errors |
| `MEDAL_STATIC_CRT` | `OFF` | Use `/MT` or `/MTd` with MSVC |

## Output and compatibility limits

The parsers are designed to reject invalid data safely, but reconstructed source remains best-effort:

- comments and stripped identifiers are unrecoverable;
- optimized register reuse can require synthetic local variables;
- some optimization hints and VM-internal operations are represented as comments;
- irreducible control flow may use `local __pc` plus `while true do`;
- custom encryption, compression, container headers, or producer-specific bytecode mutations must be removed before calling the parser;
- future or experimental Luau versions are rejected until their layouts are audited;
- generated source should be reviewed and tested before being treated as semantically equivalent to the original program.

Use `disassemble` or `both` when investigating a chunk that produces suspicious high-level output.

## Validation

The included test executable covers portable Lua 5.1 layouts, extended instructions, debug metadata, stable Luau versions, keyed opcodes, version-9 constants, extreme closure widths, parser limits, strict mode, state-machine fallback, and 2,000 deterministic malformed inputs. The exact validation record is in [VALIDATION.md](VALIDATION.md).

## Credits and license

The original project was created by Jujhar Singh and Mathias Pedersen. Their copyright and MIT license are preserved in [LICENSE.txt](LICENSE.txt), and the original memorial attribution is retained in [CREDITS.md](CREDITS.md).
