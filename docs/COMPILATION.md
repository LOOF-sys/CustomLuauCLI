# Compilation settings

Every script this CLI runs is compiled by Luau's own compiler before it reaches
the VM. The compiler's behaviour is controlled by `Luau::CompileOptions`, and
each field of that struct is exposed as a command-line option. The defaults are
Luau's defaults, `-O1 -g1`.

There is one compile function and every path routes through it, so the settings
apply to the script, `-e` expressions, REPL chunks, `--capture-prelude` and
`--capture-epilogue`, anything the program builds with `loadstring`, the
`--debugger` callback script, and `--disassemble` alike. A disassembly and a run
of the same file therefore describe the same bytecode.

## Options

| Option | Values | Default | `CompileOptions` field |
| --- | --- | --- | --- |
| `-O0`, `-O1`, `-O2` | 0-2 | 1 | `optimizationLevel` |
| `-g0`, `-g1`, `-g2` | 0-2 | 1 | `debugLevel` |
| `--coverage <n>` | 0-2 | 0 | `coverageLevel` |
| `--type-info <n>` | 0-1 | 1 | `typeInfoLevel` |
| `--vector-lib <name>` | identifier | unset | `vectorLib` |
| `--vector-ctor <name>` | identifier | unset | `vectorCtor` |
| `--vector-type <name>` | identifier | unset | `vectorType` |
| `--vector-precision <n>` | 0-1 | 0 | `vectorPrecision` |
| `--mutable-globals <a,b>` | name list | empty | `mutableGlobals` |
| `--userdata-types <a,b>` | name list | empty | `userdataTypes` |
| `--disable-builtins <a,b>` | name list | empty | `disabledBuiltins` |

Every option also accepts the `--name=value` spelling. The three list options
take a comma-separated list and may be repeated, so a long list can be split
across several arguments:

```
custom-luau --mutable-globals game,workspace --mutable-globals script target.luau
```

## What the levels do

**`-O` (optimization).** `-O0` performs no optimization: every branch, every
constant expression, and every local survives into the bytecode. `-O1` is the
baseline level, which optimizes only in ways that keep the bytecode
debuggable. `-O2` adds transforms that do not preserve source structure, most
notably inlining, so a single source line may no longer correspond to a single
run of instructions.

A `--!optimize <n>` hot comment at the top of a script overrides `-O` for that
script, clamped to 0-2. `--!native` forces `-O2` and `--type-info 1` for the
module regardless of what was passed.

**`-g` (debug info).** `-g0` emits none. `-g1` emits line information and
function names, which is what backtraces need. `-g2` adds local and upvalue
names, which is what `debug.getlocal`, `debug.getlocals`, `--debugger`, and the
`context` table need in order to report anything but register numbers.

**`--coverage`.** Instruments the bytecode for coverage collection: `1` per
statement, `2` per statement and expression. It costs both size and speed and
is off by default.
`--coverage 1` adds a `COVERAGE` instruction per statement -- two for the
two-line script above, none at the default level.

**`--type-info`.** Emits the bytecode type section that the native code
generator uses to decide what to specialize. This CLI has no native backend, so
the level only changes the emitted bytecode, not execution.
A typed one-function script disassembles to 249 bytes at level 1 and 207 at
level 0 -- the difference is the type section, which nothing here reads.

**`--mutable-globals`.** By default the compiler assumes a global that is only
ever read holds the same table for the whole run, and bakes field reads through
it into an import constant. Naming a global here disables that, so `game.Foo`
resolves through the live global every time. Needed when the environment or the
script itself reassigns a global that other code reads fields from.

For `local x = math.floor(1.5)`, the fused import becomes a real table read,
while a global that was not named keeps its import:

```
$ custom-luau --disassemble script.luau
GETIMPORT R0 3 [math.floor]

$ custom-luau --disassemble --mutable-globals math script.luau
GETIMPORT R0 1 [math]
GETTABLEKS R0 R0 K2 ['floor']
```

**`--disable-builtins`.** Keeps a library function as a real call instead of
lowering it to a fastcall. Entries are `"name"` or `"lib.name"`. Useful when the
environment replaces a library function and the fastcall path would bypass the
replacement.

The same script emits one `FASTCALL` by default and none under
`--disable-builtins math.floor`.

## Modes that change the defaults

`--executor`, `--symbolize`, and `--devirtualize` switch the defaults to
`-O0 -g2`, because all three correlate bytecode against source: `-O0` keeps the
branches, constants, and local lifetimes that `-O1` may legally erase, and
`-g2` keeps the names. An explicit `-O` or `-g` on the command line always
wins, so the mode default never overrides a level that was asked for.

This matters when comparing two runs. `--executor script.luau` and
`--roblox script.luau` compile the same source to *different* bytecode, so
instruction offsets from one are not comparable with the other. Pass the same
levels to both runs to remove the difference:

```
custom-luau --executor -O1 -g1 target.luau
custom-luau --roblox   -O1 -g1 target.luau
```

## What Roblox uses

Roblox ships `-O1 -g1` -- Luau's defaults -- and raises the optimization level
per script through the `--!optimize 2` hot comment or `--!native`. Studio uses
`-g2` for scripts it needs to debug. It also configures the vector options,
because in the Roblox engine `Vector3` *is* the VM's native vector type:

```
vectorLib   = "Vector3"
vectorCtor  = "new"
vectorType  = "Vector3"
```

and marks the globals that a place can reassign as mutable. The list used in
Luau's own compiler tests is:

```
Game, Workspace, game, plugin, script, shared, workspace
```

**Do not copy the vector settings into this CLI.** `Vector3` here is userdata
with a metatable, not the native `vector` type, so folding is wrong for it. At
`-O2`, where the compiler constant-folds builtins, `--vector-lib Vector3
--vector-ctor new` turns `Vector3.new(1, 2, 3)` into the vector constant
`LOADK R2 K2 [1, 2, 3]`, and this environment does not treat that as a Vector3:

```
$ custom-luau --executor -O2 --vector-lib Vector3 --vector-ctor new vec.luau
vec.luau:2: attempt to index vector with 'Magnitude'

$ custom-luau --executor -O2 --vector-lib Vector3 --vector-ctor new -e 'print(typeof(Vector3.new(1,2,3)))'
vector
```

Without the flags the same script prints `Vector3` and `3.7416573867739413`.
Below `-O2` nothing folds, so the options are inert rather than harmful. They
exist for compiling scripts aimed at a host where the native vector really is
the vector type.

`--mutable-globals` with the Roblox list is safe here, and matches what Roblox
compiles with:

```
custom-luau --roblox --mutable-globals Game,Workspace,game,plugin,script,shared,workspace target.luau
```

Neither is applied automatically by `--roblox`, because turning either on
silently would change the emitted bytecode of every existing run.
