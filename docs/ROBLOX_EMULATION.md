# Offline Roblox-style environment

`--roblox <script-parent>` enables a local DataModel and creates the input source as a server-side `Script` beneath the requested parent. `--executor` instead creates a client-side `LocalScript` named `script` with `Parent == nil` and enables the safe executor-flavored helper globals. Executor mode does not accept a script-parent argument.

Neither mode communicates with a Roblox process.

## DataModel and instances

The object model provides stable instance IDs, class names and inheritance, parent/child ancestry, path lookup, properties, attributes, cloning, destruction, common defaults, services, a local player, character, and camera.

Instances are exposed to Luau as userdata with locked metatables. `__index`, `__newindex`, and `__namecall` route property access, child lookup, methods, signals, and service behavior through the local object graph.

When symbolization is enabled, the environment supplies that exact Instance-metatable identity to the tracer. Instance-valued global loads and register writes are therefore recognized without calling metamethods from the debug hook. Property/child indexing, colon namecalls, explicit-self calls such as `game.GetService(game, "Players")`, Instance-valued function parameters, and Instance-valued results retain their full symbolic path and are analyzed like native Luau environment calls.

The compatibility layer includes common methods such as child/ancestor searches, `IsA`, clone/destroy, attribute APIs, pivot/bounds helpers, player queries, humanoid/tween/sound operations, and common service-specific calls. Unsupported members fail locally rather than falling through to a Roblox client.

## Datatypes and globals

Implemented value userdata includes `Vector2`, `Vector3`, `Color3`, `UDim`, `UDim2`, `CFrame`, `Rect`, `NumberRange`, and lazy `EnumItem` values. Common constructors, arithmetic, indexing, string conversion, and selected methods are provided.

The environment registers `game`, `workspace`, `script`, services, `Instance`, Roblox datatype constructors, `Enum`, signals/connections, `require` for local ModuleScripts, `task`, `wait`, `warn`, and JSON/GUID helpers. `--executor` additionally registers the function and alias surface exercised by the upstream [UNC environment check](https://raw.githubusercontent.com/unified-naming-convention/NamingStandard/refs/heads/main/UNCCheckEnv.lua), including closure/debug helpers, virtual files, crypt/base64 names, request aliases, Drawing, and WebSocket.

Executor compatibility remains an analysis sandbox: file APIs use an in-memory virtual filesystem, request/WebSocket/input/clipboard/console operations are deterministic local stand-ins, and no helper attaches to a client, injects input, performs arbitrary host I/O, or grants host process access.

Task spawn/delay and several service actions use deterministic local approximations rather than Roblox's production scheduler.

## Model loading

`--datamodel <file> <parent>` is repeatable. Every model is parsed before the script is created and its roots are attached beneath the resolved parent.

Supported inputs:

- Binary `.rbxm` chunks with INST, PROP, PRNT, and SSTR handling.
- XML `.rbxmx` item/property trees.
- Raw LZ4-compressed binary chunks.
- Zstandard-compressed chunks when a compatible Zstandard runtime DLL/shared library is available.
- Common scalar, string, vector, color, dimension, frame, range, rectangle, enum/token, and instance-reference properties.

Parsing is bounded by configurable file, chunk, string, and instance limits. Unknown property types are skipped or preserved with warnings where possible.

## DirectX 11 renderer

Windows builds create a local DirectX 11 window after the script returns:

- BaseParts render as colored boxes using their CFrame, Size, Color, and Transparency.
- Visible GuiObjects render as screen-space quads using Position, Size, AnchorPoint, ZIndex, BackgroundColor3, and BackgroundTransparency.
- Left/right GUI clicks fire button signals.
- Part hit regions route clicks to child ClickDetectors when present.
- RunService frame signals and BindToRenderStep callbacks are pumped by the renderer loop.

The renderer is intentionally small. It does not implement Roblox's full material, lighting, mesh, terrain, text/font, physics, audio, animation, networking, or replication stacks.

## Compatibility boundary

The implementation aims to run and inspect many ordinary Roblox-style scripts in a deterministic local sandbox. It cannot promise every Roblox class, property, function, security identity, scheduler edge case, or engine side effect. Code should check for the specific APIs it needs, and model-loader warnings should be reviewed when fidelity matters.
