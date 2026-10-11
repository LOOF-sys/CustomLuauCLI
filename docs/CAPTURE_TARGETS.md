# Capture targets: what is still absent, and why

Regenerate with:

    python tools/gen_reverse_audit.py --offline tools/API-Dump.cached.json
    custom-luau --roblox server ServerScriptService tests/fixtures/reverse_audit.luau

## The property gap is closed

    Function   1372
    Event      84
    Property   119     <- 29 until the audit filter was widened, see below

It was **1,508 properties** when this file was first written. Five probe
rounds against a live client (CAPT1-CAPT5) closed all but 29, and every
value seeded was measured -- none derived from a member name. The ones that
would have been wrong if guessed looked entirely ordinary:

    HumanoidDescription.BodyTypeScale   0.30000001192092896, a float32 0.3
    HumanoidDescription.HeadColor       black, not a skin tone
    BodyColors.TorsoColor               Dark green, with Cool yellow arms
    Sky.SkyboxUpContent                 a real rbxasset:// path, not empty
    LinearVelocity.MaxAxesForce         1000 per axis, not inf

`custom-luau-captured-values-runtime` asserts 1,479 of them by type and
exact tostring -- the reverse audit only proves a member is PRESENT and
never looks at its value.

### The filter was excluding 69 readable properties

Both generators asked whether a member was reachable with

    Read == "None" AND Write == "None"

so a property a script can READ but not write was treated as unreachable and
never checked. That excluded **69 properties across 30 classes** --
`Player.User` ({Read: None, Write: RobloxSecurity}), `AudioPlayer.IsPlaying`,
`AudioRecorder.IsRecording`, `BaseWrap.CageMeshId` and the rest.

It was not academic. A live client returns a value for `Player.User`
(`source/repos/studio-harness/PLAYER1.txt`) and this host RAISES on it -- a
divergence neither audit reported, because neither was looking. It surfaced only
by diffing that capture against the host by hand.

The filter now gates on **read** security alone; write protection does not make a
property unreadable, and reading is the direction that matters for fidelity.
Widening it moved the surface probe from 1,396 to 1,486 absent and the reverse
audit from 1,485 to 1,575, with `leaked`, `claimed`, `unmet`, `enumWrong` and
`enumExtra` all still zero. The 90 are newly VISIBLE, not newly broken.

### The probe also skipped 35 creatable classes, and 4 services

`gen_surface_probe` skipped every class tagged `Deprecated`, while
`gen_reverse_audit` states plainly that "Deprecated deliberately NOT excluded".
The two tools disagreed about whether 35 still-creatable classes counted --
`BodyVelocity`, `BodyGyro`, `BodyPosition`, `Hat`, `RocketPropulsion` among
them, which is precisely what older exploit samples use. Their FORWARD gap had
never been measured, and it is not empty:

    BodyPosition      Event     ReachedTarget
    BodyPosition      Function  GetLastForce / lastForce
    BodyVelocity      Function  GetLastForce / lastForce
    RocketPropulsion  Event     ReachedTarget, Function Abort / fire

The four Deprecated *services* (`Hopper`, `JointsService`, `OpenCloudService`,
`PointsService`) were skipped by the member walk for the same reason and are now
included. `Hopper` resolves to nil -- measured, DEPSVC2 -- and the walk's
`if ok and obj` guard skips it without inventing gaps.

Together with the security fix the probe went from **318 classes / 44,398
members** to **353 / 47,327**.

### What the widened property gap is made of

The gap is **119 properties across 42 classes**, up from 29 -- and the split
matters, because it is no longer mostly blocked:

| | properties | classes |
|---|---|---|
| on CREATABLE classes -- capturable once the bridge is up | **100** | 29 |
| on NotCreatable/Service classes -- blocked by construction | 19 | 13 |

The original 29 were almost entirely the second kind, which is why this file said
the gap was closed. The newly visible ones are mostly the first: `MeshPart` (9),
`WrapLayer` (9), and six each on `UnionOperation`, `PartOperation`,
`NegateOperation` and `IntersectOperation` -- all classes Studio can instantiate,
so one probe round can read their defaults off a live client the same way
CAPT1-CAPT5 did.

### The event gap is closed

Events went from 85 absent to **zero**. They needed no captured values -- an
event is a signal, and its existence is settled by the dump -- so unlike
properties they could be closed offline. Two of them (`Path2D.ControlPointChanged`
and `DataModel.AllowedGearTypeChanged`) had been silently fused into one string by
a missing comma in the signal set, which is why they resisted the first fix.

Separately, `game.Loaded` was a boolean PROPERTY shadowing the signal
`kSignalOwners` already scoped, so `game.Loaded:Wait()` -- an idiom real scripts
use constantly -- failed with "attempt to index boolean". The boolean belongs on
`game:IsLoaded()`, which is a separate member. (Since 2026-10-11 it is `false`
until `game.Loaded` fires, 100 ms into the script: ROBLOX_EMULATION.md.)

### Eleven legacy aliases closed the same way

The other category that needs no live client: **deprecated lowercase aliases of
methods this host already implements.** They are routing, not behaviour.

    instance   fire  moveTo  play  pause  stop  takeDamage  isFriendsWith
    service    addItem  getPlayers  players  playerFromCharacter

These are the forms older scripts actually write -- `sound:play()`,
`model:moveTo()`, `players:getPlayers()`, `debris:addItem()` -- and each raised
while its modern equivalent worked.

Two traps worth remembering. `playerFromCharacter` is a RENAME, not a case
change: it routes to `GetPlayerFromCharacter`, so a lowercase-to-PascalCase
mapping misses it. And an alias must be added to `kMethodOwners` in the same
edit as the flat method set -- adding only the latter made every instance answer
`Accessory.fire` and `Accessory.moveTo`, which the reverse audit caught at once.

`Workspace:moveTo()` needed no entry of its own: it resolves through
`isA(Model)`, which is what shows the scoping flows through inheritance.

**What is left needs a live client or real implementation.** Of the 866 distinct
missing function names, 219 end in `Async` and 381 are `Get*`/`Set*`. The 22
remaining lowercase aliases have NO PascalCase implementation to route to -- they
are missing in both forms. Nothing further closes offline.

## What the original 29 properties are

Not a backlog. They fall into three groups, none of which a capture can
close:

| class | absent | why |
|---|---|---|
| ParabolaAdornment | 5 | Studio cannot instantiate it |
| RTAnimationTracker | 5 | Studio cannot instantiate it |
| StudioAttachment | 5 | Studio cannot instantiate it |
| VideoDeviceInput | 4 | Studio cannot instantiate it |
| RealtimeMedia | 2 | Studio cannot instantiate it |
| VideoFrame | 2 | the client itself refuses these |
| VideoPlayer | 2 | the client itself refuses these |
| DebuggerManager | 1 | Studio cannot instantiate it |
| DebuggerWatch | 1 | Studio cannot instantiate it |
| LiveSyncService | 1 | Studio cannot instantiate it |
| VoiceChatInternal | 1 | the client itself refuses these |

The refusals are real client behaviour and correct to reproduce:
`VideoFrame.InternalVideoUsage` and `.MaximumResolution` want the
`InternalTest` capability, and `VoiceChatInternal` fails its own security
check.

## The 1372 functions and 84 events are a different problem

A property IS a default, so it can be read once and written down. A
function cannot: these need network calls, CSG, animation, avatar services
and data persistence this host has nothing to perform. **Do not stub
them** -- a method that exists and cannot do its job is a worse tell than a
missing one, because the failure moves somewhere else.

## A separate, still-open surface: numeric write CLAMPS

Assigning to a numeric property does not always store what you gave it.
84 properties are modelled from a measured sweep; **194 of 934 numeric
members have been swept**, so roughly 740 remain unmeasured and are
presumably still storing raw values. The probe for the rest is written --
see the CLAMPALL generator -- and needs one Studio-harness run.
