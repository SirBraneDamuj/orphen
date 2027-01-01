# Camera

`src/ported/camera/` is the field camera (`FUN_00216aa0`), the camera state, and
the scripted camera paths. The battle and boss cameras are in
[Battle](battle/targeting.md) and the boss scene docs; the projection and the 4:3
viewport are in [Rendering](rendering.md).

## The follow camera

`src/ported/camera/original_field_camera.*` ports `FUN_00216aa0` with the follow
geometry from `FUN_00216968`. `PortRuntime` owns it; `MapViewer` only consumes a
read-only pose. What it reproduces:

- The derived follow geometry, which is what the original actually follows.
  `FUN_00216968` turns distance 3.0 and pitch 21 degrees into
  `fGpffffbaf8 = 3*cos(21) = 2.800741` horizontal trail and
  `fGpffffbafc = 3*sin(21) - 0.2 = 0.875104` height. The resulting view pitch is
  about -9.6 degrees, not -21; the 21 is only an input to the derivation.
- Both rate-limited vertical follow ladders, which step in fixed increments
  (0.01 / 0.02 / 0.04 and 0.02 / 0.03 / 0.05) and go proportional past the
  outermost band.
- Horizontal distance follow with the 0.016 deadzone and 0.04 / 0.08
  accel/decel limiting, so the camera trails further while you run and closes
  back in when you stop.
- The six-case mode switch. L1 and R1 (raw pad 0x04 / 0x08) orbit at up to
  8 deg/frame, ramping at 0.375 deg/frame; on release the yaw speed decays over
  about 16 frames rather than stopping dead. Idle auto-focus eases behind the
  player at 0.05 deg/frame up to 1.5 deg/frame.
- The ground clamp that lifts the eye out of the floor, via the PSM2 terrain
  query standing in for `FUN_00227798`.

`bGpffffb6e0` is per-frame: `FUN_00251ed8` clears it every frame and
`FUN_00216aa0` only raises it while a shoulder button is held, so what persists
after a release is `cGpffffad08` plus the yaw speed accumulator.

The manual modes 0x1B..0x1E (`FUN_00218710`) are ported; see
[Chapter 5](scenes/s05-lifts-and-blocks.md). Submode `0x23`'s
`FUN_00217b88` is ported and is inert by design: its interpolators are dead in
the retail build (nothing writes `iGpffffbb0c`/`iGpffffbb14` a non-zero
duration), so a `0x23` camera only moves through `FUN_00218158`'s path.

Not ported:

- the idle auto-camera (`FUN_002184e8`), entered at `uGpffffad0c > 0x1c200`
  (one minute) -- reported through `idleTimedOut()` and not acted on;
- free-look (`FUN_00218270`);
- submode `0x20`, re-aim at the target;
- camera collision beyond the ground clamp.

## After a treasure chest the camera goes back to your angle

Every chest used to end with the camera 45 degrees off the chest, whatever the
player had before. The port restored the pose `FUN_00217D70` saves, and that
pose is overwritten each time a manual camera is installed: the lid's camera
swing (`FUN_002D1EA8`) installs a second one, so the saved pose was the chest
shot.

The original does not use that pose here. `FUN_00233B28` copies the eye,
look-at, yaw, pitch, roll, zoom and submode -- and the lead's facing -- before
the cutscene starts, and `FUN_00233EB8` puts them back
(`FUN_00233b28_snapshot` / `FUN_00233eb8_restore`).

It then lets go with `FUN_00217E18(0)`, which sets `DAT_0058C0EA` to 30. While
that counter runs, an idle stick does not hold the yaw back, so the camera eases
toward the lead's back. Any `FUN_00217E18(0)` does this, not only the chest's.

Hardware, `s03_e006` chest at (5.0, 5.5): the turn after 13, 14, 24 and 84
follow frames is 0.0794, 0.0916, 0.2618 and 0.589 rad. The port gives the same to
its printed 0.001 from four different starting angles.

## A snap request does not move the camera

`cGpffffb6e3` = 1 is raised by a scene load, a follow-distance change and
`FUN_00217E18(1)`, the restoring release the climb and the boss cameras use. In
`FUN_00216AA0` it zeroes the two follow speeds and puts the eye-height goal and
the look-at height on target. The eye then eases in from wherever it is. The
port used to teleport it to the full follow distance behind the lead. (The
original also handles a request of 2, which would move it; nothing writes 2.)

Hardware, `s03_e006`: with the eye written to two positions and the flag raised,
ten samples over 80 frames match `OriginalFieldCamera` to 0.00001.

A scene load (`FUN_0022A418:291,351-357`) also:

- stands the eye 3.0 behind the lead **along their facing** (`FUN_00216A18`),
  after the init entry and before the start entry. The port used the yaw left
  over from the previous scene.
- clears the submode, the mode, free-look, the ground-clamp switch and the
  cutscene gate. The last two are what a game over raises. The port never
  cleared them, so after a game over and New Game L1/R1 did nothing.

The camera reaches gameplay through the rain: which drops are near it decides the
splashes, those draw from the shared RNG, and `s14_e002`'s boss reads the same
stream. A camera change there moves the whole fight.

## Scripts place the camera by moving entity 1

`DAT_0058C0A8`, the eye, is pool slot 1's `+0x20`, and `DAT_0058C0D4`, the ground
under it, is its `+0x4C`. Opcodes `0x54`/`0x55` aimed at entity 1 therefore move
the camera, in any submode, without touching the view angles. About 20 scenes use
it. The usual form is the end of a cutscene: `release_camera(0)`, then
`set_position(1, ...)` 3.2 behind the lead and 1.2 up. s05_e012 also raises the
camera 0.01 a frame with it.

The script runs before `FUN_00216AA0` in `FUN_002239C8`, so the follow camera
starts from the new eye on the same frame. That matters under a save prompt:
`FUN_00224218` has no camera update, so the prompt holds whatever that one frame
left. The port used to write the slot and not the camera, and s04_e031's prompt
sat under the bridge at the end of the cutscene's last camera path.

## Camera zones: the scripts do not move the camera — scene modules do

Walk onto the `0x20` panel and Orphen froze there for good. The zone takes
control with `0x6D` and then waits, and what it waits for is not in the script
at all.

`PTR_LAB_003252B8` has **33 entries, not 28**, and s01_e014 names **module 32**
— `FUN_0026D838`, whose mode-4 hook is a three-flag handshake:

| flag | meaning |
| --- | --- |
| 718 `0x2CE` | a camera zone is active |
| 719 `0x2CF` | build the move — the hook clears it once built |
| 720 `0x2D0` | run the move — the hook clears it when it finishes |

The script's half is a four-state machine on `work[0x16]`: state 0 takes
control, pins the actor (`+0x04 |= 0x4100`, `+0x06 |= 0x10`) and sets 719;
state 1 waits for 719 to come down and sets 720; state 2 waits for 720; state 3
undoes all of it and releases. **Nothing in the script ever clears either
flag** — scanning the blob for all four flag opcodes across every literal width
finds 719 set once and read once, and that is all. With no hook the wait never
ends.

The move is a two-knot eye curve from wherever the camera is to
`(15.0, lead+0x24, min(lead+0x28 + 1.0, 3.5))` against a one-knot look-at curve
holding the current look point, stepped over `0x3C0` ticks — 30 frames at the
nominal `0x20`. Locked at frame 2, released at frame 35, and the camera is left
pinned afterwards, which is what makes it a fixed-camera region: neither the
script nor the hook ever calls `FUN_00217E18`. Stepping onto the `0x10` panel
next door clears `work[0x14]` and re-arms the chain.

Sibling module 31 (`FUN_0026D640`) is the same handshake with a longer `0x780`
move and one of four destinations chosen by `work[58]`. It is `s01_e013`'s
forced-camera panels, and it is ported too (`port_runtime.cpp`).

Fixing this also moved the hook: `FUN_002239C8:129-130` is
`(*DAT_0032536c)(4); FUN_0025b778();`, so the module runs **before** the script
tick. The port had it a step later, by the player update, which puts a whole
frame between the script raising a flag and the module answering it. All three
regression scenes are byte-identical at 1500 frames either way, but the order is
the original's. Still not gated the way the original gates it:
`FUN_002239C8:126` leaves for `FUN_002241E0` whenever `DAT_00354D2C` is non-zero
at all, where the port tests only for the modes it has handlers for (6, the
cutscene, and 4/5, the field menu).
