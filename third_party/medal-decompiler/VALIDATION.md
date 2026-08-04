# Validation Record

Validation date: 2026-07-29

## Build configurations exercised

The source tree was configured and built with warnings promoted to errors using:

- GCC 14.2.0, C++20, Ninja;
- Clang 17.0.0, C++20, Ninja;
- Clang 17.0.0 with AddressSanitizer and UndefinedBehaviorSanitizer.

The Visual Studio 2022 presets and CMake package metadata were schema/configuration reviewed on Linux. A Visual Studio generator cannot be executed without Windows and the Visual Studio installation, so the delivered environment did not run an MSVC link. The code contains explicit MSVC warning/runtime settings, Winsock linkage, and Windows socket branches, and the presets target `Visual Studio 17 2022` x64 directly.

## Automated test coverage

`medal-tests` currently performs 98 explicit checks, including:

- Lua 5.1 auto-detection and normal constants;
- big-endian chunks, 64-bit counts, and 32-bit floating `lua_Number`;
- exact 64-bit integral `lua_Number` above `2^53`;
- debug local names and binary string escaping;
- `SETLIST C == 0` extended data words;
- skip-form `LOADBOOL`/`LOADB` side-effect preservation;
- numeric-loop restructuring;
- multi-result generic iterator fallback handling and zero-result recovery;
- a closure with 255 capture descriptors;
- every stable Luau bytecode version from 3 through 9;
- Luau debug local metadata;
- a Luau closure with 255 `CAPTURE` descriptors;
- keyed opcode decoding and a clean wrong-key failure;
- version-9 integer, table-with-constants, userdata, and double-vector handling;
- noncanonical integer-sign recovery and positive integer overflow rejection;
- serialized Luau compiler errors;
- experimental-version rejection;
- empty, truncated, trailing, and over-limit input;
- ULEB128 overflow rejection;
- strict warning promotion;
- explicit state-machine output and disabled-fallback failure;
- 2,000 deterministic malformed byte arrays.

## Commands

GCC warning-clean build:

```sh
cmake -S . -B build-gcc -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=g++ \
  -DMEDAL_WARNINGS_AS_ERRORS=ON
cmake --build build-gcc
ctest --test-dir build-gcc --output-on-failure
```

Clang warning-clean build:

```sh
cmake -S . -B build-clang -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DMEDAL_WARNINGS_AS_ERRORS=ON
cmake --build build-clang
ctest --test-dir build-clang --output-on-failure
```

Sanitizer build:

```sh
cmake -S . -B build-asan -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DMEDAL_BUILD_SERVER=OFF \
  -DMEDAL_WARNINGS_AS_ERRORS=ON \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-asan
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 \
  ctest --test-dir build-asan --output-on-failure
```

Package-consumer validation installs the project into a temporary prefix and configures a separate CMake project using:

```cmake
find_package(medal_decompiler CONFIG REQUIRED)
target_link_libraries(consumer PRIVATE medal::decompiler)
```

The local server is also exercised through `GET /health`, valid Base64 decompilation, authentication rejection, malformed Base64 rejection, and oversize-body rejection before packaging.
