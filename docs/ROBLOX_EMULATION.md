# Offline Roblox-style environment

`--roblox [local|server] <script-parent>` enables a local DataModel and creates the input source beneath the requested parent: `server` (the default) as a `Script`, `local` as a `LocalScript`. Either way the script is a real child of that parent, so `script.Parent` is an Instance and `script:GetFullName()` agrees with the chunk name. `--executor` instead creates a *detached* client-side `LocalScript` named `script` with `Parent == nil` -- which is what an executor actually presents -- and enables the safe executor-flavored helper globals. Executor mode does not accept a script-parent argument.

Neither mode communicates with a Roblox process.

## DataModel and instances

The object model provides stable instance IDs, class names and inheritance, parent/child ancestry, path lookup, properties, attributes, cloning, destruction, common defaults, services, a local player, character, and camera.

Instances are exposed to Luau as userdata with locked metatables. `__index`, `__newindex`, and `__namecall` route property access, child lookup, methods, signals, and service behavior through the local object graph.

The environment exposes that exact Instance-metatable identity to its debug-hook consumers, so Instance-valued loads and register writes are recognised without calling metamethods from the hook. Property/child indexing, colon namecalls, explicit-self calls such as `game.GetService(game, "Players")`, Instance-valued function parameters, and Instance-valued results retain their full symbolic path and are analyzed like native Luau environment calls.

The compatibility layer includes common methods such as child/ancestor searches, `IsA`, clone/destroy, attribute APIs, pivot/bounds helpers, player queries, humanoid/tween/sound operations, and common service-specific calls. Unsupported members fail locally rather than falling through to a Roblox client.

### Known gap: `TextService:GetTextSize`

Not implemented, and **not for want of trying** -- it was measured against a
real client (Studio harness, probe `TEXT2`) specifically to find out whether a
captured table could stand in for it. It cannot, for three independent reasons:

**Character widths do not add.** At size 16 in SourceSans:

```
t = 4.66666698   e = 6.66666698   s = 5.33333349   t = 4.66666698
sum of the four = 21.3333344
GetTextSize("test") = 20.6666679
```

The 0.667 difference is kerning, so a per-character table is not enough -- it
would need per-PAIR data.

**Width does not scale with the size.** The same string, same font:

```
size    8   ->  10.666667    ratio to size 16 = 0.516   (not 0.5)
size   32   ->  40.6666679   ratio to size 16 = 1.968   (not 2)
size   64   ->  80           ratio to size 16 = 3.871   (not 4)
size  100   -> 125.333336    ratio to size 16 = 6.065   (not 6.25)
```

So a table would be needed per size as well as per character pair.

**Every font differs, and not only in width.** `"test"` at size 16:

```
SourceSans  20.6666679 x 16      Code         32          x 16
Arial       23.333334  x 16      Arcade       37.3333359  x 16
Gotham      25.333334  x 16      LuckiestGuy  36          x 16
RobotoMono  29.333334  x 16      Legacy       35.3333359  x 24
```

Note `Legacy`: a requested size of 16 answers a HEIGHT of 24.

Together those need a font rasterizer with the real font files, not a lookup
table. Two things about it **are** captured, and are recorded here so the next
person does not have to re-measure:

```lua
-- the refusal an anti-tamper sample compares, verbatim
GetTextSize('test', 16, Enum.Font.Unknown, ...)
  --> Enum.Font.Unknown can't be passed to TextService:GetTextSize()

GetTextSize("", 16, SourceSans, big)      --> 0, 16      (height, no width)
GetTextSize("a
b", 16, SourceSans, big)  --> 7.33333349, 32   (two lines)
```

**Leaving it absent is a deliberate choice, not an oversight.** An absent
member raises `GetTextSize is not a valid member of TextService`, which any
call detects; an implementation returning invented numbers is detectable too,
by anything that compares a known value, and is harder to notice because it
looks right. Given both are detectable, the absent one at least does not put a
fabricated measurement into the emulator.

### The place name and `--placename`

`game.Name` reports `Place1` by default, and `--placename <name>` changes it:

```powershell
.\custom-luau.exe --roblox server ServerScriptService --placename "My Game" .\s.luau
```

One literal drives **four** surfaces, so they always agree:

```lua
game.Name                 --> Place1
tostring(game)            --> Place1
game:GetFullName()        --> Place1
game.NoSuchProp           --> NoSuchProp is not a valid member of DataModel "Place1"
```

This used to answer the literal `Game`, on the stated grounds that a client does.
It does not: a real client answers the **place's name**. Measured against a real
client (Studio harness, probes `DMNAME1` and `INST1`), which answered `Place4`
and then `Place5` as the place changed. `Game` is a string no client produces,
which made it a fingerprint on its own.

Because the name varies with the place there is no single right literal, so it
is a flag. The default `Place1` is Studio's name for a fresh unsaved place --
a string a client really does produce. **Set it if a sample checks the name.**
An empty `--placename ""` is refused, for the same reason `--placeid 0` is: it
would surface as `DataModel ""`, which no place produces either.

A descendant's path still leaves the DataModel out, which a client also does:

```lua
part:GetFullName()        --> Workspace.Part123     (not Place1.Workspace.Part123)
```

### Place identity and `--placeid`

`game.PlaceId` and `game.GameId` both report `2521313714` by default, and
`--placeid <id>` changes them:

```powershell
.\custom-luau.exe --roblox server ServerScriptService --placeid 123456789 .\s.luau
```

Two things about this are deliberate.

**It must be non-zero.** A protected build reads the id and treats a
non-positive one as "not a real place":

```lua
local id = game.GameId
if type(id) ~= "number" then ... end
if not (id <= 0) then return end
error("", 0)
```

That `error("", 0)` stops the run with an **empty message**, which is close to
the worst diagnostic there is — nothing prints, nothing names a cause. So the
default is never zero, and `--placeid 0` is refused at the command line rather
than silently replaced: an explicit zero almost always means the caller's own id
variable was empty, and saying so beats emulating a place that cannot exist.

**The default is a real-looking id, not a small one.** A five-digit place id is
a tell in its own right — nothing published sits down there — so a build reading
`PlaceId` to decide whether it is running somewhere real gets a suspicious
answer even though the value is technically valid.

`PlaceId` and `GameId` are given the **same** value. On Roblox they are
different things, a place versus the universe containing it; this host has
always reported them equal, and separating them would mean a second flag and a
second invented number.

### Property signals: the same value, and re-entrancy

Measured in Studio (2026-10-12):

- **A write of the value a property already holds fires nothing** — neither
  `Changed` nor `GetPropertyChangedSignal`. `part.Name = "A"` three times
  fires each once. This host fired every write, so a handler that writes its
  own property back (Infinite Yield's `enableshiftlock`, on
  `DevEnableMouseLock`) recursed until the native stack gave out.
- **A signal re-entered from its own handlers stops after 80 fires**, with
  an error: a `Transparency` handler that sets a new value each time runs 80
  times, then `Maximum event re-entrancy depth exceeded for
  Object.TransparencyChanged when calling anonymous function on line N in
  <script>` is reported and nothing more runs. (Studio ran this deferred, one
  handler after another; this host runs handlers at once, nested, and stops at
  the same count.)

`tests/roblox_property_signals_runtime.cmake` checks both.

## Datatypes and globals

Implemented value userdata includes `Vector2`, `Vector3`, `Color3`, `UDim`, `UDim2`, `CFrame`, `Rect`, `NumberRange`, and interned `EnumItem` values. Common constructors, arithmetic, indexing, string conversion, and selected methods are provided.

#### Components are stored as float32

Every scalar component of these datatypes is stored at **float32** width, as on a
client, and the narrowing happens at construction. This is confirmed by capture
(RBX_63) for `UDim`, `UDim2`, `Rect`, `Color3` and `CFrame`, and this host
reproduces all of them:

```lua
UDim.new(1.1).Scale     --> 1.1000000238418579
UDim2.new(1.1).X.Scale  --> 1.1000000238418579
Color3.new(0.3).R       --> 0.30000001192092896
```

**This matters for any offline modelling of a UDim2.** A scale of `0.1` is stored
as `0.10000000149011612`, so resolving a `UDim2` to pixels must narrow the scale
*before* multiplying by the parent size:

```
r(r(0.1) * 173) + 7  -->  24.30000114440918     correct
r(0.1  * 173) + 7    -->  24.299999237060547    one ULP wrong
```

Shapes whose scales are dyadic (`0.25`, `0.1875`, `0.0625`) are exactly
representable and hide the difference entirely, which is how this stayed unnoticed
through a long run of Path2D work.

`UDim.Offset` is an **int32**, and this host's handling of non-integer and
out-of-range values is **measured**, not assumed: it truncates toward zero and
returns `-2147483648` for overflow, infinity and NaN, matching a client on all
fifteen rows of a half-integer ladder from -3.5 to +3.5 plus the overflow and
non-finite cases.

The negative half-integers are what settle it. A single value at 2.5 cannot
distinguish truncation from round-half-even — both answer 2. `-3.5` and `-1.5`
are where the two part company, and a client truncates on both:

| value | Roblox | truncate | half-away | half-even |
| --- | --- | --- | --- | --- |
| -3.5 | -3 | -3 | -4 | -4 |
| -1.5 | -1 | -1 | -2 | -2 |
| +2.5 | 2 | +2 | +3 | +2 |

`Ray`, `Region3`, `TweenInfo` and `Path2DControlPoint` are record datatypes with
their real members: `Ray` has `Origin`/`Direction`/`Unit` plus `ClosestPoint` and
`Distance`, `Region3` has `CFrame`/`Size` plus `ExpandToGrid`, `TweenInfo` has
all six members with Roblox's defaults (`1`, `Quad`, `Out`, `0`, `false`, `0`),
and `Path2DControlPoint` has `Position`/`LeftTangent`/`RightTangent` across all
three documented constructor overloads.

*** ONLY `Font` IS STILL A PLACEHOLDER. *** This sentence used to list eleven
types as placeholders; ten of them have since been given their real members and
the list was never updated. Verified by reading each one 2026-08-30:

| datatype | members |
|---|---|
| `NumberSequence`, `ColorSequence` | `Keypoints` |
| `NumberSequenceKeypoint` | `Time`, `Value`, `Envelope` |
| `ColorSequenceKeypoint` | `Time`, `Value` |
| `PhysicalProperties` | `Density`, `Friction`, `Elasticity`, ... |
| `Region3int16` | `Min`, `Max` |
| `Axes`, `Faces` | `X`/`Y`/`Z` and the six face booleans |
| `DateTime` | `UnixTimestamp`, `UnixTimestampMillis` |
| `PathWaypoint` | `Position`, `Action`, `Label` |

`Font` alone still raises on `Family`, `Weight` and `Style`, and keeps its
constructor arguments readable by numeric index instead. It also ACCEPTS a bad
weight where a client raises `Invalid value for enum 'FontWeight'` -- a silent
divergence, unlike the raising members. It has not been implemented because its
member set and tostring shape have never been captured, and inventing them is
how DockWidgetPluginGuiInfo got its overflow rule wrong until a capture fixed it.

All of them are userdata carrying a `__type`, so `typeof` and `type` answer as
they do on Roblox rather than reporting `table`.

`tostring` matches Roblox's formatting, which is `%g` per component rather than
`%f`: `Vector3.new(1, 2, 3)` is `1, 2, 3`, not `1.000000, 2.000000, 3.000000`.
A `CFrame` prints twelve components (position then the rotation matrix in
row-major order), `Region3` prints `<cframe>; <size>`, and `Path2DControlPoint`
prints its members by name. Datatype equality compares those full renderings, so
two `CFrame`s that differ only in rotation are correctly unequal.

`Vector2` and `Vector3` implement their full documented surface, including
`Abs`, `Ceil`, `Floor`, `Sign`, `Angle`, `Max`/`Min` (which take a tuple), and
for `Vector3` the `FromNormalId` and `FromAxis` constructors. `Vector2:Cross`
returns the scalar z of the 3D cross product, and its `Angle(other, isSigned)`
is unsigned unless asked, matching the documented difference from
`Vector3:Angle(other, axis)`.

`Random` is a stateful userdata with `NextInteger`, both `NextNumber` forms,
`NextUnitVector`, `Clone` and `Shuffle`. It reproduces **Roblox's own stream**:
PCG32 with multiplier `6364136223846793005` and increment `105`, seeded by
`state = 0`, step, `state += seed`, step. `NextInteger(lo, hi)` consumes one
draw and scales it by the span width; `NextNumber` consumes two, the second
being the high word, and rounds the full 64-bit value to nearest. Seeds truncate
through `int64`, so `Random.new(1.5)` equals `Random.new(1)`.

This was verified against a live client: 100 consecutive outputs of
`Random.new(12345):NextInteger(1, 1000000)` reproduce exactly. A script that
seeds a `Random` and compares against hardcoded values -- an obfuscator's
environment check -- now agrees.

`Enum` and each enum type are userdata, as they are on Roblox: `type(Enum.Material)`
is `"userdata"`, `typeof(Enum.Material)` is `"Enum"` (the enum's own name is *not*
the type), and `tostring` renders `Enums`, `Enum.Material` and
`Enum.Material.Plastic` respectively. None of them print a heap address, so an
enum's string form is stable across runs. `item.EnumType` returns the same object
as `Enum.<name>`, so identity comparison works.

`Secret` is created by `HttpService:GetSecret(name)` and supports the
documented `AddPrefix`/`AddSuffix` chaining. Its contents never surface --
`tostring` reports `Secret(<hidden>)` whatever has been added. Roblox does not
document its own placeholder text, so that exact string is a guess.

### Finding members this host is missing

The API dump is authoritative about what *exists*, so an absent member can be found
without capturing a client at all:

```
python tools/gen_surface_probe.py
custom-luau --executor tests/fixtures/surface_probe.luau
```

`custom-luau-surface-probe-runtime` runs it in ctest and holds the classes the
Luraph samples construct — Frame, ScreenGui, Folder — at **zero gaps**. Instance
and Path2D are asserted member-by-member in `instance_properties`.

**Two rules make the output trustworthy. Both were learned by nearly shipping the
opposite.**

#### Read the dump's `Security` field, not just the member list

A member carrying any security context, or tagged `NotScriptable`, is unreachable
from a LocalScript and **a real client raises on it**. Four `Path2D` members look
absent and are `RobloxScriptSecurity`:

```
SelectedControlPoint  SelectedControlPointData  Transparency  GetSegmentCount
```

Adding them because the dump lists them would answer where a client refuses — a
tamper tell, and the reverse of the defect being chased.

#### Existence is not correctness

The probe checks shape, never behaviour. A member can be present, the right type,
and wrong — **and present-but-wrong is worse than absent**, because a nil index
fails loudly while a broken member succeeds and misbehaves quietly. Two got as far
as building:

- **`childAdded` existed and never fired.** Registered as its own signal name, it
  typechecked as an `RBXScriptSignal` while the model fired `ChildAdded`. A script
  connecting to it would connect successfully and never run. Deprecated aliases
  must resolve to the canonical name and share one connection list.
- **`BackgroundColor` went stale.** It, `BorderColor` and `BasePart.BrickColor` are
  BrickColor *views* over `BackgroundColor3` / `Color`. Stored as defaults they
  stop tracking the instant a script assigns the underlying value — the ordinary
  way these are set. They must be **computed**.

Both passed an existence-and-type probe. The tests now assert the *firing* and the
*following*.

#### Do not bulk-fill by INVENTION — bulk-CAPTURE is a different thing

The rule is about where the values come from, not how many you add at once.

**Inventing** a default trades a loud failure for a quiet wrong one and is still
forbidden. **Capturing** one is just measurement done efficiently, and the probe
harness makes it cheap: a single probe can read several hundred absent members off
a live client in one round trip. Done that way, the gap closes without a single
value being guessed.

**A canary count is meaningless without the SCOPE it was measured over.**
Against 90 probed classes the canary went from 2,079 absent members to 881 —
properties 706 → 6, events 117 → 0, all from captured values, leaving 875
functions.

Re-run today the same host reports **2,682 absent across 318 classes**, and
nothing about its member surface changed. The cause is the canary's own
definition of what it should probe: `modelled_classes()` infers the host's
class list by regex over the `{"Child", "Parent"}` pairs in
`RobloxModel.cpp`. Adding 433 inheritance edges — work aimed at `IsA`, which
went from 259 wrong relationships to 0 — silently widened the probe by 228
classes, each contributing a member surface the host has never modelled.

Both numbers are correct. They measure different things, and only one of them
was ever about the host getting worse.

**The instrument moved, not the subject, and no test could have said so** —
every generated table still agreed with the host and the whole suite passed
either way. Two habits catch this:

- **Read the provenance line before hunting a cause.** The fixture header
  carries `sha256 <hash> (N enums, M classes)` for the dump it came from. When
  the count jumped, the natural inference was that the API dump had been
  swapped; the stamp was identical on both sides and said plainly that it had
  not. An hour went into the wrong explanation because the refutation was in a
  header nobody read.
- **Quote a canary number with its class count, not alone.** "881" and "2,682"
  describe the same host.

Whether `modelled_classes()` *should* track the inheritance table is a real
question and is deliberately left open: knowing a class's parent is not the
same as modelling its members, so the wider scope reports genuine absences on
classes this host only ever claimed an `IsA` edge for.

What remains is the function side, which is not a
capture problem: those need network calls, CSG, animation and data persistence
this host has nothing to perform. **Do not stub them** — a method that exists and
cannot do its job is a worse tell than a missing one, because the failure moves
somewhere else.

Where a value is genuinely unmeasured, prefer present-with-a-documented-default
over raising (raising aborts a script that runs on a client) but label it
unverified in the source and the test, as `HttpService.HttpEnabled` is.

Four member types could not be seeded through the model's property map at all —
`Content`, `BrickColor`, `NumberSequence`/`ColorSequence` and `Font` — and were
held back on the grounds that "the model has no such type". That reasoning was
wrong: `BasePart.BrickColor` has exactly the same problem and has always worked,
because it is served as a **computed view** from the environment layer. All four
now take that route.

### The REVERSE audit: members this host wrongly ANSWERS

The forward probe above finds members a client has and this host lacks. The
reverse direction — members this host answers that a client refuses — is the one
that actually gets an emulator caught, and nothing finds it by accident: no
sample was failing, and no test covered it.

Run it by asking the dump what a class should **not** have, then reading each one:

```
for every scriptable member of every class in the dump
    that CLS does not have (directly or by inheritance)
        read it off an instance of CLS
        anything that answers is a leak
```

Four surfaces, all now at zero, and every one of them was leaking:

| surface | was | now |
|---|---|---|
| methods on the wrong class | 128 of 183 names | 0 |

**Every one of those four audits was under-powered, and each hid real
defects.** They were rebuilt from the dump on 2026-08-31 to cover every
creatable class plus every service the dump names — 684 targets instead of a
hand-picked 18 to 23:

| surface | old scope | new scope | found by widening |
|---|---|---|---|
| methods | 14 reads, 1 class | 859,313 pairs, 684 classes | the `game` blind spot |
| events | 4,747 reads, 18 classes | 184,101 reads, 684 classes | `Path2D.SelectionChanged` |
| properties | 37,237 reads, 23 classes | 1,114,911 reads, 684 classes | **42 leaks** |
| `IsA` | 724, **positive only** | 1,426 + **317,633 negative** | **3 wrong edges** |

All four now read zero. The residual rows are name lookup finding a *child*:
`workspace.LocalPlayer`, and `game.Chat` once the audit has itself called
`GetService("Chat")`. Reading `obj[name]` cannot tell a member from a child, and
on a real client services genuinely are children of `game`.

**The `IsA` audit is the one worth dwelling on**, because it reported "0 of 724
wrong" while three edges were wrong the whole time. It only ever checked that
relationships which *should* hold *do*. It never asked the opposite question —
whether a class claims an ancestor it has no right to — and that is the
direction that matters, because the class then answers an entire surface a
client refuses. `Path2D` was claiming `GuiBase2d`, its own **sibling**, and so
answered the three Absolutes, `AutoLocalize`, `Localize`,
`RootLocalizationTable`, four `SelectionBehaviour` properties, `SelectionGroup`
and `SelectionChanged`.

**An audit that can only confirm is not an audit.** Whenever one of these
reports zero, check which half it is measuring before believing it.

The method row deserves a caveat, because for a while it was the weakest of the
four. The audit behind it read **14 names on a single Part** — next to 4,747
reads for events, that is not a measurement, it is a spot check. Rebuilt from
the dump it now reads **465,763 (class, method) pairs across 372 classes**, and
still reports zero leaks.

Two bugs in the first version of that wider audit are worth keeping, because
both made a correct host look broken:

- **`Deprecated` is not absent.** A deprecated member with no security is still
  present and callable — `BasePart.GetRenderCFrame`,
  `Humanoid.GetPlayingAnimationTracks`, `InputAction.Fire`. Excluding them made
  16 correct answers look like leaks.
- **A name can be a method on one class and a property on another.**
  `DataModel.IsLoaded` is a method; `ImageLabel.IsLoaded` is a property.
  `Seat.Sit` is a method; `Humanoid.Sit` is a property. Reading `obj[name]`
  cannot tell them apart, so a class must be excused for any name it holds in
  *any* member kind.

Both would have been reported as 22 host defects. Neither was.
| properties on the wrong class | 19 across 24 classes | 0 |
| events on the wrong class | **1,655 of 4,747 reads** | 0 |
| `IsA` relationships | 259 of 724 wrong | 0 |

The events case is the worst of the four and not because of the count: a script
can *connect* to a signal that should not exist and then simply never fire, which
reads as a bug in the script rather than as a missing member.

**Both directions must be asserted on every fix.** Over-scoping is the obvious
failure mode: scoping `Changed` to the class the dump names refused
`part.Changed` everywhere, because `Changed` is declared on `Object`, the root
above `Instance`. The positive half of the test caught it on the first run.

One known false positive: `workspace.LocalPlayer` answers, but as a **child**
named `LocalPlayer`, which is ordinary Roblox name lookup and not a leak. An
audit that reads `obj[name]` finds children too.

### Values that look computed and are not

#### An 8-bit colour default has no arithmetic rule -- do not derive one

A colour default that looks like `k/255` is a **stored float32 constant**, not a
value computed at runtime. `k/255` falls between two float32 neighbours on 126 of
the 256 levels, and a client does not pick the same neighbour every time:

```
k = 27   Frame.BorderColor3      0.105882354    f32(27 / 255)
         TextButton.TextColor3   0.105882362    f32(27 * f32(1/255))
k = 53   splits the same way between the same two properties
```

Identical input, different output, same client -- so **no function of `k` can
produce both.** Different properties were authored through different paths and
each kept whichever constant that path produced.

Both mistakes here have been made and shipped, in both directions:

- a division rule, which missed `TextButton.TextColor3` and `Fire.SecondaryColor`;
- a reciprocal-multiply rule derived from three channels that happened to agree,
  which fixed those and **regressed `Frame.BorderColor3` in the opposite
  direction**.

The check that catches either one takes a single line: **does any `k` appear on
both sides of the split?** It does. Run that before believing any rule fitted to
colour channels.

Two further traps, both hit while resolving this:

- **A large sample from one surface is not a rule.** The `BrickColor` palette
  matches the reciprocal form on 89 discriminating values and zero division ones,
  which looks decisive and proves nothing -- that palette is a measured literal
  table, so the sample only shows which neighbour it was *authored* on.
- **The `Part.Color` quantiser is measured at exactly one level, 76, which is a
  level where the two neighbours agree.** Its form is therefore not pinned by
  anything. It uses the divided form as the safer default for an unmeasured
  surface; reading back any level among the 126 that differ would settle it.

So: **take each measured colour from its own capture, and never by analogy with a
nearby property.** The helpers in `RobloxModel.cpp` are named
`channel8Divided` / `channel8Reciprocal` to keep `k` readable -- they name which
neighbour was measured, they do not encode a rule.

#### The same trap, again: number RENDERING is per-datatype too

A datatype's `tostring` does not use one shared number format. Measured, RBX_116:

```
PhysicalProperties.new(1.1, 0.3, 0.5)   "1.10000002, 0.300000012, 0.5, 1, 1, 1"
NumberSequence.new(0.1, 0.9)            "0 0.1 0 1 0.9 0 "
```

Both hold float32s. `PhysicalProperties` prints **nine significant digits**; the
sequence prints six -- at nine, `0.1` would render `0.100000001`. So the nine-digit
form is scoped to that one datatype, and **lifting it into the shared formatter
fixes one row and breaks four.**

Two more renderings worth knowing:

- **The sequence forms end with a TRAILING SPACE.** Each keypoint emits its fields
  each followed by one, including the last. `NumberRange` has it too (`"5 10 "`),
  which is easy to misread as column padding in a capture.
- **`Axes` must be filtered to X/Y/Z when printing its members.**
  `Axes.new(Enum.Axis.X)` also sets `Left` and `Right` -- an axis spans two faces --
  so an unfiltered member dump gives `"X, Left, Right"` where a client says `"X"`.

The general rule is the one above: **score a candidate rendering against every
captured row, not the rows that motivated it.**

#### ...and so is the spelling of INFINITY and NaN

The same seam runs through the non-finite values, and it splits them THREE ways.
Measured 2026-08-31 (probes INFFMT / NANFMT):

```
Vector2, UDim, UDim2, Rect, CFrame    INF   -INF   NAN
Vector3, plain numbers                inf   -inf   nan
Color3, NumberRange                   inf   -inf   -nan(ind)
```

NaN carries no sign anywhere: `tostring(-(0/0))` is `nan`, and
`Vector2.new(0/0, -(0/0))` is `NAN, NAN`.

*** THE THIRD ROW IS A TRAP AND IT WAS NEARLY "FIXED". *** `-nan(ind)` is an
MSVC spelling. Seeing it come out of this host reads exactly like a platform
artifact leaking through -- and it is not one. **A real client prints it too,
because Roblox is built with MSVC as well.** The host already matched; changing
it would have manufactured a divergence out of correct behaviour. Only the five
uppercase datatypes were ever wrong.

The same trap caught `debug.info(math.huge, "f")`, which raises

```
invalid argument #1 to 'info' (level can't be negative)
```

Infinity is not negative, so the message looks plainly wrong. A client answers
exactly that, for `math.huge`, `-math.huge` and `nan` alike. **Both of these
look like obvious bugs on inspection and neither is.** Measure before believing
your reading of a message -- the emulator is allowed to be as odd as the thing
it emulates, and usually has to be.

#### Many numeric properties CLAMP on write, and a write can be REFUSED

Assigning to a numeric property does not always store what you gave it. A sweep
of 194 numeric members found **84 that transform the value**, and this host
stored the raw number for all but two of them -- silently, because an
out-of-range stored number raises nothing and reads back looking deliberate.

The bounds are per property and measured, never derived from what a plausible
range would be:

```
Camera.FieldOfView          [1, 120]        SurfaceGui.PixelsPerStud  [1, 10000]
AudioFader.Volume           [0, 3]          AudioFilter.Frequency     [20, 22000]
AudioEqualizer.HighGain     [-80, 10]       AudioPitchShifter.Pitch   [0.5, 2]
```

**The non-finite cases cannot be derived from the bounds** and are stored per
property, because the client is not consistent about them. All three of these
occur:

```
AlignOrientation.MaxAngularVelocity   nan -> 0     clamped to the low bound
Atmosphere.Density                    nan -> nan   stored as-is
AirController.MoveSpeedFactor         nan -> 1     REFUSED; the value stands
```

*** THE THIRD KIND IS A TRAP, AND IT COST TWO WRONG ANSWERS. *** A refused write
leaves the property at whatever it already held. Probe it with a REUSED object
and you cannot tell that from a clamp -- the reading is just whatever the
previous assignment left behind. A first probe assigned a sequence to one
camera, `-inf` left it at 1, the `NaN` that followed was refused, and the
leftover 1 was recorded as "NaN clamps to 1". It does not: on a fresh camera
NaN leaves the default 70 untouched.

**Measure one fresh instance per assignment.** It is the only way to separate
"clamped to a value that happens to equal the default" from "refused". Where the
two coincide they are indistinguishable, and then it does not matter which you
implement.

A second lesson from the same work: the first sweep took **one property per
class** and so covered 194 of 934 numeric members. Replacing a hand-written
`SurfaceGui.PixelsPerStud` rule with the generated table therefore un-clamped
it, because the sweep had never measured it. **A generated table silently drops
whatever the generator did not look at**; check its coverage against the full
set before deleting the code it replaces.

#### Constructors do not share a convention either

Each one had to be measured on its own, and they disagree:

```
Rect.new         SORTS its corners, componentwise
NumberRange.new  RAISES "NumberRange: invalid range"
Color3.new       neither -- Color3.new(2, -1, 0.5) keeps all three
BrickColor.new   falls back to Medium stone grey (both -1 and 99999)
```

`Rect.new(-3, 4, -9, 1)` answers `-9, 1, -3, 4`, whose corners are **neither of
the points passed in** -- that is what rules out a whole-point swap in favour of
a componentwise min/max. It also accepts only 0, 2 or 4 arguments, and two
arguments is the *Vector2* overload, so two numbers is a type error rather than
an arity one.

`Color3.fromHSV` neither wraps the hue nor clamps saturation and value, and its
two edges are asymmetric: the sector index is **clamped above at 5** rather than
taken modulo 6, while a **negative** index matches no case at all and the result
stays black. That model was fitted to nine measured points and then checked
against five it had not been fitted to -- all five exact, including
`fromHSV(3, 1, 1)` giving `1, 0, -12`. **A model tested only on the data that
produced it proves nothing.**

`custom-luau-ctor-format-runtime` pins all 46 rows.

### Roblox's library additions

Roblox adds members to two stock Luau libraries, and this host adds the same
ones.

`utf8` gains `nfcnormalize`, `nfdnormalize` and `graphemes`. These are real
decomposition and composition, not stubs -- but they are **not** standard
Unicode normalisation, because a real client's are not either. Hangul composes
and decomposes arithmetically; everything else uses the tables generated into
`src/UnicodeNormTable.hpp` by `tools/gen_unicode_norm_table.py`.

**Three measured deviations from the standard, all reproduced deliberately**
(captured 2026-09-03 through the Studio harness, probes NORM1/NORM2/NORM3, and
pinned by `tests/unicode_normalize_runtime.cmake`):

- `nfdnormalize` writes a **NUL codepoint** after expanding a *singleton* -- a
  codepoint whose primary canonical decomposition is one codepoint. It is
  positional and one per singleton, not a terminator: `"a" U+2126 "b"` gives
  `61 CE A9 00 62`, and `U+2126 U+212B` gives `CE A9 00 41 CC 8A 00`. A
  non-singleton gets none: `U+00E9` gives `65 CC 81`. `utf8.len` counts the NUL
  and `nfd(nfd(x))` keeps it, so it is a real codepoint, not a stray byte.
- `nfcnormalize` never expands a singleton at all, so `U+212B` comes back as
  `U+212B` where the Unicode answer is `U+00C5`.
- **Neither direction does canonical ordering.** `"q" U+0307 U+0331` comes back
  unchanged, though `U+0331` has the lower combining class.

This matters more than it looks. A pass-through implementation returns its input
unchanged, which is correct only for already-normalised text -- and obfuscators
specifically feed decomposed text through these functions because a host that
passes it through is caught by a single length check. A Luraph v14.8 sample
calls both and DIGESTS the answers, so a "more correct" answer is a wrong digest
rather than a harmless improvement.

*** THE ORIGINAL WAS VERIFIED AGAINST THE WRONG ORACLE. *** It was checked
against Python's `unicodedata` over 14,426 strings in both directions -- that is
the STANDARD, not the thing being emulated. It agreed with the standard on all
14,426 and still differed from a real client on ten of the seventeen rows that
were eventually measured. An oracle that is not the emulated system confirms
only that the code is self-consistent.

`graphemes(s [, i [, j]])` iterates extended grapheme clusters, yielding each
cluster's start and end byte offsets. A client's segmentation is **standard
UAX #29 on Unicode 17.0.0** -- unlike its normalisation, this one IS the
standard: it passes all 764 cases of 17.0's `GraphemeBreakTest.txt` (and every
15.1 and 16.0 case but the one 17.0 changed). The version shows in three places:
U+0897 is Extend (16.0), Myanmar conjuncts join through Indic_Conjunct_Break
(17.0), and the 689 assigned non-emoji symbols 17.0 removed from
Extended_Pictographic (U+2701, U+2605, the mahjong tiles, ...) break after a
ZWJ. This host carries the three properties the rules read in
`src/GraphemeBreakTable.hpp`, generated from the 17.0 UCD files by
`tools/gen_grapheme_table.py`. Measured 2026-10-17; pinned by the `graphemes`
fixture of `tests/client_maths_runtime.cmake`. Two client behaviours are not in
the standard:

- **Ill-formed UTF-8 never raises.** A byte that cannot start a sequence
  (80-C1, F5-FF) is a unit of its own; a sequence stops at the first byte
  outside its allowed range *and takes that byte with it* (`E2 28 A1` splits
  `[E2 28][A1]`, `ED A0 80` splits `[ED A0][80]`, `C2 'x'` is one unit); one cut
  off by the end is what it read. Each bad unit is an ordinary character
  (Other): it takes a following combining mark and follows a Prepend.
- **The bounds.** A negative `i` or `j` counts from the end, and one that lands
  before the string gives an empty iterator; 0 means 1; `j` past the end is the
  end; `i` past the end or `i > j` is empty. Iteration starts at the cluster
  that *contains* byte `i` and yields every cluster that *starts* at or before
  `j`, whole -- so `utf8.graphemes("d" .. U+034D, 2, 2)` yields `1-3`. Nothing about
  the bounds raises. (This host used to raise "initial position out of bounds"
  and cut clusters at `j`.)

`debug` gains `profilebegin`, `profileend`, `getmemorycategory`,
`setmemorycategory`, `resetmemorycategory` and `dumpcodesize`. The profiling and
memory-category calls are accepted and recorded but have no offline effect.

### Strictness

The environment is as unforgiving as Roblox is, because leniency is itself
detectable:

- **Unknown member reads throw.** `part.NoSuchProperty` raises
  `NoSuchProperty is not a valid member of Part "Part"` and
  `vector.NoSuchField` raises `NoSuchField is not a valid member of Vector3`,
  rather than answering `nil`. This is worth knowing before writing code against
  the environment: `if obj.SomeOptionalThing then` is an error, not a nil test.
  Use `obj:FindFirstChild(name)` or a `pcall` for speculative reads.
- **Datatypes are immutable.** `vector.X = 5` raises `X cannot be assigned to`.
- **`Instance.new` validates the class name**, raising
  `Unable to create an Instance of type "NoSuchClass"`. The accepted set is
  every class the Roblox API dump does not tag `NotCreatable`, generated into
  `src/RobloxClassTable.hpp` by `tools/gen_class_table.py`; services are absent
  by construction, so `Instance.new("Workspace")` fails as it does on Roblox.
- **Constructor coercion follows Roblox's split.** `Vector3`, `Vector2`, `UDim`,
  `UDim2` and `Color3` coerce a non-number argument to `0`, while `Random` and
  `NumberRange` raise. `NumberRange.new()` with no argument raises.
- **Unknown members throw on every Roblox object**, not just Instances and
  datatypes: `RBXScriptSignal` and `RBXScriptConnection` included.
- **Whether an argument error names the function DEPENDS ON THE PATH, and this
  used to be written as a blanket rule.** Both forms are measured against a real
  client, and the emulator reproduces both:

  ```
  part[{}]        invalid argument #2 (string expected, got table)
  Rect.new(1, 2)  invalid argument #1 to 'new' (Vector2 expected, got number)
  ```

  The MEMBER-KEY path omits the clause -- naming it would leak `__index`, which
  does not appear on Roblox. CONSTRUCTORS keep it: `to 'new'` is what a client
  prints (captured 2026-08-31, probe RECTHSV). Reading the old blanket rule and
  "fixing" the constructor messages to match it would manufacture a divergence
  out of correct behaviour.

The environment registers `game`, `workspace`, `script`, services, `Instance`, Roblox datatype constructors, `Enum`, signals/connections, `require` for local ModuleScripts, `task`, `wait`, `warn`, and JSON/GUID helpers. `--executor` additionally registers the function and alias surface exercised by the upstream [UNC environment check](https://raw.githubusercontent.com/unified-naming-convention/NamingStandard/refs/heads/main/UNCCheckEnv.lua), including closure/debug helpers, virtual files, crypt/base64 names, request aliases, Drawing, and WebSocket.

Executor compatibility remains an analysis sandbox: file APIs use an in-memory virtual filesystem, request/WebSocket/input/clipboard/console operations are deterministic local stand-ins, and no helper attaches to a client, injects input, performs arbitrary host I/O, or grants host process access.

### Wait timing and `--slow-wait`

Offline, `wait()` and `task.wait()` resume as soon as the scheduler comes round,
which is microseconds. On Roblox they are tied to different signals and take
measurably different amounts of time: about **34.2 ms** for `wait()` and about
half that, **17.1 ms**, for `task.wait()`.

That difference is observable. A script that times its own waits, or compares
the two against each other, can tell this host from Roblox with one loop --
and the ratio is as much a tell as the absolute value.

`--slow-wait` applies the measured durations as a floor, including for
`wait(0)` and `task.wait(0)`, which still cost a full quantum on Roblox:

```text
                default        --slow-wait     Roblox
wait()          ~0.0000039 s   0.0342 s        0.0342 s
task.wait()     ~0.0000008 s   0.0171 s        0.0171 s
ratio           varies         2.000           ~2.0
```

An explicit longer wait is unaffected: `wait(0.5)` is 0.5 s either way, since
the floor only raises a request below the quantum.

It is opt-in because it makes any wait-driven loop run at real speed. That is
exactly what you want when timing is being measured, and exactly what you do not
want when replaying a script that waits thousands of times.

`task.wait`, `task.delay`, `task.defer`, `task.spawn`, `task.cancel` and
`signal:Wait()` run on a cooperative scheduler modelled on Roblox's: they
genuinely suspend the calling coroutine and resume it on a later frame, and
waiting costs real time. Parallel Luau actors are not emulated, so
`task.synchronize`/`task.desynchronize` remain no-ops. Several service actions
are still deterministic local approximations. See the task scheduler section of
the README.

A run does not end the moment the main body returns. Pending scheduled work is
drained first, and it genuinely runs: a script whose last statement is
`task.delay(3, fn)` prints its own final line, waits three seconds, runs `fn`,
and only then exits. That matches Roblox, where a script returning does not
cancel what it scheduled -- the game is still there to fire the timer. The cost
is that a script scheduling a long delay holds the process for that long, so a
harness timing how long a script takes to "finish" is timing the timer rather
than the script. `task.cancel` on the handle releases it immediately.

### `game.Loaded` and `game:IsLoaded()`

A client runs an early script before its DataModel has finished loading. So
here, in both `--roblox` and `--executor`, `game:IsLoaded()` answers `false`
when the script starts, and `game.Loaded` fires 100 ms of scheduler clock
later, at the first scheduler step past that point. `IsLoaded()` answers `true`
from then on. Firing it is pending work, so even a script that only connects
`game.Loaded` and returns sees its handler run, and every run lasts at least
100 ms. A script that busy-waits on `IsLoaded()` without yielding never sees it
turn true, and neither would a client. The 100 ms are wall time: under
`--debugger`, which slows a script down, `Loaded` lands at a different point of
the program than without it (Luraph v15 then takes a path that prints `Roblox
scheduler: cannot resume dead coroutine`). A waiter the program closed before
`Loaded` fired is dropped quietly -- and so, since 2026-10-16, is any closed
waiter: a wake pushes its resume values before resuming, and on a thread
`coroutine.close` emptied that made `coroutine.status` read "suspended", so
`coroutine.create(task.wait)`, `resume(co, 0)`, `close(co)` (Luraph v15.1 does
exactly this) still printed the message. The scheduler now treats a thread with
no frames and nothing below its resume values as finished.

Before 2026-10-11 the game was loaded from the start and `Loaded` never fired,
so `game.Loaded:Wait()` waited forever.

### The record datatypes

Beyond the value userdata above, a set of datatypes is modelled as *records*:
`Ray`, `TweenInfo`, `NumberSequence`, `ColorSequence`, `PhysicalProperties`,
`Region3`, `Axes`, `Faces`, `DateTime`, `Font`, `PathWaypoint`,
`Path2DControlPoint`, `BrickColor`, `RaycastResult`, `Vector2int16`,
`Vector3int16`, `OverlapParams`, `RaycastParams`, and the six below. Each gets
its own metatable, so `typeof` reports the datatype name and two records of
different types never compare equal. Equality is **componentwise**, never a
comparison of formatted strings — see *Formatting and equality* above.

Six of these were registered by NAME ONLY until 2026-08-30: `typeof` was right
and everything reachable *through* them was a guess. They were captured from a
real client and implemented. The details matter because none of these defects
*raised* — a guest got a plausible wrong answer instead of an error.

| datatype | what a client has | what this host had |
| --- | --- | --- |
| `Content` | `none`, `fromUri`, `fromAssetId`, `fromObject` | a `new` a client does **not** have, and none of the four |
| `RotationCurveKey` | five members | constructed, then refused every read |
| `FloatCurveKey` | 2 **or** 3 arguments; unset tangents are `nil` | demanded 3; tangents were `0` |
| `SecurityCapabilities` | a real set type; `Instance.Capabilities` is one | `Instance.Capabilities` was `number 0` |
| `CatalogSearchParams` | fourteen writable members | none; every write refused |
| `DockWidgetPluginGuiInfo` | tostring is the only observable | tostring was the type name |

`SharedTable` is the one still outstanding. It constructs and then raises on
every index — a **loud** failure rather than a wrong answer, which is why it is
safe to leave. Doing it properly means a new object type: its keys are arbitrary
(including numbers, so a string-keyed store would collide `s[1]` with `s["1"]`),
it is opaque to `pairs`/`next`/`ipairs`/`rawget`, `#` raises rather than
answering, and it carries eight statics plus a frozen state.

#### Three things worth knowing about the record datatypes

**The missing-member message is not uniform.** Reading a member that does not
exist gives a quoted name on some types and a bare one on others, on the same
client in the same run:

```
'RotationValue' is not a valid member of RotationCurveKey      quoted
'NOT_A_REAL_MEMBER' is not a valid member of CatalogSearchParams
'InitialDockState' is not a valid member of DockWidgetPluginGuiInfo
Value is not a valid member of Content                          bare
Capabilities is not a valid member of SecurityCapabilities      bare
```

Two reflection paths inside a client produce the two forms. Do not unify them.

**Neither is the enum-argument message.** A bad enum argument produces at least
three different sentences, and which one appears is a property of the
*datatype*, not of the enum:

```lua
FloatCurveKey.new(0, 5, "Cubic")   --> Invalid value for enum 'KeyInterpolationMode'
SecurityCapabilities.new("Run...") --> Invalid value for enum 'SecurityCapability'
TweenInfo.new(1, "Quad")           --> TweenInfo.new second argument expects Enum.EasingStyle input
PathWaypoint.new(Vector3.new(), "Walk")  --> accepted, DISCARDED, no error at all
```

Note the last one: two datatypes do not refuse a string in the first place, so
the strict wording cannot simply be applied everywhere.

*** "DISCARDED", NOT "COERCED" -- the distinction is measurable. ***
`PathWaypoint.new(v, "Jump")` answers `Walk`, not `Jump`: the argument is
thrown away and the DEFAULT is kept. A probe that only tries `"Walk"` cannot
tell discard from coercion, because `Walk` is also the default -- which is
exactly how this line came to say "coerced". A number and a boolean are
discarded the same way, and `Axes` behaves identically.

TweenInfo is the opposite and is not uniform either: a bad STRING raises its
sentence, but a NUMBER is coerced BY VALUE, truncating toward zero
(`TweenInfo.new(1, 2.9)` is `Back`, value 2), and only an out-of-range number
is refused. An OMITTED argument takes the default; an EXPLICIT `nil` is
REFUSED. The sentence names the ordinal, so argument 3 says "third argument
expects Enum.EasingDirection input". All measured 2026-08-30 and pinned in
`tests/enum_argument_fidelity_runtime.cmake`.

**A member can exist and still read `nil`.** `FloatCurveKey.new(0, 5).LeftTangent`
is `nil` on a client, but the member is *present* — it can be written, and
writing it makes it read back. That is different from an absent member, which
raises. `Content.none.Uri` is the same shape. A model that only distinguishes
"has a value" from "raises" gets this class wrong.

#### The int32 conversion is shared

`DockWidgetPluginGuiInfo`'s sizes follow exactly the rule documented for
`UDim.Offset` above: truncate toward zero, and answer `-2147483648` for anything
out of range. Measured independently on both, which is good evidence it is one
conversion inside a client rather than two coincidences:

```lua
DockWidgetPluginGuiInfo.new(Enum.InitialDockState.Float, true, true, 1e10, 0, 0, 0)
--> FloatingXSize:-2147483648        NOT 1410065408, which a modular wrap gives
```

The two candidate rules produce visibly different numbers, so this is pinned in
the test suite rather than left to reasoning.

### `InstanceHandle`

A global this host did not have at all until 2026-08-30. An anti-tamper sample
reads it, and with the global absent the call failed as `attempt to index nil
with 'new'` rather than the sentence a client gives -- so its ABSENCE was the
tell, not its presence.

Captured against a real client (probe `IHANDLE1`):

```lua
local h = InstanceHandle.new(part)
typeof(h)                       --> InstanceHandle
tostring(h)                     --> the wrapped instance's NAME
h:Get()                         --> the instance itself (rawequal to it)
h == part                       --> false   -- a handle is not its instance
h == InstanceHandle.new(part)   --> true    -- but two handles on ONE instance
                                --            compare equal, so __eq is by the
                                --            wrapped instance, not by identity
InstanceHandle.new(part, 2)     --> accepted; the extra argument is ignored
```

`h:Get()` still answers after `part:Destroy()`: the handle keeps the instance
alive rather than holding a weak reference.

Member access is refused in both directions, and a **write to a member that
reads fine** is refused the same way rather than as a read-only error:

```lua
h.NoSuchMember   --> NoSuchMember is not a valid member of InstanceHandle
h.Get = 1        --> Get is not a valid member of InstanceHandle
```

The two constructor refusals use **different verbs** -- `requires` when the
argument is absent, `expects` when it is the wrong type. That distinction is the
detail a guess gets wrong.

## The script environment

A script runs in its own environment table, reached with `getfenv()`. Iterating
it lists only what the script owns:

```lua
for key in pairs(getfenv()) do print(key) end
--> _G
--> script
--> shared
```

Everything else the host provides -- `print`, `game`, `workspace`, the standard
libraries, the executor surface -- is reachable through that table but is not
listed by it:

```lua
getfenv().print      --> function
getfenv().game       --> game
```

This is the Roblox shape. An environment that enumerated the whole host would
tell a script far more about where it is running than a real one does, and a
build that walks its own environment looking for the unexpected would find it.

Assignments a script makes are its own, so they are listed:

```lua
getfenv().hi = true
for key in pairs(getfenv()) do print(key) end
--> _G, hi, script, shared
```

### `_G` and `shared`

Both are plain tables for passing values between scripts, and **neither is the
global environment**:

```lua
_G.print        --> nil
shared.print    --> nil
_G == shared    --> false
```

They start empty and iterate as ordinary tables. Luau's base library normally
points `_G` at the globals table, which would make `_G.print` resolve and
iterating `_G` walk the entire host environment; that is replaced here so both
behave the way a Roblox script expects.

Each is created per thread after the sandbox is applied -- creating them earlier
would have `luaL_sandbox` freeze them read-only, and a `_G` that cannot be
written to is useless -- and both are shared across threads, which is the point
of them.

Under `--executor` there are two `_G` tables rather than one: the executor's own,
which is what a script reads as `_G`, and Roblox's, reachable as `getrenv()._G`.
See [`getgenv()` and `getrenv()`](#getgenv-and-getrenv) below. `shared` is not
split.

### `getgenv()` and `getrenv()`

Under `--executor` the default environment is split in two, and between them the
halves hold all of it. `getgenv()` owns everything the executor adds;
`getrenv()` owns everything that was there before it -- the Roblox globals,
classes, and the standard libraries:

```lua
local genv, renv = getgenv(), getrenv()

renv.print == print                  --> true
renv.game, renv.Instance, renv.Enum  --> the real ones
genv.hookfunction == hookfunction    --> true

rawget(renv, "hookfunction")         --> nil   -- no overlap, either direction
rawget(genv, "print")                --> nil
```

Both are ordinary filled tables. `pairs` lists every entry -- nothing is hidden
behind `__index` the way `getfenv()` hides the host -- so a script can walk
either half and see exactly what it holds.

Writing to either half reaches running code, in both directions -- adding a name,
rewriting one that already exists, and deleting one:

```lua
getgenv().myFlag = 42
print(myFlag)             --> 42
getgenv().myFlag = nil
print(myFlag)             --> nil

getgenv().isfolder = function() return "NEW" end
isfolder("x")             --> "NEW"

getrenv().print = function(...) warn("PATCHED:", ...) end
print("hello")            --> PATCHED: hello
getgenv().hookfunction = nil
type(hookfunction)        --> "nil"
```

#### Why that needed fixing, and why the first diagnosis was wrong

Rewriting an existing global used to do nothing, *silently*: the write landed,
`getfenv().print` read back the new function, and every `print(...)` call site
kept invoking the original. This documentation previously blamed the table
structure and called the two halves "mirrors, not the environment itself".

**That diagnosis was wrong, and it was wrong in the way that is easiest to miss:
it explained the symptom.** The tables were never mirrors. `getfenv().print`
already answered the patched value, which should have ruled the mirror theory
out on the evidence that was already in the document.

The real cause is one level down, in the VM. Luau resolves a global like `print`
**once, at load time**, into a constant slot, and `LOP_GETIMPORT` then serves
that constant for the life of the chunk:

```
lvmload.cpp    if (L->gt->safeenv)                        -- resolve imports eagerly
lvmexecute.cpp if (!ttisnil(kv) && cl->env->safeenv)      -- and keep serving them
```

Nothing in Luau clears `safeenv` on an ordinary table write, so a script could
change the environment while every already-compiled call site went on reading a
cached constant. The tell was an ordering artifact: a call site placed *after*
any `getfenv()` call did observe the patch, because Luau's own `luaB_getfenv`
calls `lua_setsafeenv(L, -1, false)` for exactly this reason.

`getgenv()` and `getrenv()` are the same kind of primitive -- they hand a script
a live environment table -- so they now take the same precaution. Clearing the
flag is retroactive: the runtime check fails, `GETIMPORT` falls back to the full
metatable walk, and call sites compiled *before* the call see the patch too.

**The cost is real and worth knowing if you are timing anything.** A script that
touches either half gives up Luau's import and builtin fastcall paths for the
rest of the run. Measured on a deliberately worst-case loop -- three million
iterations of nothing but `math.floor` and a string length, which is close to
pure fastcall:

```
without getgenv()   0.035s  0.036s
after getgenv()     0.173s  0.169s      ~4.8x
```

Ordinary code is nowhere near that ratio, because the fast paths cover a small
part of what a real sample does, and the absolute cost is 0.17s for three
million iterations. But if you are comparing CPU time against wall time to tell
"busy" from "asleep", note the baseline shifts the moment a sample calls
`getgenv()` -- which obfuscated executor scripts do early and routinely.

It is still the right trade. A write that succeeds, reads back correctly, and
does not take effect is the worst failure this host can have, because there is
nothing for a script to detect and nothing for it to report. Correct and slower
beats fast and silently wrong.

`custom-luau-global-patch-runtime` asserts all four behaviours, and its negative
half asserts that *injecting* a new name -- which always worked, and is the
commoner pattern -- was not traded away for the fix.

#### Two `_G` tables

The executor has its own `_G`, listed in `getgenv()`. Roblox's is reachable only
as `getrenv()._G`, and the two never mix:

```lua
_G == getgenv()._G     --> true
_G == getrenv()._G     --> false

_G.mine = "exec"
getrenv()._G.theirs = "roblox"

_G.mine, _G.theirs                       --> exec, nil
getrenv()._G.mine, getrenv()._G.theirs   --> nil, roblox
```

`shared` is not split: there is one table, on the Roblox side, listed in
`getrenv()`. Neither `_G` nor `shared` has a metatable, matching Roblox.

Without `--executor` there is no split because **`getgenv` and `getrenv` do not
exist at all** -- they are part of the executor surface, so a plain run, a
`--roblox local` run and a `--roblox server` run all read `nil` for both names.
They do not fall back to answering with the one global table; calling either is
`attempt to call a nil value`. Use `getfenv(0)` when you need the environment in
a non-executor mode.

### The local player

`Players.LocalPlayer` exists in every mode and answers:

```lua
LocalPlayer.Name                   --> petduplicatordude
LocalPlayer.DisplayName            --> petduplicatordude
LocalPlayer.UserId                 --> 4484524399
LocalPlayer.AccountAge             --> 913
LocalPlayer.CharacterAppearanceId  --> 4484524399
LocalPlayer.Character.Name         --> petduplicatordude
LocalPlayer:GetFullName()          --> Players.petduplicatordude
```

The name and account age used to be `LocalPlayer` and `0`, which were both
**impossible values**: no account is called `LocalPlayer`, and no account is zero
days old. A sample reading either got something it could recognise as a stand-in,
and protectors read both — `Name` for per-user gating, `AccountAge` for the
"new account" heuristics that gate free trials.

`LocaleId` stays **empty**, and that is measured rather than missing: a live
client returns an empty string for it (`studio-harness/PLAYER1.txt`). It looks
wrong beside `LocalizationService.RobloxLocaleId`, which is `en-us` — but those
are different things, and `tests/fixtures/missing_members.luau` pins the empty
value with 27 other captured `Player` defaults.

`AccountAge` is set on the **local** player only, the same way `UserId` is. The
class default for any other `Player` stays `0`, so `Instance.new("Player")` is
unchanged.

The character model is named after the player, as on Roblox, so it tracks the
name rather than repeating a literal. `Players.localPlayer` resolves too, as the
lowercase alias does on a client.

### Locked metatables

The string metatable is locked, as on Roblox:

```lua
getmetatable("")     --> "The metatable is locked"
("x"):rep(3)         --> "xxx"        -- __index is untouched
getrawmetatable("")  --> the real table (executor only)
```

Note that `setmetatable("", {})` reports `invalid argument #1 to 'setmetatable'
(table expected, got string)` rather than a protected-metatable error: Luau
rejects the string argument before it ever consults the metatable, so that
message is unreachable by this path. Roblox behaves the same way, for the same
reason.

Instance metatables carry the same lock.

### RobloxGlobals

The globals documented at
[RobloxGlobals](https://create.roblox.com/docs/reference/engine/globals/RobloxGlobals)
are all present in both `--roblox` and `--executor`:

| | |
|---|---|
| Scheduling | `delay`, `spawn`, `wait`, `tick`, `time`, `elapsedTime` |
| Values | `typeof`, `warn`, `ypcall`, `version`, `printidentity` |
| Singletons | `settings()`, `stats()`, `UserSettings()`, `DebuggerManager()`, `PluginManager()` |
| Properties | `Enum`, `game`, `script`, `shared`, `workspace` |

The **capitalised legacy aliases** are present too, and were missing from the
table above for a long time even though the binary has always had them:

| | |
|---|---|
| Legacy aliases | `Delay`, `Spawn`, `Wait`, `ElapsedTime`, `Version` |

They work exactly as their lowercase counterparts do — `Version()` returns the
same version string, `Spawn(f)` schedules `f`, `ElapsedTime()` returns a number.
Each is a **distinct function object** from its lowercase form here
(`Wait ~= wait`), so a guest that compares the two sees two functions rather
than one aliased name.

Each singleton getter returns the **same object** on every call, as on Roblox:

```lua
settings() == settings()   --> true
settings().ClassName       --> GlobalSettings
stats().ClassName          --> Stats
```

### CFrame and vector maths: float32, the UCRT's float trig, G3D's structures

Measured 2026-10-16 against Studio with discriminating inputs (probes BAT1,
FIT1-FIT3: random frames, deliberately non-orthonormal ones, the gimbal edges,
all six Euler orders, angles where the trig implementations disagree), and
pinned by `tests/client_maths_runtime.cmake`, which holds the captures. A
Luraph v15.1 build runs a battery of exactly these calls, so "close" is not
enough: the host computed most of them in double, and was one or more ULP out on
most outputs, with four functions structurally wrong.

**Two rules hold for everything below.**

1. Every operation rounds to float32 in source order -- `(a*b + c*d) + e*f` --
   never accumulated in double and narrowed once.
2. `sin`, `cos`, `asin`, `acos` are the UCRT's `sinf`/`cosf`/`asinf`/`acosf`,
   **not** the correctly rounded value. They differ on 0.26% of float inputs
   (sin/cos) and on 5 of 51 measured asin/acos inputs. On angles chosen where
   they differ, the client matched the UCRT 24/24 and the correctly rounded
   value 0/24; asin/acos 51/51. The host links the same UCRT and calls it.
   `atan2f` agrees with the correctly rounded value on 100,000 random pairs.

| operation | what a client does | fit |
|---|---|---|
| `fromEulerAngles(x,y,z,order)`, `Angles`, `fromEulerAnglesXYZ/YXZ`, `fromOrientation` | the axis matrices multiplied `(A*B)*C` in the order's letter order, **structural zeros left out of every sum** (the closed form) | 78/78 + 13/13 ×4 |
| `fromEulerAngles` order argument | honoured -- it was ignored, so all six orders built XYZ | |
| `fromAxisAngle` | G3D `Matrix3::fromAxisAngle`, axis normalised by reciprocal multiply | 13/13 |
| `Inverse` | transpose; translation `0 - (Rᵀp)` (negating gives -0 for the identity) | 16/16 |
| `ToObjectSpace(b)` | `Inverse() * b` | 16/16 |
| `VectorToWorldSpace(v)` | `R v` -- not `transformPoint - position` | 16/16 |
| `PointToObjectSpace(v)` | `Rᵀ(v - p)`, nothing added after (a `+0` turned -0 into +0) | 16/16 |
| `ToEulerAngles(order)`, `ToEulerAnglesXYZ/YXZ`, `ToOrientation` | G3D `toEulerAngles*` for each order, float32, `asinf` | 16/16 ×6 |
| `ToAxisAngle` | G3D `toAxisAngle`; the axis unitized with G3D's tolerance, so a symmetric matrix answers `(0,0,0)`, not NaN | 16/16, 51/51 |
| `Orthonormalize` | G3D Gram-Schmidt over the columns, the third reduced by `(d0*q0 + d1*q1)` | 16/16 |
| `AngleBetween` | **in double**: `acos((trace(AᵀB) - 1) * 0.5)` from the float32 components | 29/30 |
| `Lerp` | position `a + (b-a)*t` in float32; rotation a quaternion slerp (was a linear blend of the nine components) | position 16/16; rotation 13/26 |
| `fromRotationBetweenVectors` | a shortest-arc quaternion (Ogre `getRotationTo`) | special cases; general 1-3 ULP |
| `FuzzyEq` (all three types) | per component: equal, or `|a-b| <= eps*(1+|self|)` | 1200/1200 |
| CFrame `FuzzyEq` | positions, and the RELATIVE rotation `AᵀB` against the identity -- a non-orthonormal frame is not fuzzy-equal to itself | 16/18 rotational |
| `FuzzyEq` tolerance | absent: 1e-5; Vector2/CFrame refuse an explicit nil and anything outside [0, 0.1] (`The eps value provided to FuzzyEq should be a small positive value <= 0.1`); Vector3 takes an explicit nil as 0 and any number | |
| Vector3 `Dot` | float32, left to right | 17/17 |
| Vector3 `Angle(b, axis)` | `atan2f(|a×b|, a·b)`; a zero cross answers `0` or the **double** `math.pi`; negative when `(a×b)·axis < 0` (the axis was ignored) | 17/17, 34/34 |
| Vector2 `Dot`, `Cross`, `Angle` | float32 (they returned doubles); `Angle` is `atan2f(cross, dot)`, absolute unless signed | 11/11 |
| Vector2 `Unit`, `/ number` | reciprocal multiply (Vector3 `/ number` divides -- the types differ) | 11/11, 16/16 |
| `UDim2:Lerp` offsets | rounded half away from zero (they were truncated) | 336/336 |

**Not reproduced, and recorded rather than fudged:** `Lerp` between two
rotations (13 of 26 exact, the rest 1-3 ULP: the best of ~600 slerp variants);
`fromRotationBetweenVectors` on general vectors (1-3 ULP in every component of
the quaternion, which looks like a different normalisation inside the client)
and two antiparallel pairs (the sign of a zero); one `AngleBetween` row (one
double ULP).

A Luraph v15.1 build discards most battery results (`GetBoundingRect` included)
and reads the rest; none of the residue above is on the path its key takes
(`tools/recover_rc4_keys.py` reads the same key A with and without these fixes).

### Path2D curve evaluation is float32 grouping-sensitive

Path2D's curve maths agrees with a client only if the float32 operations are
GROUPED the way a client groups them. These are not rounding-tolerance choices --
each pair below is identical in exact arithmetic and differs in float32, and each
was selected by measurement against Studio rather than derived.

> **UPDATED 2026-08-29 — two rows of the table below were WRONG and are now
> read straight out of `RobloxStudioBeta.exe` rather than fitted.** The
> coefficient builder is at RVA `0x51252d1` and the evaluators at `0x512591a`
> (cubic) / `0x51258de` (linear). Path2D is now **bit-exact on every client
> value measured** — 0/300 on V15GT1, 0/532 on RBX_69, 528/528 and 99/99 on two
> further captures.

| quantity | what a client does (from the binary) | what this doc used to say |
|---|---|---|
| cubic `c1` | `3*(p1 - p0)` — subtract, then scale | *(not listed)* — the host had `(-3*p0) + (3*p1)` |
| cubic `c3` | `(3*(p1 - p2) + p3) - p0` | `(p3 - p0) + 3*(p1 - p2)` — **wrong association** |
| cubic `c2` | `3*(p2 + p0) - 6*p1` | `3*(p0 + p2) - 6*p1` — equivalent, no change |
| derivative | `((2*c2 + c3*(3*t)) * t) + c1` — **the 3 multiplies `t`** | `3*(c3*t)`, with `(3*c3)*t` called wrong — **neither is right** |
| straight piece, arc-length | `arc / chord`, one `divss`; the RK4 march is **not** entered | *(not listed)* — the host marched straight pieces too |
| inner control points | resolve position and tangent to pixels SEPARATELY, then add | add in UDim2 space, then resolve once |

**Why the derivative row is worth reading twice.** Two real client corpora
disagreed about it for a long time — one pointed at `3*(c3*t)`, the other at
`(3*c3)*t` — and twenty fitted forms failed to satisfy both. They failed because
*every candidate scaled `c3` or the product*, and the client scales `t`. No
amount of fitting was going to find it; reading the code took minutes. If a
numeric form here ever resists several corpora again, go to the binary.

**The endpoint is the discriminator.** On a path whose last control point x is
exactly 1, a client's `GetPositionOnCurve(1)` returns `1.0000001192092896` -- one
ULP ABOVE the control point. The power basis is not convex, so with per-step
rounding the coefficient sum at t=1 need not return `p3`. Every convex evaluation
(de Casteljau, Bernstein) returns exactly 1 and is therefore excluded, and of four
mathematically identical forms of `c3` only the one above reproduces the
overshoot. Any change here must keep it.

**Do not "fix" the flatness test.** The subdivision criterion
`|a->m| + |m->b| - |a->b| <= tol` reads exactly ZERO on an S-shaped segment,
because the midpoint lies on the chord -- so no subdivision happens at any
tolerance, and `GetLength` returns the bare chord. That is measured to be true of
a client as well: both return exactly 512 on a 512-wide S-curve. Making the
criterion "correct" would make this host DIVERGE on every S-curve.

#### The root test uses a much looser threshold than the deeper ones

The whole-segment (depth 0) flatness test runs at **4.58e-05**, roughly 37x looser
than the **1.2320e-06** used deeper. **The two numbers have very different provenance and should be treated
differently:**

* the ROOT threshold is **measured**, and must not be retuned;
* the DEEP threshold is **fitted**, and has been refitted twice.

Details:

* the root threshold was pinned directly, by walking a near-S curve's root excess
  across the decision boundary and watching `GetLength` step from the bare chord to
  the subdivided length — still 512 at excess `4.577756e-05`, subdivided at
  `4.582398e-05`;
* applying that value at *every* depth is off by 295 ULP on the twenty shapes whose
  lengths are captured, where `1.3e-06` is off by 2.

No single threshold reproduces both. Scaling by chord, chord², √chord and by the
cell's parameter span to any power were all tried and all fail on one side.

**This was a 29-pixel bug, not a last-bit one.** Any curve whose root excess landed
between the two values was subdivided here and returned as the bare chord by a
client — 541.36 against 512 on the measured example, 5.7% of the length. The band
went unprobed for a long time because ordinary curves sit far above it and exact
S-curves sit at zero; reaching it takes a curve deliberately placed between them.

The deeper thresholds cannot be pinned the same way, and that is a property of the
criterion rather than a gap in the captures: the threshold *bounds* the length a
cell loses by stopping, so changing it at depth 1 moves the total by about 2 ULP
whatever it is. The root is visible only because a root pass collapses the entire
curve onto its chord, and on an S-curve that gap is 29 px rather than 2 ULP.

> **SOLVED (2026-08). Everything in this arc-length section below is the
> PRE-SOLUTION investigation and is retained only for history -- its recurring
> framing that "the CLI is exact and a client is wrong" is now FALSE.** The
> arc-length family is classical RK4 on `dt/ds = 1/|C'(t)|`, `h = S/32`, 32 steps,
> entirely single precision -- read from `RobloxStudioBeta.exe` and implemented as
> `marchArcRK4` in `src/RobloxEnvironment.cpp`. The old host was an *exact*
> integrator and therefore DISAGREED with a client; the fix was to reproduce the
> client's low-order RK4 defect, not to integrate more accurately. Three pieces
> complete it, each bit-exact against real client captures: (1) the RK4 march
> itself; (2) `GetLength` summing the per-segment lengths in FLOAT32 (round after
> each add), not double-then-round -- a ULP that also decides the next piece; and
> (3) the `t = 1` behaviour, where a client walks the pieces subtracting each
> piece's reported length in float32 and, when that runs off the end (the
> accumulated length exceeds the exact piece sum), answers the FIRST control
> point. The CLI now matches a client across the whole surface -- POC/TOC/POCa/
> TOCa on smooth and multi-segment curves, cusp overshoot, straights, scale
> stop-short, and the `t = 1` wrap. See the memory
> `path2d-cusp-overshoot-and-getlength-ulp` for the derivation and the falsified
> hypotheses. Read the below as a record of how the surface was characterised
> before the binary gave up the algorithm, not as current truth.
>
> **FULLY CLOSED 2026-08-29, and this paragraph used to end with two exceptions
> that no longer exist.** It said one isolated flatness ULP (`rx = -0.06`) was
> "proven unreachable" and that two sub-0.01px near-cusp shapes remained. Both
> claims are now false:
>
> | corpus | then | now |
> |---|---|---|
> | V15GT1 (26 curves) | 25/300 divergent | **0/300** |
> | RBX_69 (4 shapes) | 172/532 divergent | **0/532** |
> | DERIVSEP1 (16 shapes) | — | **528/528** |
> | POW2FRAME (3 frames) | — | **99/99** |
> | cusp `GetLength` corpus | 11/12 | **12/12** |
>
> Two further reads of the binary did it: the **coefficient builder** at RVA
> `0x51252d1` (see the grouping table above — `c1` and `c3` were both wrong), and
> the **arc-length dispatcher** at `0x5129f50`, which shows that a degenerate
> *straight* piece is answered with `arc / chord` in a single `divss` and never
> enters the RK4 march at all. This host marched straight pieces too; at constant
> speed that converges to the same value mathematically, which is precisely why
> it hid for so long — it showed up only as 4–5 float32 ULP, and only when the
> arc target landed inside the straight piece.
>
> The `rx = -0.06` ULP was *not* unreachable. The sweep that declared it so
> varied the flatness tolerance and the accumulation order but never the
> coefficient grouping, because the grouping was assumed settled. No flatness
> change was needed — so the old refusal to touch that criterion was right, it
> just drew the wrong conclusion about what was reachable.
>
> Pinned by `custom-luau-path2d-straight-piece-runtime`, which was verified to
> fail before it passed.

**Still unresolved** *(pre-solution framing; see the SOLVED banner above)*: the
arc-length family (`GetPositionOnCurveArcLength` and
`GetTangentOnCurveArcLength`). This host computes a genuine arc-length
parameterisation -- verified independently to 0.00034 px -- and a client does
not. The divergence is organised by one geometric feature.

#### What a client's measure is NOT: the eliminations, as bounds

**THE ELIMINATION TABLE — read this before proposing a mechanism.** Eleven families
are out, by five independent kinds of argument. Re-deriving any of these has been
the single largest recurring cost in this work, so they are collected here rather
than left scattered through the sections that produced them.

| family | killed by | the specific evidence |
|---|---|---|
| chord sums | range | a sum of non-negative terms cannot reach the 419/465 cusp peaks |
| quadrature sums | range | same bound; refining a partition only moves a sum *up* |
| cell budgets | range | same bound |
| uniform tables + interp | trend | product swings 1700x and *decreases* as `min\|C'\|` falls — a table gets relatively **better** near a cusp |
| curvature-adaptive tables (incl. the flatness walk) | trend | subdivides *finely* at cusps (`dt=0.000488`) and coarsely in straight regions (`dt=0.125`); 23x too large on the best-conditioned shape, 3.5x too small on the worst |
| crude quadrature cumulative | trend | error is nearly shape-*independent* (1.9e-2..4.6e-2) where a client's varies by 2800x |
| Euler marching | trend + floor | ~100x too large at every step count, product swings 25x |
| Newton (fixed iterations) | convergence | iterations 4..8 give an identical 2.091e-03 — it reaches the exact answer, i.e. reproduces *this host*, not a client |
| non-pixel metrics | fit | scale space `(x/W, y/H)` is 7x **worse** than pixel space |
| **all iterative root-finders** (Newton, secant, regula-falsi) | class | their error is governed by CONVERGENCE RATE, which improves uniformly with iterations — it cannot hold a constant shape-dependent offset. Too much error or too little, never the client's stable 0.5–1.6 product |
| **all non-arc parameterisations** (segment/chord/polygon/centripetal weighted, equal-per-segment) | scale | off by 3–6 orders of magnitude; products 4079 where the client is 0.15. Single-segment shapes collapse them all to uniform-`t` |

**What must still be true**, from the surviving constraints:

1. the error gets **worse** as `|C'|` gets small (the speed-ratio result)
2. resolution must **not** adapt to shape (kills every adaptive scheme at once)
3. the defect is in the **solve**, not the measurement — established twice, from
   the 2.0e-03 residual floor and from crude quadrature giving shape-independent
   error

**The space is now closed from both ends.** Schemes qualitatively different from
arc length are off by 1000x or more; schemes that compute it correctly are exact.
A client sits in a narrow band between them — 1e-06 to 1e-02 — that no standard
numerical method occupies. So the defect lives INSIDE a correct-in-intent
arc-length solve; it is not a cheaper scheme wearing the name, and it is not a
different formulation of what is integrated or solved for.

No known candidate satisfies all three. `repro/RBX_148_realdense.lua` (65 points on
the sample's own curve at `min|C'| = 0.435`) is what would allow *fitting* rather
than rejecting.

**How to test a new candidate cheaply:** score it on the TREND across the six
shapes rather than the fit on one. `luraph-deob/tools/path2d_arc.py` does the
inversion with convergence and round-trip checks built in. A single-curve fit is
how four findings got withdrawn from this thread — an oscillating residual can be
hit by accident, a monotone trend over 350x cannot.


These are recorded because several are **bounds** rather than fit failures, and a
bound does not need re-testing. All are measured against real client captures in
`repro/`, on three shapes whose client behaviour is known:

| shape | client behaviour |
|---|---|
| `A1_1seg_nooff` | exact, 3.5e-06 over 33 sampled `u` |
| `A2_1seg_off` | exact, 9.9e-06 |
| `seg4` (RBX_117) | travels **7.136%** further than the curve is long |

Any candidate must reproduce all three. That kills most closed-form estimates
outright — they are smooth functionals of the control points and will not switch on
and off between these shapes.

**Chord sums are excluded by a bound, not by fitting.** Three independent
subdivision policies all hit the same ceiling on `seg4`:

```
uniform chord polyline, N=2..512      max 2.811%
adaptive flattening, tol 4 .. 1e-05   max ~2.8%
budgeted greedy, N=4..128             max 2.314%
required                                  7.136%
```

The *crudest possible* chord walk — two segments end to end — loses 2.8%, and every
refinement loses less. **No chord-based measure of this curve can lose 7%**, under
any subdivision policy. A client is not summing chords of this curve.

**Also eliminated, each on a specific measurement:**

- **`(2·chord + polygon)/3`**, the classic Bézier length estimate. Lands within
  0.226% on `seg4` — and predicts a 4.07% overshoot on `A1`, where a client is
  exact. A one-number fit across nine candidates; the cross-shape check killed it.
- **A cubic→quadratic approximation.** Not merely wrong but *anti-correlated*:
  −7.24% on `A1` and −8.73% on `A2` where a client is exact, and only −2.66% on
  `seg4` where 7.1% is needed. `seg4` is *more* quadratic-like, not less.
- **Refinement depth.** Made the bisection depth sweepable in the C++ and swept
  4..24 against measured values: flat past depth 14. Algorithmic, not convergence.
- **Stepped or tabulated measures of any size** — see the smoothness result below.

**And what it is not caused by.** The `seg4` deficit peaks at `t ≈ 0.63`, in the
fastest and smoothest part of the curve. The direction reversals are at `t` =
0.037, 0.060, 0.964 and the speed minimum at `t = 0.043` — all at the *ends*. So
"cusps drive it" does not explain *where* the error falls, only which shapes suffer.

#### It is shape-dependent, and offsets triple it

`repro/RBX_roblox_80_arciso.txt` is a controlled 2x2 that was sitting unused: four
shapes varying exactly two things, each sampled at 33 values of `u`, with a real
client's answers. Recovering the parameter behind each client answer and comparing
it to the converged arc-length inverse:

| shape | segments | offsets | max \|trueFrac - u\| |
|---|---|---|---|
| `A1_1seg_nooff` | 1 | no | 3.47e-06 |
| `A2_1seg_off` | 1 | yes | 9.94e-06 |
| `B1_3seg_nooff` | 3 | no | 5.35e-05 |
| `B2_3seg_off` | 3 | yes | 1.87e-04 |

Two things follow.

**Roblox is essentially exact on a clean shape.** On `A1` its map matches the
converged inverse to 3.5e-06 with a flat measure ratio of 1.000003. So "Roblox
approximates the arc coarsely" is false as a blanket statement — it agrees with us
to six figures when the shape is benign, and every model built on a globally coarse
walk is wrong for that reason.

**Pixel offsets roughly triple the divergence** — 2.9x for `A1`→`A2`, 3.5x for
`B1`→`B2`. That pair comparison is clean: within each pair the shapes differ *only*
by adding offsets to the same control points. The segment-count effect looks larger
(~15x) but is not controlled, since `A` and `B` are different curves rather than the
same curve resegmented.

Neither effect is float32 rounding in the quadrature: that is ~1e-07 relative, three
orders too small for the ~1e-02 seen on the sample's own curve. The `arcOver`
integrand is deliberately full-precision (see `bezierDerivativeAt` — *query rounds,
measurement does not*) and switching it to float32 cannot bridge a gap this size.

**One map, not two.** `RBX_80` also records `POCa` and `TOCa` at the same `u`, which
settles a question that turned over three times on inference: recovering the
parameter behind each gives agreement to ~1e-08 at every sampled `u`. A client uses
one arc-length map for both variants, so there is no separate tangent defect to
find.

#### Cusps drive the arc-length divergence

A cubic segment whose two tangents nearly cancel has a parameter where the speed
`|B'(t)|` approaches zero: the curve almost stops and reverses. **A client's
arc-length query breaks down near such a point, and the severity scales with how
close the segment is to an exact cusp.** Measured on a family that varies one
tangent component, holding everything else fixed:

| min speed | client's arc-length error | max off-curve |
| --- | --- | --- |
| 20.0 | 7.4e-04 | 0.003 px |
| 10.0 | 6.5e-03 | 1.4 px |
| 5.0 | 3.2e-02 | 6.6 px |
| 1.0 | 1.3e-01 | 14.3 px |
| 0.2 | 3.4e+00 | 1041 px |
| 0.013 | 8.9e+02 | 290,756 px |

The response is smooth over five orders of magnitude -- there is no threshold. The
sample's own path has a segment at `min|B'|` = 5.35, so it sits on this curve, not
outside it.

A cusp is located exactly, without measurement, by solving `dy/dt = 0` and
`dx/dt = 0` at the same `t`. The parameter comes from the y-components alone, so
it does not move when either tangent's x changes; the x-components then fix which
tangent value cusps. This was used to predict a cusp position in advance and a
client's behaviour moved to it under non-uniform frame scaling, confirming the
criterion. The cusp must be EARLY in the range: a cusp at t = 0.963 produces
nothing.

**What a client's walk is not**, all from inverting captured positions back onto
the exact cubic (the points lie on it to 2e-06 px, so the evaluator is not at
fault -- only the parameter handed to it):

* **Not any table.** The returned parameter is NOT MONOTONE in the requested
  fraction -- it decreases at 66 of 255 steps of a coarse sweep, and the parameter
  reaches 2214 where the sweep is fine enough to resolve it. A cumulative
  table with a binary search is monotone by construction, so no table, adaptive or
  uniform, at any resolution, can produce this.
* Not a converging Newton or secant solve (every start and iteration count tested
  converges to the correct answer), and not a table-derived guess followed by one
  Newton polish.
* Not a quadrature rule (~90 Gauss-Legendre, trapezoid and Simpson variants), not
  a polyline (the implied total falls below the straight chord, which the triangle
  inequality forbids), and not arc length measured in scale space or by
  x/y-projection.

The blow-ups are **simple poles**: `1/t` is linear in the requested fraction on
both sides, with equal and opposite slopes, fitted independently at two of them.
They are not spikes standing in an otherwise-usable map — across a window 0.012
wide around one pole, every one of 393 dense samples is outside `[0,1]`. **Do not
count how much of the range is affected from a coarse sweep**: rows look in-range
only because a coarse grid steps over the windows.

The out-of-range parameters are not alternative roots either: at one sample the
arc length at the returned parameter is 136,533 against a target of 49.

#### The bound: it is not a length measurement at all

Everything above searches for a length measure `M` such that `M(t_client) = u x
GetLength`. **No such measure exists**, and one number settles it rather than any
sweep.

On the shape that blocks the Luraph sample (`RBX_90` at `rightXscale = -0.0625`,
which is segment 4 of the sample's own path standing alone), the client's deficit
of 5.51 px accrues almost entirely in `t = [0.55, 0.80]`. On that window:

```
true arc                        28.11504 px
ONE straight chord across it    28.09294 px   <- the crudest possible polyline
the most any chord walk can lose 0.02211 px
what a client loses              4.45    px   <- 201x that maximum
```

The window is the **straightest** part of the curve — it turns 8.55°, radius of
curvature 65–444 px — while the two stretches that do all the turning (169° and
88°, including the near-cusp) are reproduced *exactly*. That is backwards for
anything approximating arc length: such measures err in proportion to how much a
cell turns.

For the whole segment the same point is starker still: the client's total deficit
(5.51 px) is **twice** what a single straight line across the entire curve loses
against the true arc (2.74 px).

**The screen this gives you** — apply it before testing any candidate:

> Can the candidate make one sub-interval measure *less than that sub-interval's
> own straight chord*? If no, it cannot produce this, and testing it is wasted.

Any measure summed over an ordered partition, whose per-cell value lies between
that cell's chord and its arc, totals within a 0.022 px band on that window
whatever the partition — because refining a partition only moves the sum *up*.
This is why chord sums, quadratures, metrics, cell budgets, subdivision rules and
evaluation precision all fail for **one** reason rather than many.

Also eliminated, by tests that need no model:

* **Not quantised.** 4097 dense samples give 4097 distinct returned points, zero
  consecutive repeats, adjacent steps ~2387 float32 ULP at the median. A coarse
  table or fixed-point parameter would repeat.
* **No cell is skipped.** Omission is the one mechanism that passes the screen —
  dropping cells loses exactly the dropped arc, which *can* fall below a chord —
  and it would show as a jump in `t`. The largest jump is 18x the median where
  4.45 px of omission needs about 300x, and the largest steps all sit at the
  near-cusp where low speed makes them expected.
* **Not float32 cancellation at depth.** Evaluating in float32 makes the total
  *grow*, not shrink (84.26 px at a million cells against a 78.60 target) —
  rounding jitter adds spurious length and never cancels.

What survives is only mechanisms where the returned parameter is not solving
"distance travelled equals `u x` length" at all: a parameterisation cached from a
different curve or a stale rebuild, or an outright bug (off-by-one, wrong stride,
reused buffer). **Neither is findable from outside**, and the black-box analysis
is complete: the map is continuous, monotone, visits the whole curve in order,
returns points on the cubic to half a float32 ULP, and accumulates something that
is not a length.

### ~~The CLI is EXACT here and Roblox is not~~ -- SUPERSEDED (see the SOLVED banner above; the CLI now reproduces the client's RK4 arc-length exactly)

The direction of this error was wrong in these notes for a long time, so it is
worth stating plainly. `repro/_e126_cli.txt` against `repro/_e126_rbx.txt` is a
complete side-by-side on the shape that actually blocks the sample -- 104x267,
three control points, recovered in RBX_126:

| query | client | CLI |
|---|---|---|
| `GetLength` | 109.99821472167969 | 109.99822235107422 |
| `GetPositionOnCurve` x4 | \-- bit-identical -- | |
| `GetTangentOnCurve` x3 | \-- bit-identical -- | |
| `GetPositionOnCurveArcLength` x2 | differ | |
| `GetTangentOnCurveArcLength` x2 | differ | |

Every plain-`t` query is already bit-exact. The entire remaining defect is the
`u -> t` map. Inverting all four arc-length answers back to a curve parameter
(residuals 1e-7 .. 6e-4 px, so both land ON the curve, at different parameters):

| query | u | CLI `arc/L` | client `arc/L` |
|---|---|---|---|
| POCa | 0.2000000 | 0.200000 | 0.199588 |
| POCa | 0.2500000 | 0.250000 | 0.251006 |
| TOCa | 0.3333333 | 0.333330 | 0.334624 |
| TOCa | 0.5000000 | 0.499995 | **0.510490** |

**The CLI returns `arc/L = u` to six digits.** It is a correct arc-length
parameterisation; a client is off by up to 1.05%. This cannot be fixed by making
the emulator more accurate -- it is already more accurate than the thing it
emulates. It has to reproduce Roblox's error.

All four queries land in **segment 1**, the degree-reduced one. In parameter terms:

| u | `t` exact | `t` client | diff |
|---|---|---|---|
| 0.2000000 | 0.6006100 | 0.6000714 | +0.00054 |
| 0.2500000 | 0.6622415 | 0.6634123 | -0.00117 |
| 0.3333333 | 0.7522131 | 0.7535100 | -0.00130 |
| 0.5000000 | 0.9025740 | 0.9111100 | -0.00854 |

**Eliminated against those four numbers** -- do not re-derive these:

* **Uniform-cell tables with linear interpolation.** Chord, midpoint and trapezoid
  accumulation, every N per segment from 2 to 128. The u=0.5 error survives all of
  them; the best max-error is 0.0086 against 0.0085 unfitted, i.e. no improvement.
* **The degree-reduction split** -- evaluation using the quadratic (CP2's left
  tangent is zero) while the length walk uses the degenerate cubic `(P0,P1,P2,P2)`.
  Off by 0.21 in `t`, and its total length is 109.6448 against a measured 109.9982.
  Both paths use the quadratic.

**`GetLength` is the true arc length.** RBX_146 reports `chord/len = 0.99999` on all
ten bracket shapes, and `riemann/len = 0.9973`. The defect is entirely in the
inversion and never in the measurement -- which also re-confirms, from a third
direction, that no bounded sum is what is being accumulated.

**The dense residual is SMOOTH, and it is exact where the curve is most curved.**
Inverting the low-`u` window of RBX_141's 257-point profile for `rightX = -0.0625`
(89 points, inversion residuals 7e-6 px), the residual `(arc/L - u)` x 1e4 runs:

| u | residual x1e4 |
|---|---|
| 0.004 .. 0.023 | +-0.001 -- **exact to 1e-7** |
| 0.035 .. 0.080 | +-0.5 |
| 0.090 .. 0.150 | +-3 |
| 0.160 .. 0.190 | +-9 |
| 0.227 | **+27.4** (largest single excursion) |
| 0.250 .. 0.300 | +11 decaying to +0.5 |
| 0.305 .. 0.344 | -1 .. -12 (sign reverses) |

Two consequences. First, the first six samples are exact to *seven decimals* --
that is the region nearest the cusp (`t < 0.114`), where curvature is highest. The
map degrades as the curve **straightens**, which is backwards from ordinary
quadrature error and is probably the strongest single clue available. Second, the
residual has no kinks, independently reproducing the 1/2000 probe already recorded
above: there is no piecewise-linear structure, so **the table family is dead from
two directions** and should not be revisited.

**Fixed-iteration Newton is also out.** `t <- t - (arc(t) - u*L)/|C'(t)|` from
`t0 = u` was the best remaining candidate, because its step divides by `|C'(t)|`
and so blows up at a cusp exactly as measured. It fails because it *converges*:
iterations 4, 5, 6, 7 and 8 give an identical max error of 2.091e-3 against a
client, i.e. it has reached the exact answer -- which is what this CLI already
returns. Truncating to 3 is worse (1.374e-2). Converged Newton reproduces the CLI,
not a client, so no iteration count in this family fits.

**There is a hard floor at 2.09e-3 in `t`, and the defect is in the SOLVE, not the
MEASURE.** Scoring every candidate the same way -- max `|t_model - t_client|` over
the 89 dense points, where **the CLI's own error against a client is 2.091e-3**:

| family | best | note |
|---|---|---|
| sampled cumulative + linear interp, 4 rules, N=3..256 | 1.995e-3 | a 5% improvement on doing nothing; reached by N as low as 42 |
| PIXEL-space arc, exact integration | 2.0914e-3 | **best metric** |
| half-scale isotropic `(x/W, y/W)` | 2.0914e-3 | identical, as it must be |
| aspect-weighted `(1, H/W)` | 9.4463e-3 | |
| SCALE space `(x/W, y/H)` | 1.4694e-2 | 7x worse than pixel |
| SCALE space, x only | 3.5509e-2 | |

Pixel space wins by 7x, so a client **is** measuring pixel-space arc length and the
anisotropy idea is dead. More importantly, the residual is **not reducible by
measuring the arc better** -- better quadrature, finer tables and every metric all
sit at or above the same floor.

A client's answers are on the curve to 7e-6 px, so it evaluates at its own `t`
correctly; that `t` is simply wrong by up to 2.1e-3 in a way no arc-length
computation reproduces. Together with the residual being smooth, sign-changing,
growing with speed (correlation +0.54, against -0.12 for curvature) and exact to
1e-7 at the lowest `u`, **the defect is in the solve, not the measure** -- and
every family eliminated so far has been a way of measuring.

One coincidence chased and rejected, recorded so it is not chased again: the max
deficit is 0.2307 px on 84.11 = 0.274%, and RBX_146's `riemann/len = 0.99734` is a
0.266% deficit -- matching to better than 3%. No Riemann variant gets below the
floor. One matching number is not a rule.

See **the elimination table** near the top of this section for the running total;
the mechanism *class* is settled, the *rule* is not.

**What is missing to fit the rule:** a dense profile on THIS curve.
`repro/RBX_148_realdense.lua` is written and ready -- u = k/64 with POCa, TOCa and
POC at each u. Four points cannot separate a smooth systematic error from a
piecewise one; sixty-five can, because piecewise-linear interpolation is exact at
its own breakpoints, so the breakpoints show up as zeros of the residual and their
spacing names the cell layout.

#### It is the SPEED RATIO, not segments and not offsets

`RBX_80_arciso.lua`'s header records the older hypothesis, from the fu158/fu146
era: *"the large arc-length error needs SEGMENTS, or OFFSETS, or both."* That
capture is a clean 2x2 -- 1 vs 3 segments, with vs without offsets, everything
else held constant. Inverting all four of its shapes and adding the two already
known, sorted by speed ratio `max|C'| / min|C'|`:

| ratio | segs | offsets | max `\|arc/L - u\|` |
|---|---|---|---|
| 2.1 | 1 | no | 3.70e-06 |
| 2.7 | 1 | yes | 1.12e-05 |
| 5.4 | 3 | no | 5.37e-05 |
| 12.9 | 3 | yes | 1.86e-04 |
| **24.1** | **1** | yes | **2.09e-03** (seg4, RBX_141) |
| **346.2** | **2** | yes | **1.05e-02** (the sample's own curve) |

**The hypothesis is refuted, and the killing row is seg4:** one segment, error
2.09e-03, an order of magnitude worse than B2's *three* segments at 1.86e-04.
Segment count does not drive it. Neither do offsets -- A1 and A2 differ only by
offsets and sit at 3.7e-06 and 1.1e-05 -- both far below every
badly-conditioned shape.

What orders every shape is the **speed ratio**, monotonically, across a 165x span.
That is what the mechanism predicts: a map dividing by `|C'(t)|` degrades as
`|C'|` approaches zero, and the ratio measures how close the curve comes to a cusp.

Three consequences:

* **It unifies the observations.** The 419 and 465 cusp blow-ups, seg4's 7%
  overshoot, the sample's 1.05e-02, and RBX_80's "only the last few digits" are
  one phenomenon at six points along one axis -- not a segment effect plus a
  separate cusp effect.
* **It explains why RBX_80 appeared to exonerate the map.** Its four shapes top
  out at ratio 12.9, which is not badly enough conditioned to show anything. The
  2x2 was well designed for the question it asked; it varied the wrong parameter.
* **A probe must vary the SPEED RATIO to be informative.** A capture below ratio
  ~15 will look clean regardless of segments or offsets and will teach nothing.
#### THE MECHANISM: the map divides by `|C'(t)|`

This supersedes the "black-box analysis is complete" conclusion below. A client
sweep across the cusp (`RBX_142`) identifies the mechanism class.

Sweeping `rightX` through the cusp at `-0.0483184`, where the derivative vanishes,
and recording the largest `POCa` magnitude a client returns — on a curve whose own
coordinates never leave `[0, 0.52]`:

| `rightX` | peak \|POCa\| |
|---|---|
| -0.0625 | 0.5110 |
| -0.0492 | 0.6175 (negatives appear) |
| -0.0487 | 6.0020 |
| **-0.0483184** | **419.20** (range -343.52 … +419.20) |
| -0.0480 | 24.728 |
| -0.0468 | 0.5111 |

0.51 → 419 → 0.51 across a swing of 0.0015 in one control-point coordinate, peaking
exactly on the cusp. **That is a pole in the shape parameter, centred where the
speed goes to zero.**

A quantity that vanishes at a cusp and appears in a *denominator* is `|C'(t)|`.
Nothing else about that shape is singular — the curve, its control points and its
length (83.54 px) are all unremarkable and in line with its neighbours. So the
arc-length map **divides by the speed**, and returning 419 for a curve bounded by
0.52 is that division blowing up.

**This retires every bounded model at once, and explains why they all failed for one
reason.** Chord sums, quadratures, tables, cell budgets, subdivision rules and
budgeted flatteners never divide by anything: they are sums of non-negative terms.
A bounded scheme *cannot* produce 419, at any resolution. That is a stronger
statement than the fit-quality eliminations — it rules out the class by range.

What divides by speed is a Newton or Euler iteration on arc length:

```
Euler    t <- t + ds / |C'(t)|
Newton   t <- t - (arc(t) - target) / |C'(t)|
```

Both blow up as `|C'(t)| -> 0`, both extrapolate past `t = 1` when a step overshoots
(measured: the client's `POCa(1)` is `C(1.121768)` to 1e-05 px), and both are
accurate on benign shapes and wrong on cuspy ones. That is the entire observed
behaviour list, and it also answers `RBX_109`'s open question — the *denominator* of
whatever divides by zero is `|C'(t)|`.

**Still open: which iteration.** Scored against sixteen client parameters recovered
for the blocker shape, Euler-type marching beats the exact inverse on the on-curve
interior (3.6e-02 against 6.7e-02) — supporting the family — but the error
oscillates with step count, so no specific step count is pinned. The search is now
over a known family with few free parameters rather than over "what could it be".

**Do not** re-run the bounded families. They are excluded by range, not by fit.

#### Two regimes, not one

The **poles** (dense, order-1 singularities, parameters running to hundreds) and
the **blocker** (a smooth 6 px sag) are different phenomena on different shapes,
and results from one do not transfer:

| | pole shape | blocker shape (segment 4) |
| --- | --- | --- |
| cusp proximity | at the cusp, `rightX = -0.0483` | on its shoulder, `-0.0625` |
| map | reverses at a quarter of all steps | monotone, 1 decrease in 4096 |
| behaviour | dense poles, `t` to 571 | smooth sag, `t` to 1.1218 |
| where it errs | at the cusp | *through* the cusp exactly, errs after |

#### The arc-length map IS the anti-tamper check

This is why the remaining Path2D defect matters far more than a cosmetic
mismatch, and it was measured, not inferred.

The Luraph sample packs thirty-three float32s with `string.pack` (a mix of `"<f"`
and `">f"`, each call keeping its own endianness) and uses the concatenation as the
**key of an RC4 instance** that decrypts its next stage. Twenty-five of them are
the results of twelve Path2D queries plus `GetLength`; the other eight are RNG
draws, detailed below. One wrong bit anywhere in those
thirty-three values yields a different key, a different S-box, and a stage
that never decrypts. The sample then fails in a way that looks nothing like a
Path2D problem.

So the "anti-tamper" mechanism is not a check the host can answer around: it is a
digest **of the host's own answers**. Getting the geometry bit-exact is the only
way through it.

The key schedule is recoverable without any new instrumentation. In an `--envdump`
the `bit32.band(_, 255)` results interleave `(i, j)` with the even slots running
exactly `0..255`, which is the RC4 KSA in the clear, so

```
key[i] = (j_new - j_prev - S[i]) & 255
```

with `S` simulated forward from the identity permutation. `tests/fixtures/
path2d_sample_curve.luau` pins the sample's actual curve -- three control points,
a 104 x 267 parent frame -- and reproduces all thirty-three packed values.

**Only twenty-five of the thirty-three are geometry.** The other eight are RNG:
five `Random.new(1848853924):NextNumber()` draws and two `NextInteger` results,
occupying the tail of the block at +232, +236, +240, +244, +248 and +252. So a
divergence past byte 195 points at the RNG, not at the curve -- and the host's
PCG32, while Luau's verbatim, was only ever confirmed against a client for
`NextInteger`. `NextNumber` combines two 32-bit draws and scales by 2^-64, and
five of the eight values run through that unverified path.

**What is confirmed and what is not.** A client's copy of the key block was
compared byte for byte. Bytes 0..156 are identical, which covers `GetLength` and
every plain-`t` query: the curve evaluation itself is bit-exact against a real
client. The first differing byte is 157, and it lands inside the pack of
`GetPositionOnCurveArcLength(0.2).X.Scale`:

```
this host  0.42747879028320312
a client   0.42766731977462769   <- MEASURED (repro/_e126_rbx.txt)
```

**This value was previously carried here as a derivation, and the derivation was
wrong in its last digits.** It read 0.42766952514648438, reconstructed from key
byte 157 on the assumption that byte 158 matched. `repro/_e126_rbx.txt` is a client
capture of this exact curve and gives 0.42766731977462769. The *order* of the error
was right; the value was not. The lesson is narrow and worth keeping: do not
reconstruct floats from key bytes when a capture can be asked for.

All four divergent queries are now measured on both sides:

| query | this host | a client |
|---|---|---|
| `POCa(0.2).X` | 0.42747879028320312 | 0.42766731977462769 |
| `POCa(0.2).Y` | 0.065753482282161713 | 0.065600760281085968 |
| `POCa(0.25).X` | 0.4045296311378479 | 0.40406739711761475 |
| `POCa(0.25).Y` | 0.08431176096200943 | 0.084684990346431732 |
| `TOCa(0.5).X` | -58.790439605712891 | -59.42242431640625 |
| `TOCa(0.5).Y` | 120.93474578857422 | 122.21151733398438 |
| `TOCa(1/3).X` | -47.663738250732422 | -47.759552001953125 |
| `TOCa(1/3).Y` | 98.455802917480469 | 98.649360656738281 |

Since the total length agrees, the defect is confined to the map from arc-length
fraction to curve parameter. **But the direction is the opposite of what the byte
analysis suggested** -- see the section above: inverting these four answers back to
a curve parameter shows this host returns `arc/L = u` to six digits while a client
is off by up to 1.05%. The earlier reading here, that "a client accumulates about
4.2e-04 relative *more* arc over the first third", describes a client's deviation
from the correct answer, not this host's deviation from a client's.

**Do not fit this from one number.** Eliminated so far, all measured on the real
curve: reported-vs-true length scaling; a panel table with linear interpolation
inside the panel at 8/16/32/64/128; and a fixed-size chord table with a linear
inverse for every `N` from 2 to 512. Scanning `N` against the single known client
value produces apparent hits at `N` = 31, 38, 42 and 43 -- four of them, purely
from the error oscillating through zero, and none is the mechanism. A previous
partial fit here had to be reverted for exactly this reason.

#### Proving it by intervention, not by matching

The claim "these key bytes are the Path2D results" was disputed once and retracted
by a collaborator on the grounds that no code path could be found carrying the
packed bytes into the schedule. That search cannot succeed even when the claim is
true: the bytes are never contiguous. Each four-byte group comes from its own
`string.pack` call, and in an `--envdump` those calls are tens of thousands of calls
apart. **A search that is structurally incapable of returning a positive looks
exactly like a search that failed.**

What settles it is intervention. Two runs, identical except that
`--path2d-substitute` feeds one different value back, then invert both schedules
and diff:

| substituted | predicted change | observed |
|---|---|---|
| `POCarc(0.20).X` | byte 157 only | byte 157 only, 222 → 247 |
| `TOCarc(0.5).X = -58.5` | bytes 172,173,174,179,180,181 | exactly those six |

The second is the stronger one. That value is stored **twice**, big-endian at +171
and little-endian at +179, so a single scalar substitution moves six bytes in two
separated groups in opposite byte orders — including which three of the four bytes
move in each group. Both predictions were written before the runs.

Changing a query result changes a schedule byte. Correlation does not do that, and
neither does coincidence on six pre-named indices out of 256.

The lesson generalises past this sample: **when a data-flow claim is disputed,
perturb the input and predict the output before looking.** Matching values against
a table is evidence; moving one and watching the predicted byte follow is proof.

#### Working around it

`--path2d-substitute <map>` feeds recorded client values back for named Path2D
queries — see the flag's help. It exists because the Luraph v15 runtime checks
that `Instance.new` is the original C function via `debug.info`, so a Lua wrapper
cannot instrument these samples at all; substituting a query result has to happen
in the host. It answers "is the arc-length map the *only* remaining blocker" without
needing the mechanism first.

**It does, and the answer is yes.** With a map of a client's twelve query answers,
a Luraph v15 sample runs to completion on this host and prints the same final line
as Studio:

```
custom-luau --executor --run-seconds 45 --path2d-substitute repro/_p2dsub7.txt sample.lua
...
[INFO] Scheduler finished. PI ~ 3.141590
```

Without the map the same sample dies at its own line 3 with `buffer access out of
bounds`. Reproduced independently by two operators. That is behavioural proof, not
inference: **nothing in the VM, the layer cipher, the RC4, the environment or the
error surface is blocking a v15 sample** — only the arc-length reparameterisation.

**Sharpened by a controlled pair: FOUR values are necessary and sufficient.** The
run above uses a twelve-entry map, which shows the arc-length family is *enough*
but not that it is *all*. Splitting the map settles it, both on
`samples/150/advanced-obfuscated-roblox.lua` under
`--roblox local game.ReplicatedFirst`:

| map | entries | result |
|---|---|---|
| arc-length only | 4 of 4 used | `Scheduler finished. PI ~= 3.141590` — **completes** |
| plain-`t` only | 8 of 8 used | `buffer access out of bounds` at `readu8` — **fails** |

So the eight plain-`t` substitutions are unnecessary — this host already answers
them bit-exactly — and the four arc-length ones are the entire blocker:

```
GetPositionOnCurveArcLength 0.20000000298023223876953125
GetPositionOnCurveArcLength 0.25
GetTangentOnCurveArcLength  0.3333333432674407958984375
GetTangentOnCurveArcLength  0.5
```

The plain-`t`-only failure reproduces the same `buffer access out of bounds` that
the no-map run gives, which is the control: removing only the arc-length answers
puts the sample back exactly where it started.

**A map's arguments must be the exact double, and four of `_p2dsub7.txt`'s are
not.** It reports `8 of 12 entries were used` because these silently never match:

| map has | guest asks |
|---|---|
| 0.28571429848670998 | 0.28571429848670959 |
| 0.46666666865348999 | 0.46666666865348816 |
| 0.66666668653488004 | 0.66666668653488159 |
| 0.80000001192092995 | 0.80000001192092896 |

`repro/_p2dsub8.txt` is the corrected copy and reaches 12 of 12. It changes
nothing behaviourally — all four are plain-`t`, which the previous paragraph shows
are not needed at all — but it clears the false `NEVER ASKED FOR` noise so a real
miss is visible instead of buried.
Two practical notes:

- The substitution argument must be the **exact double** the guest passes. Writing
  `0.20000000298023` where the guest sends `float32(0.2)` = `0.20000000298023224`
  matches nothing at all. The loader now names the value to use:

  ```
  [path2d-substitute]   NEVER ASKED FOR: GetPositionOnCurveArcLength 0.20000000298022999
  [path2d-substitute]     the guest asked for 0.20000000298023224 -- use that exact value
  ```

  It records the keys the guest asked for and did not get, then pairs them with
  unused entries on the same method, so a silent no-op reports its own fix.
  `custom-luau-path2d-substitute-runtime` asserts the hint, not just the
  `NEVER ASKED FOR` line — naming an unused entry is not enough to repair it.
- Bound the run. A sample that finishes while leaving the scheduler busy will
  otherwise keep the process alive — `--run-seconds` handles it (and only started
  handling it once the deadline was checked from the drain loop as well as the VM
  interrupt).

Do **not** "fix" the flatness deficit while chasing this. This host's `GetLength`
is short of the true arc by 0.00011-0.00024 px, and a client is short by exactly
the same amount -- roughly 20 float32 ULP short on every shape measured. The
deficit is shared, and correcting it toward the true arc would break agreement.

On top of that shared deficit this host was a further **one ULP low** on 12 of 20
measured shapes and on the sample's own 5-segment path. **The multi-segment paths
are now exact** and the sweep is at 13 of 20 — see the tolerance refit below,
which is what closed them. The remaining sweep rows are within one ULP either way.

It is not an accumulation artifact: float32 evaluation inside the subdivision,
float32 chords, float32 accumulation, per-segment narrowing and four accumulation
orders all give the identical answer. Nor is it the float32-throughout
`Vector2.Magnitude` — that model scores *worse* (8/20 against 10/20), so the walk
and the datatype are separate code paths.

**The deep tolerance was refitted to `1.2320e-06`, and how it had been fitted is
the part worth remembering.** Every one of the twenty sweep shapes is the same
cubic with one control point moved — *one correlated family, not twenty
independent facts* — and **no multi-segment path was in the fit at all.**

The sample's own path is five segments; its closed form is six and is independent
of it. Both are exact only on `[1.2200e-06, 1.2420e-06]`, and the previous
constant `1.3e-06` and the count-optimal `1.2585e-06` both sit **outside** that
window. The shipped value is the middle of it, so a multi-segment shape nobody has
measured is least likely to fall out.

It costs one sweep shape against the count-optimal value and its mean ULP offset
is `+0.350` rather than `0.000`. That trade is deliberate: **a single sweep row is
the most correlated evidence available and the two multi-segment paths are the
least.** Counting every measured length the two choices are level, 15 exact of 24.

The general lesson, and it is the same one the 8-bit colour defaults teach:
**a green score over a corpus that is really one shape repeated is not evidence.**
Both multi-segment lengths are now pinned as exact regression values, because
their absence is what hid this.

`GetLength` is a value the Luraph sample harvests and packs, so one ULP changes
the bytes — it is now exact on both multi-segment shapes.
At an exact cusp the deficit grows to 0.018 px using *fewer* subdivision cells,
because a folded cell passes the flatness test spuriously; that degeneracy is very
likely shared too and is not this host's bug to fix.

The endpoint rule is separately unsettled: a client returns the START at t=1 on
one path and the END on another, and no single rule reproduces both. Two rules
have been tried and each fixed one shape while breaking the other, so nothing is
asserted here -- see the note in `tests/fixtures/path2d_curve.luau`.

### EnumItems are interned

Every route to an enum item returns the **same object**, as on Roblox:

```lua
local z = Enum.Axis.Z
rawequal(z, Enum.Axis:GetEnumItems()[3])  --> true
rawequal(z, Enum.Axis:FromValue(2))       --> true
rawequal(z, Enum.Axis:FromName("Z"))      --> true

local t = {}
t[Enum.Axis.Z] = "hit"
t[Enum.Axis:FromValue(2)]                 --> "hit"
```

This is load-bearing rather than cosmetic. A table keyed by an EnumItem is
looked up by **raw identity**, not `__eq`, so minting a fresh object per
accessor made such a lookup miss while `==`, `tostring` and `typeof` all still
agreed. No value-level comparison can see that difference; only `rawequal` or a
table round trip can. It was the root cause of a whole-program divergence
against Studio.

The **array** `GetEnumItems()` returns is freshly built per call and is
deliberately *not* interned -- that matches Roblox too. It is the items inside
that are shared. Interned items are immutable: `Name`, `Value`, `EnumType` and
new fields all refuse assignment, so one script cannot corrupt the object a
later reader sees.

Note this does **not** extend to constructed values, and the two kinds behave
differently:

| Constructed twice with equal arguments | `rawequal` | Why |
|---|---|---|
| `CFrame`, `Color3`, `BrickColor`, `Vector2`, `UDim2` | `false` | boxed userdata -- distinct objects, as on Roblox |
| `Vector3` | `true` | the **native Luau vector**, a value type, so identity is by value -- also true on Roblox, where `Vector3` is likewise native |

`==` is `true` for every row. Interning the boxed types would introduce a
divergence rather than remove one; `Vector3` needs no interning because it was
never a reference to begin with.

`ypcall` is bound to the same function object as `pcall`, not a wrapper, so
`ypcall == pcall` is true and it cannot alter error positions.

`printidentity(prefix)` prints `prefix .. " " .. identity`, defaulting to
`"Current identity is"`. The identity is 2, matching a normal script.

Two deliberate exceptions:

- **`plugin` is nil.** It is documented as a global, but Roblox binds it only
  inside a plugin; a Script or LocalScript sees `nil`. Defining it would be the
  divergence.
- **`version()` returns a fixed string**, shaped like a real client version but
  not tied to anything. A build that compares it against a threshold will branch
  on that constant.

### `loadstring`

Defined in every mode, as on Roblox -- where `loadstring` always exists and
simply refuses to run on a client. It compiles **source only**; bytecode is not
accepted in any mode, which is also what Roblox does.

| mode | `script.ClassName` | `loadstring` |
|---|---|---|
| `--roblox <parent>` | `Script` | works |
| `--roblox server <parent>` | `Script` | works |
| `--roblox local <parent>` | `LocalScript` | raises `loadstring() is not available` |
| `--executor` | `LocalScript` | unrestricted |

```lua
-- under --roblox local
loadstring("return 1")   --> script.lua:2: loadstring() is not available

-- any mode: a binary chunk is compiled as source and fails there
loadstring("LuaP")
--> nil, [string "LuaP"]:1: Incomplete statement: expected assignment or a function call
```

The part that is **this host's** behaviour is that a binary chunk is never
recognised as bytecode: it goes to the compiler as source text and fails to
parse, returning `nil` plus a message prefixed `[string "LuaP"]:1:`. The
wording after that prefix is the **Luau parser's** and moves with the Luau
version -- the line above was captured from an older one and read `Expected
identifier when parsing expression`. Match the prefix, not the sentence.

The chunk name defaults to the source, which Luau renders as `[string "..."]`,
matching Roblox. Passing a second argument overrides it.

Source is handled byte-for-byte: UTF-8 literals and identifiers compile and
render correctly in chunk names and error text, and embedded NULs do not
truncate the source, because the whole buffer is compiled by length.

## Model loading

`--datamodel <file> <parent>` is repeatable. Every model is parsed before the script is created and its roots are attached beneath the resolved parent.

Supported inputs:

- Binary `.rbxm` chunks with INST, PROP, PRNT, and SSTR handling.
- XML `.rbxmx` item/property trees.
- Raw LZ4-compressed binary chunks.
- Zstandard-compressed chunks when a compatible Zstandard runtime DLL/shared library is available.
- Common scalar, string, vector, color, dimension, frame, range, rectangle, enum/token, and instance-reference properties.

Parsing is bounded by configurable file, chunk, string, and instance limits. Unknown property types are skipped or preserved with warnings where possible.

## Compatibility boundary

The implementation aims to run and inspect many ordinary Roblox-style scripts in a deterministic local sandbox. It cannot promise every Roblox class, property, function, security identity, scheduler edge case, or engine side effect. Code should check for the specific APIs it needs, and model-loader warnings should be reviewed when fidelity matters.
