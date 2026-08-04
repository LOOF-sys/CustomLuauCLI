# Third-party dependencies

- `medal-decompiler/` is vendored in this source package and is built as a library by the parent CMake project. Its standalone CLI, server, examples, and tests are disabled by default.
- Luau is intentionally not bundled. Run `scripts/vendor_luau.ps1` to clone the pinned Luau source checkout into `third_party/luau`, or pass `-DLUAU_SOURCE_DIR=<path>` when configuring CMake.

Preserve the license files described in `../THIRD_PARTY_NOTICES.md` when redistributing the project.
