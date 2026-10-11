# Third-party notices

## Luau

This project is designed to compile and link the Luau programming language from source.

Luau is Copyright (c) 2019-2026 Roblox Corporation and is distributed under the MIT License. Parts of the Luau VM are based on Lua 5.x, also under the MIT License.

When Luau is fetched or vendored, its authoritative license texts are available as `LICENSE.txt` and `lua_LICENSE.txt` in the Luau source tree. Preserve those files in redistributed source or binary packages as required by their licenses.

## IronBrew 2 (test fixture)

`tests/fixtures/symbolic_ironbrew_obfuscated.lua` is the output of the IronBrew 2
obfuscator (version 2.7.0) for `tests/fixtures/symbolic_ironbrew_source.lua`; the
virtual machine it contains is IronBrew's. It is used only as test input for the
symbolic engine.

IronBrew 2 is Copyright (c) 2019 DefCon42 and is distributed under the MIT License:

> Permission is hereby granted, free of charge, to any person obtaining a copy of
> this software and associated documentation files (the "Software"), to deal in the
> Software without restriction, including without limitation the rights to use,
> copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the
> Software, and to permit persons to whom the Software is furnished to do so,
> subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all
> copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
> IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
> FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
> COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN
> AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
> WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## Medal (decompiler)

`src/decompiler/` is a C++ port of the Medal Luau decompiler (its `ast`, `cfg`,
`restructure` and `luau-lifter` crates), with additions of this project's own;
each file says which part of Medal it ports. `--decompile` and
`symbolic.decompile(LX)` use it.

Medal is Copyright (c) 2024 Jujhar Singh, Mathias Pedersen and is distributed
under the MIT License:

> Permission is hereby granted, free of charge, to any person obtaining a copy
> of this software and associated documentation files (the "Software"), to deal
> in the Software without restriction, including without limitation the rights
> to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
> copies of the Software, and to permit persons to whom the Software is
> furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all
> copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
> IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
> FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
> AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
> LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
> OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
> SOFTWARE.
