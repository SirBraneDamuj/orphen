# Effects

The effect pools: rain, snow, the smoke cloud, the spark pool, and the screen smear.
The pools share nothing with each other (each has its own storage and step
function); what they do share is `FUN_00207DE8`'s colour fold and
`FUN_0020B6A0`'s clip reject. Dust, plumes, haze and the other pools are in
the scene and battle docs that first needed them.

## The rain, and the fold that was hiding in it

`s01_e013`'s deck is in a downpour on hardware and was dry in the port. The rain
is opcode `0x102`, which the port was consuming the operands of and dropping:

    0x102(1000, 150000, 50000, 6, 10, 0deg, 0deg, -1)

`FUN_00262250` divides four of those by 100000 and calls
`FUN_0021AC00(length, fall, rotateX, rotateZ, count, magnitude, height,
entity)` -- note the read order is not the call order. That is a 3000-record
pool at `uGpffffbb50`, 60000 bytes of `0x14`, walked by `FUN_0021AD98` with a
three-state machine per record in `FUN_0021AFA0`:

- **spawn** into a cylinder of radius `magnitude` and height `height`;
- **fall** at `fall * frameTicks / 32`, drawing a camera-facing sliver
  `0.012 x length` in world space -- four world corners each projected on their
  own, the way a hit spark's streak is, not a screen-space sprite like every
  other pool here;
- **splash** when a periodic `FUN_00227798` under the bottom of the streak says
  the ground has arrived: a flat ring on the ground that grows and fades over
  960 ticks and then respawns the drop.

With no entity the whole volume is anchored `magnitude` units down the camera's
line of sight at eye height, so it travels with you.

Three things worth keeping:

- **The live count only reaches half the target.** `FUN_0021AC00`'s growth loop
  is `added < target - liveCount` with both sides moving, exactly like
  `FUN_0021BD30`'s. Asking for 1000 gets 500, and the hardware reads 500 at
  `0x355AA0`.
- **Opcode `0x100`'s pool selector is 1-based.** `FUN_002620A8` computes
  `index = byte - 1` and takes 1..6, so the rain's gate is byte **1** and the
  haze field's byte 5. Byte 0 selects nothing.
- **The two `if`s that reschedule the ground probe overlap.** `height > 5`
  writes 100 and `height > 1` then writes 50 over it, so the 100 is unreachable.
  Checked in the disassembly at `0x0021B26C` before reproducing it.

### FUN_00207DE8's colour fold, finally verifiable

The first build of this drew bright white bars instead of drizzle. A GS dump of
`s01_e013` settles why. Every one of the frame's 411 streak draws carries vertex
colour **(64, 64, 64, 120)** -- and `FUN_0021AFA0` passes `0xF0808080`. That is
`FUN_00207DE8:130-141`'s fold, `(c & 0xFEFEFEFE) >> 1`, applied because the
packet is textured: the streak reaches the GS at half grey and alpha 0.9375, not
white at a clamped 1.875.

The dump pins the rest of the state too: `ALPHA = 0x44`, i.e. `(Cs-Cd)*As+Cd`,
the ordinary source-alpha blend that `+0x0C`'s bit `0x4000` selects;
`TEST = 0x5000d`; `TEX1 = 0x60`; texture page `0x3300` at `256x256` PSMT8 with
the streak's UV box landing on `(251.4, 8.4)..(252.4, 39.4)`, a one-texel column
of sheet `0x19C`.

**This also fixes the hit sparks.** They go through the same `FUN_002190F8` and
were skipping the fold, which was recorded as unverified because no capturable
scene had a `FUN_002190F8` pool alive. The rain is one, and it says the fold is
real, so a spark is `0.9375x` white rather than `1.875x`.

Not reproduced for the rain: `FUN_0020B6A0`'s `& 0xE0` clip reject, which drops
a quad whose corners have slid off a widened screen rect. The box is known now
(`kFUN_0020b6a0_clip*` in `src/ported/render/original_sprite_pass.h`, read from
`0x00314F90`) and the haze and `FUN_00220210`'s plume pool apply it, but the rain
does not yet. That is where its extra streaks come from: the port draws 470-ish
a frame against the dump's 411. `FUN_00218EE0`'s near test **is** modelled.

Splash counts line up where it can be checked: parked at the dump's own player
position, `--actor-report` prints `splashes=7` against the dump's 9.

## The front haze ignores depth (opcode 0x109)

A haze field armed with a negative magnitude goes into display list `0x1005`,
and the port was depth-testing it, so anything near the camera cut a hole in it.
`FUN_00200CE0` links `TEST_1 = 0x3000d` (depth test ALWAYS) at the head of
bucket `0x1004` and puts `0x5000d` back at `0x100A`: **nothing in buckets
`0x1004..0x1009` is depth-tested**, whatever z its packet carries. A GS dump of
`s03_e003` shows all seven of its haze quads at `0x3000d`.

The field HP gauge shares the bucket and draws after the haze. A bucket plays
back newest first and `FUN_002239C8` submits models, then sprites, then the
effect pools, so the haze comes out underneath.

The port has 10 layers after `s03_e003`'s arrival cutscene (armed at 13, 7, then
13) where the PS2 save state had 7, which is what one arm from the start entry
gives. That is probably how the state was reached, but it was not confirmed.

## The snow (opcode 0x104)

s03_e006 halted in its start entry on `0x104` (`FUN_002624D8`). It arms the
pool next to the rain's: 1000 records of 0x18 at `DAT_00355AE0`, gate
`DAT_00354CAC` (opcode `0x100` byte **2**), carved by `FUN_0021B5B8`, walked by
`FUN_0021B648`, one record stepped by `FUN_0021B8B0`. "Snow" is the port's
name; the game has none. Port: `src/ported/entity/original_snow_pool.*`, whose
header has the full walk-through.

How it differs from the rain:

- **A spiral, not a straight drop.** Each flake keeps an angle at `+0x0C` that
  turns a degree a frame, and x/y step 0.01 along it.
- **The flake faces the camera in pitch too.** The billboard is
  `Rz(-yaw - pi/2) * Rx(pitch)` (`FUN_0020BB98` over the shared scratch
  matrices `0x342828` / `0x3427A8`), a 0.025 square.
- **It settles on a floor, not on the ground under each flake.** The floor is
  worked out once a frame: `FUN_00227798` under the anchor entity, or with no
  entity the anchor's own z -- **eye height**. s03_e006 arms it camera-locked,
  so its flakes settle in mid-air at eye level and fade there. That is the code.
- A settled flake lies flat for 960 ticks, fading `255 - t/960*255`
  **truncated** (`FUN_0030BDB0` is `__fixunssfsi`). The rain's splash used
  `lround` for the same call; fixed alongside.
- The opcode's entity operand at 0x100 or above **keeps the current selection**
  (`DAT_00355044`), not "no entity". `0x102` and `0x109` read it the same way
  in the binary; their ports still treat it as none.

Same sheet as the rain (slot 0x20), one UV box at `DAT_003155D8`:
(248.4, 0.4)..(255.4, 7.4). Colour `0xF0F0F0F0` before the fold, blend mode 1.
s03_e006 asks for 300 and, by the halfway rule, gets 150 live. Not yet checked
against hardware.

## The smoke cloud, and the halt hiding behind it

The `0x400`/`0x10000` zone — the "which way do we go" argument — played its whole
dialogue and then never gave control back. The cause was one unimplemented
opcode, **`0x110` at blob offset `0x1ff8`**, hit 6619 times in an 8000-frame
run: the object-script slot is re-entered from the top every frame, so it halted
at the same instruction every frame and the `0x6D 1` that ends the beat was
never reached. Control now returns around frame 2400.

`0x110` and `0x111` share `FUN_00262CF0`, which reads three expressions into one
stack block and hands them on out of order: `FUN_00212DB0(expr3 / 100000,
expr1, expr2)` for `0x110` and `FUN_00212D60(...)` for `0x111`. So the operands
are a count, a packed `0xAARRGGBB`, and a scale. `0x110` reseeds every record;
`0x111` changes the parameters and leaves them alone — s01_e014 arms once with
`0x110` and then ramps the colour with a `0x111` every frame, 98 of them,
walking grey from `0x000000` up to `0x292929` and the alpha ceiling from `0x0A`
down to `0x04`.

**Nothing in the pool has a position.** A record is three 16-bit phase angles
plus a packed nibble triple, and the world position is rebuilt every frame
relative to the camera:

```
box[c]  = eye[c] + forward[c] * 1.5          (c = 0, 1)
box[2]  = eye.z  + (0.6 - 0.2) + forward.z * 2
u       = (phase[c] - (int)(box[c] * 65536/3)) & 0xFFFF
pos[c]  = u * 3/65536 + box[c] - 1.5
```

— a 3x3x3 box hanging in front of the eye, wrapping in all three axes, with the
alpha falling linearly to nothing within 1/16 of a turn of the seam so nothing
pops as it wraps. The packed word's top nibble is a shove counter: a particle
inside a 0.8 x 0.8 x 1.1 box around the lead's waist has it set to 15 whenever
the lead is moving, and while it is up the particle drifts an extra
`dir * counter * 2` a frame. "Moving" is `+0xA0 >= 3` — any animation but a
stand — or, when standing, an actual change in position.

`src/ported/entity/original_smoke_cloud.*` is all of that, stepped in
FUN_002192C0's first slot and reported by `--actor-report`.

**It is drawn, from a GS dump.** `FUN_00212F38` builds a VU1 program's input,
not a GIF stream, and the packet carries no TEX0, no ALPHA and no quad size --
the microprogram applies those. A dump taken at s01_e014's "Hey! Smoke!" beat
(2026-09-18) settled all three: texture slot `0x2A` (texture `0x178`, PSMT4
bank 0, the sheet the book prompt and HUD pips already use), `ALPHA 0x44`
plain source-alpha, depth tested `GEQUAL` with writes off, bilinear, and a
half-width of `zoom * scale * gsZ`. The cloud skips `FUN_00207DE8`'s fold and
has no display-list bucket of its own: it lands after every `0x1000` effect
packet and before the `0x1005` overlays. `original_smoke_cloud.h` has the full
reading, including two traps in reading the dump (TEX2 carries a PSMT4 page's
real format, and a save state's end-of-frame register file is not attribution).

It also needs the full 32-bit RNG: `FUN_00212DB0` seeds each phase with a whole
`FUN_00216868()`, and a 15-bit stand-in the port used to have left half of every
axis unreachable, so the cloud filled 60% of its box and looked too dense.

Nothing in this scene reads an event flag it does not also write — the arrival
branch is the only thing it inherits from the scene before it.

## The spark shower, and the pool behind it

When the magic projectile ends it throws a hundred sparks. They come out of a
**global particle pool**, `DAT_00355620` — 0x18000 bytes at 0x01C69A00, so 1536
entries of 0x40 — with a single behaviour pointer, `DAT_00355e0c`, that every
entry is stepped through. `FUN_002d3218` walks all 1536 once a frame, from the
slot `FUN_002239c8` gives it immediately after the actor loop. A null behaviour
skips the pool entirely, however much of it is marked alive.

`FUN_0022a418` resets the pool at scene init. **That reset draws from the RNG
once per entry** — 1536 draws — and writes each into `+0x22` as a stagger. Only
`FUN_002d3320`, the game-over dust, reads that stagger; the spark path
overwrites `+0x22` on spawn. So for sparks the reset's only observable effect is
the advance of the shared generator, and porting it faithfully moved this
port's `--actor-report` baseline. Runs remain reproducible; the numbers are just
1536 draws further along than they were.

### The entry

```
+0x00 f32  x, y, z            world, the axes an entity's +0x20 uses
+0x10 f32  vertical velocity
+0x14 f32  horizontal speed
+0x18 u32  GS RGBA, alpha in the high byte
+0x1C s16  alive -- the spawn loop tests this and nothing else
+0x1E s16  quad width  in units of 40 GS 12.4 units at unit depth
+0x20 s16  quad height in units of 20 -- the 2:1 GS pixel again
+0x22 s16  ticks before the fade starts; allowed to go negative
+0x24 f32  gravity
+0x28 f32  heading, radians
+0x2C s16  the spawning entity's pool slot; written, never read
```

Every field was read out of a PCSX2 save state taken with the sparks live:
exactly 100 alive, all tagged with the projectile's slot, headings stepping by
0.0349066 rad, colours with red in `{0, 0xFF}`, green and blue each in
`[0xC0, 0xFF]`, alpha `0xE0`.

### The burst

`FUN_002d2470` fills up to a hundred entries, fanning out from the projectile's
own facing plus `DAT_00354690` (π/2, so the first spark leaves square to the
flight) and stepping two degrees per particle. The fan advances once per
particle *seeded*, not once per slot examined, so a burst landing in a
fragmented pool still gets an even spread — and simply gets fewer than a hundred
rather than waiting.

Red is all-or-nothing on a coin flip while green and blue are each a random
`0xC0..0xFF`, which is why the shower reads as half white and half cyan and
never dim. Width and height take the *same* draw, 1 or 3, so a spark is either
one pixel or three times that with nothing in between.

`FUN_002d2348` then flies each one outward along its heading, bleeding
`DAT_00354678` off the speed a frame until it reaches that value, on a properly
integrated ballistic arc — the position takes the old velocity plus half the
acceleration term and the velocity updates from the same old value. Two
different tick scalings are in play and they are not the same quantity: the
vertical integration works in ticks/8 and the horizontal step in ticks/2. Once
`+0x22` runs out the alpha falls by two a frame until the particle frees itself,
so a spark lives about 30-59 frames plus 112 of fade.

### The quad

`FUN_0020b600`'s `vftoi0` is masked to `.xyz`, so lane W survives as a float
holding `Q = 1 / max(viewZ, eps)`. `FUN_002d3058` multiplies its two literals by
that directly, which means **a particle's size is a plain 1/z with no projection
term in it** — one to three pixels at any normal depth. The projected point is
the quad's top-left corner, not its centre.

The texture is the boot sheet in slot `0x2A`, which the port already binds: the
packet carries `0x2B` and that field is slot + 1, the same encoding
`FUN_0020f510` uses for entity `+0x136`. The UV rectangle is fixed at texels
(65,177)-(79,191), and `DAT_10008080`'s bit `0x8000` selects blend mode 2,
additive. `FUN_00207de8(0x1000)` puts every particle in one display-list bucket,
above all of `FUN_0020f510`'s depth-sorted `1..0xFFF` and below its `0x1005`, so
the port emits them into the same list with that bucket.

Unlike the sprite pass, `FUN_002d3058` has **no near, far or window cull** — its
only guard is the clip flags. The port rejects a particle behind the eye, which
`FUN_0020b600`'s `w` clamp cannot save and which would otherwise smear across
the screen, and nothing else.

### The other behaviour: the game-over dust

`FUN_002d3320`, which `FUN_002d36f8` installs into the same pool, is ported too.
It is not ambient scenery: `FUN_002d36f8`'s only caller is the game-over state,
and it reseeds its particles off the dead body's bones through `FUN_0020dc88`
with a per-character colour table at `DAT_00326708` -- the rising column of
sparks over the body. See [Field damage and death](field-damage-and-death.md).

### Checking it

`--actor-report` ends with a `particles:` line giving the live count and the
installed behaviour. On `s01_e024` with `--spawn -2.5,-8,0 --press-magic 60` the
projectile detonates around frame 165, the pool reads `alive=100` from there
through frame 250, and it is empty again by 340. Screenshots are a poor check
here: the bolt homes on the enemy cluster and leaves frame before it ends.

## A packet texture word of `0x0021` is bank 0, not "no bank"

Slots `0x18` and up are 4-bit pages, and `FUN_00207DE8` writes the texture
halfword's high byte **plus one** for them, so a zero there still names a
palette. The spray, fountain, dust and gather pools drew their coloured
particles, and the rain and snow everything, with `clutBank = -1`, which reads
the sheet as an 8-bit page. It showed as yellow spray where hardware's is white
when an s03_e006 ice spike breaks; the rain is pixel-identical either way. The
hit sparks (banks `0xA`, `0xB` and 1, by `FUN_00220C00`) still set none.

## The screen smear

`FUN_00201a38` draws the *previous* frame back over the current one,
alpha-blended. It is what makes the camera look distorted and blurry on
impacts — the lightning strikes in the ship scenes, Volcan's sword swing, a
falling crate. Ported into
`ported/render/original_frame_feedback.{h,cpp}`.

The two opcodes that drive it were documented as something else entirely.
`analyzed/opcode_dispatch_tables.md` called `0xC8` `set_text_color_index` and
`0xC9` `set_text_color_index_and_palette`, and the port consumed both as
`operands-only` on that basis. Neither touches text:

```
0xC8 FUN_00264448  DAT_00355661 = expr                       blend alpha
0xC9 FUN_00264470  same, plus five shorts at DAT_00343878    dx, dy, sx, sy, rot
```

Nothing in the dialogue or menu renderer reads `DAT_00355661`. Its only readers
are `FUN_002000c0:214`, which gates the whole effect on it —

```c
if ((DAT_00355661 != '\0') || (DAT_00354b88 != 0)) FUN_00201a38();
```

— and `FUN_00201a38` itself, which uses it as the blend alpha. The global wears
four different Ghidra names across the decompilation (`DAT_00355661`,
`uGpffffb6f1`, `bGpffffb6f1`, `cGpffffb6f1`), which is part of why the
connection was easy to miss.

### The source is a framebuffer, not a copy

`FUN_002f9620` builds `TEX0` with `TBP0 = DAT_00354C2C * 0x8C0`, `TBW` 10,
`PSM` 1 (`PSMCT24`). `DAT_00354C2C` is the parity of the buffer *not* being
drawn into, so `TBP0` names the frame the player is currently looking at. `TBW`
10 is 640 pixels and the two bases (0 and `0x8C000`) are `640*224*4` apart, so
the frame is one 224-line field. `FUN_00201a38` then clears `TCC` out of the
word it was handed, so the sampled alpha is discarded and `RGBAQ`'s is used.

The primitive is one alpha-blended textured tri-fan over the whole screen:

| register | value | meaning |
|---|---|---|
| `PRIM` | `0x155` | `TRI_FAN \| TME \| ABE \| FST` |
| `ALPHA_1` | `0x44` | `(Cs - Cd) * As + Cd` |
| `RGBAQ` | `alpha << 24 \| 0x808080` | `0x80` is unity under `MODULATE`, so only alpha does work |

Alpha is a GS blend factor over **128**, not 255. `0x80` replaces the frame
outright; the `0x7E` the ship scenes use is 98%. And because each frame
re-samples a frame that already contains the previous blend, it compounds — the
trail is exponential, not a single ghost. That compounding is the effect, and
reproducing it is the one ordering constraint on the port: the capture has to
happen *after* the frame's own quad.

The packet head-inserts at `DAT_7000000C + 0x10064`. `FUN_00207de8`'s tail shows
the bucket stride is `0x10` with the head pointer at `+4`, so that is sort
bucket **`0x1006`** — under the letterbox bars and the fullscreen fade (both
`0x1007`) and under every text overlay (`0x1009`). The smear covers the world,
and the fade tints the smear.

### The ramp that almost never runs

`DAT_00355661` is the target and `DAT_00354B88` the current level, and the head
of `FUN_00201a38` steps one toward the other by 1 a frame, drawing nothing below
2. Except that the very first test is `if (current == 0)`, and that branch takes
the target verbatim and never ramps. Only opcode `0xBE`'s table entry 12
(`sh a0,-0x53e8(gp)`) ever seeds a non-zero current level, so **every script use
of `0xC8` gets exactly the alpha it wrote**. `s01_e012` snaps it to `0x7E`, then
re-issues `0xC8` every frame with the current value of an `0x90`/`0x91`/`0x92`
parameter ramp decaying to zero, and writes 0 to clear. The script's own ramp is
the fade-out; `FUN_00201a38`'s is dead code for it.

### Only the destination moves

The base quad is ±5104 × ±1776 in GS 12.4 fixed point (±319 × ±111 pixels) and
carries UVs for the 1..639 × 1..223 rectangle of the source. Untransformed that
is a 1:1 copy, which pins the two origin constants the function adds last:
`0x7FF8` and `0x7FFE` *are* the screen centre, and the `0x7FF6` variant is the
same point half a line up for the other interlace field. The port never needs
the GS `XYOFFSET` — centre plus `X/16` is the same answer with one fewer
constant to be wrong about.

`0xC9`'s five shorts then transform that quad, and **not** the source rectangle:

| global | step | effect |
|---|---|---|
| `DAT_0034387C/E` | `v * (s + 1024) >> 10` | zoom blur |
| `DAT_00343880` | rotate by `v/10` degrees | swirl |
| `DAT_00343878/A` | translate | directional smear |

All zero gives a plain ghost. `fGpffff8010` is `0.017453289` — π/180 — so the
rotation is in tenths of a degree. The `y` term is doubled going into the
rotation and halved coming out: the quad is 224 lines over 640 pixels, so a line
is worth two pixels and a 90° spin would otherwise come out squashed to the
field's aspect. `FUN_0023c340`, the battle/spell path, writes these globals
directly with scales of `0x32`, `0x78` and `-70` — that is the impact punch.

### What the port does instead

There is no framebuffer to name in `TEX0`, so the game's picture is copied out
of the back buffer into a texture once per presented frame, at the end of the
composite — after the world, the smear, the bars, the fade and the subtitles,
and before the harness's own overlays. On the console the buffer would also hold
`FUN_00268270`'s debug text, but the port's overlays are the harness's and would
smear a HUD the game never drew.

Three things that are easy to get wrong here, all of which cost a build:

- **The capture is unconditional.** Gating it on the effect being up leaves the
  frame a script *arms* the smear on with nothing to sample — the console always
  has the other framebuffer sitting there, and there is no lookahead that would
  let the port know one frame early.
- **Match the framebuffer format.** `glTexImage2D` with `GL_RGB` makes
  `glCopyTexSubImage2D` convert every pixel. Measured on `s01_e024` at
  1280×960, `--render-bench 8`: 4.0 ms a render with no capture at all, 4.4 ms
  with `GL_RGBA8`, 5.15 ms with `GL_RGB`. Same pixels out of all three.
- **`v` flips.** GS `v` counts down from the top row; a texture copied out of
  the back buffer has its origin at the bottom.

The texture is power-of-two and larger than the window with the used fraction
tracked separately, because a fixed-function context is not promised
`GL_ARB_texture_non_power_of_two`.

`--no-screen-smear` skips both the quad and the capture, so the same frame can
be captured with and without it — which is how this was confirmed to reach
pixels at all rather than merely to be "implemented". On `s01_e012` frame 2060,
during Volcan's sword swing, 483,516 of 691,200 pixels differ between the two;
on frame 1900, outside both bursts, the two captures are byte-identical. The
difference image is a fan of ghosted blades trailing the sword and nothing at
all on the static geometry, which is the signature a 1:1 feedback blend should
have.

`--scr-report` prints a `screen smear` section: how many frames the alpha was
written on, how many were non-zero, the peak, and whether any caller reached for
`0xC9`'s transform.


## The sun and its lens flare

`FUN_002025E0`, called from `FUN_002000C0:217` beside the smear whenever
`DAT_00343A10 != -1000.0` and the area map is not up. Ported in
`ported/render/original_lens_flare.*`; s03_e002 is the first scene that has
one.

- **Opcode `0x99` is the sun, not a "lead offset".** It writes
  `DAT_00343A08..10`, and the flare adds them to `DAT_0058BED0` (slot 0's
  `+0x20`) every frame. The sun walks with the player; only the camera's
  angle moves it on screen. `FUN_0022A418:345` writes `-1000.0` to the third
  value on every scene load and `FUN_00255820` (the game over) does the same,
  so a scene without `0x99` never runs it. s03_e002 sets
  `(-20.9, 14.75, 13.208)`.
- **Visibility is a framebuffer read, not a depth test.** It opens by
  reading an 8×4 block of the field on screen at last frame's sun position
  (`FUN_002F9918`, FBP `(DAT_00354C2C ^ 1) * 0x8C0`), takes the mean channel
  less 191, scales it to 0..255 and averages it with last frame's. The sun disc
  (element 0) goes into bucket 2, after the backdrop and before the map, so a
  wall in front of it leaves dark pixels there and the next frame turns the
  flare off. The port reads the same block out of the finished picture in
  `MapViewer::sampleLensFlare`, scaled to the window and normalised to 32
  pixels. It is one `glReadPixels` a frame, and only while the sun is in the
  box.
- **Eight sprites from `DAT_00314950`** run along the line from the sun
  through the screen centre. Element 0 is the sun at full colour. Elements
  1..7 are rings at `I * a / 256`, in bucket `0x1009` under the dialogue
  glyphs. All eight are additive and use texture slot `0x2B` (4-bit) through
  CLUT banks `DAT_00354BA0 = {0x0F, 0x08, 0x0D, 0x0E}`, which is static data.
  Past `I = 0x6E` it also lays a white `FUN_0025D0E0` wash in bucket `0x1007`.

Checked against a hardware GS dump (`savestates/s03_e002_lens_flare.p2s`,
local only): the sun quad centred at field (609.6, 0.9) puts ring 1 at
(473.9, 52.8), exactly where the formula does. The rings drew with alpha 6/4
after the fold, which fits a reading of 128: the sun had come on screen that
frame and was averaged with the previous 0.

**In normal play the sun is just off the top of the screen.** Once the field
camera settles (pitch -0.164) the sun projects to y ≈ -34 in s03_e002, on
hardware as in the port. It shows only while the camera is still catching up,
for example on a jump or right after walking toward it. To see it, script
the lead west to (-10, 7.5) on the walkway, then `press cross` and capture
about 7 frames later. `G` prints a `lens flare:` line with the read-back and
the intensity.
