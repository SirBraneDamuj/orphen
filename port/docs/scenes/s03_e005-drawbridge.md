# s03_e005: the drawbridge

Where `s05_e012`'s time jump lands. Arriving from the gear tower (opcode 0x3A
reads BCD 1298, or flag `0x50C` forces it) with flag `0x574` clear plays the
arrival: the bridge swings down, the party walks out, four lines of dialogue,
and a save prompt. Walking on trips two more beats -- the bridge rising behind
them (`0x10000` terrain, `body_120C`) and Magnus being sent ahead (`0x20000`
terrain, stream `0x1FF0`) -- and the scene leaves for `s03_e002`.

Headless, start to finish:

```
run_until mode == 0x10 max 4000     # the save prompt, frame 1983
press right
step 4
press cross
run_until mode == 0 max 600
step 30
stick -1.5708
run_until flag 0x575 == 1 max 600   # second drawbridge beat
stick off
run_until work 31 == 0 max 3000
stick -1.5708
run_until flag 0x1E == 1 max 900    # stream 0x1FF0 armed
stick off
run_until flag 0x576 == 1 max 9000  # -> s03_e002 at frame 4856
```

```
orphen_port --disc-root disc --elf disc/SLUS_200.11 --scene s03_e005 \
  --from-scene s05_e012 --no-audio --script <that file>
```

Hardware saves: `savestates/s03_e005_area_map_before_arrival.p2s` (the island
map, one Cross before the scene loads) and `s03_e005_save_prompt.p2s`.

**Aligning with hardware.** `body_09D0` adds `261 * ticks / 32` to work word 23
every frame from the first, so `work[23] / 261` is the scene's own frame count
on both sides. The work array is at `0x00343470` in this scene (`DAT_00355060`).

| beat | port frame | hardware `work[23] / 261` |
| --- | --- | --- |
| bridge down (`work[30]` 32 -> 48) | 304 | 304 |
| dialogue opens (`work[30]` = 200) | 848 | 848 |
| hand-back, save prompt | 1982 | 1998 |

## 0x4A is the camera hand-back

`FUN_0025e250` was recorded as "initialise projection parameters". It is the
cut that ends a cutscene: with a non-zero inline byte it releases the script
camera and installs a new one the follow distance behind the lead, along his
facing, looking at his head. The scene's 0x45 on the next line releases that
too, and the follow camera carries on from behind Orphen. Its six operands feed
a chase camera only opcode 0x4B steps, and no retail script contains a 0x4B.
Details in `analyzed/ops/0x49_0x4A_0x4B_0x4C_camera_handback_and_chase.c`.

On hardware a few frames into the prompt the lead is at
(0.2769, -16.8109, 4.0) facing -1.5502 and the eye at (0.2158, -13.851, 5.045).
The port's lead matches to the digit; the formula gives the eye
(0.2151, -13.8115, 5.075), the difference being the follow camera's first
steps.

## 0xAB does not teleport anyone

`FUN_00263148` was ported as "teleport the lead and camera". It calls
`FUN_00257fc0` (wipe the follower graph, mode 0 only) and `FUN_002582d0`
(flood it from a point), and neither touches the entity pool. The port's
version reset the lead through `resetToMap`, which zeroed his facing, cleared
his HP and snapped the camera -- so at the hand-back Orphen turned to face +x
with the camera at his side. All eleven retail sites pass the lead's own
position, which is why the position never looked wrong.

This scene needs the rebuild for a real reason: the lead arrives with the
bridge up, and the load-time graph reaches 4 primitives. After the 0xAB at
`0x11CB` it reaches 188.

## A record can voice more than one page

The arrival dialogue is one record of four pages:

```
16 01 <465>  18 00  13 "Orphen" ...  1A 06 00 17
16 00 <466>  18 01  13 "Magnus" ...  1A 06 00 17
16 01 <467>  18 00  13 "Orphen" ...  1A 06 00 17
             18 01  13 "Sephy"  ...  1A 01
```

Each 0x18 after a 0x1A is reached with `DAT_00356788` clear, so it starts its
own clip. The port resolved one clip per record when the record opened, on the
rule "only the first 0x18 that finds a clip runs" -- which is true of a 0x18
reached while the first clip is still speaking, and not of these. Pages two to
four were silent and unheld, and the cutscene ended 193 frames early.

`DialogueStream` now resolves every later 0x18 against the channel cache as it
stands at that point in the record, and `DialogueWindow`'s walk starts it if it
gets there with nothing speaking. The first clip still starts when the record
opens, so single-clip records are timed as before.

The remaining 16 frames are the `17` codes: the original waits there for the
next clip to load off the disc, and the port's load is instant.

## Still out

- **The island map.** On hardware the gear tower does not hand straight to this
  scene. `FUN_0022a418:77-96` compares the area of the destination and the
  departing scene (`FUN_002727d8` over `DAT_00354d70`) when flag `0x513` is
  set, and when they differ it finishes the load, backs the destination up into
  `DAT_00354d80/84` and loads `s12_e001` with request 4 -- the island model
  with the area's name ("Abandoned Pathways") and "Press X to Exit". Cross
  loads the real destination with request `0x80007`. `s12_e001`'s start entry
  picks which parts of the island to show from the route flags and opcode
  0x3A. None of this is ported; the port goes straight to `s03_e005`.
- **Smoke.** At frame 600 hardware has visibly more of the arrival's smoke
  (opcode 0x110 pool, thinned by `body_0A5D`) over the bridge than the port.
  Seen in one pair of captures, not measured.
- **0xDE** (`vibrate(0, 0)` at `0xF36`) is operands-only.
- The second and third beats are unchecked on hardware.
