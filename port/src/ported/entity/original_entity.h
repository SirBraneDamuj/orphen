#pragma once

#include <array>
#include <cstdint>

// Type 0x10C carries a pointer to one of these; forward-declared rather than
// included so the entity header keeps its two standard-library dependencies.
namespace orphen::ported::resource
{
  struct HitParameters;
}

namespace orphen::ported::entity
{

  struct NavRecord;

  // One slot of the original's entity pool at DAT_0058beb0.
  //
  // The pool is 256 slots of 0x1D8 bytes each, immediately followed by the
  // per-slot status array DAT_005a96b0 -- see
  // analyzed/entity_pool_and_descriptors.c for the three confirmations of that
  // stride, which is 0xEC *halfwords*, not 0xEC bytes.
  //
  // This is a field-named struct rather than a raw 472-byte block: the port
  // works with the fields it has ported and leaves the rest unmodelled. Field
  // names carry their PS2 byte offset so the mapping back to src/ stays
  // mechanical.
  //
  // Slot 0 is the lead player. The camera reads DAT_0058bed0, which is
  // 0x58BEB0 + 0x20 -- slot 0's +0x20 world X.
  struct OriginalEntity
  {
    // Identity, written by FUN_00229c40 from the type descriptor.
    std::int16_t typeId00 = 0;               // +0x00: entity type id.
    std::uint16_t descriptorFlags02 = 0;     // +0x02: descriptor +0x04.
    std::uint16_t halfword04 = 0;            // +0x04: descriptor +0x18.
    std::uint16_t flags06 = 0;               // +0x06: animation/contact flags used by FUN_002534d8.
    std::uint16_t halfword08 = 0;            // +0x08: descriptor +0x16, OR 0x20 when typeId < 0x272.
    // +0x0A: the map primitive the last ground sample landed on, written by
    // FUN_00227070 and read back by FUN_002262c0:41-85 -- negative means "no
    // cached surface". The original compares the *material* byte of the cached
    // primitive against the newly sampled one and only lifts the actor when
    // they agree; the port compares the primitive index, which is narrower but
    // needs no material table. See actor_frame_update's floor block.
    std::int16_t groundPrimitive0a = -1;

    std::uint32_t collisionFlags0c = 0;      // +0x0C: physics result flags from FUN_002262c0; bit 0 is grounded.
    float positionX20 = 0.0f;                // +0x20: world X.
    float positionZ24 = 0.0f;                // +0x24: world Z, mapped to PSM2 horizontal Y in the port.
    float positionY28 = 0.0f;                // +0x28: vertical position.
    float previousY2c = 0.0f;                // +0x2C: drawn height, eased up steps; read while +0x0C bit 0x20000 is up.
    float desiredDeltaX30 = 0.0f;            // +0x30: per-frame X movement request consumed by physics.
    float desiredDeltaZ34 = 0.0f;            // +0x34: per-frame Z movement request consumed by physics.
    float desiredDeltaY38 = 0.0f;            // +0x38: per-frame vertical delta accumulated by physics.
    float velocityX3c = 0.0f;                // +0x3C: per-frame X velocity published by FUN_00256ab0.
    float velocityZ40 = 0.0f;                // +0x40: per-frame Z velocity published by FUN_00256ab0.
    float verticalVelocity44 = 0.0f;         // +0x44: vertical velocity/jump vector field.
    // +0x48: downward acceleration, FUN_002262c0:100. eeMemory.bin reads
    // 0.00075 for the lead, for all four party members and for the type 0x16
    // in s01_e012 -- the same value the player controller has always used.
    // The 24.0 that used to sit here was a placeholder nothing integrated.
    float verticalAcceleration48 = 0.000750000007f;
    float groundHeight4c = 0.0f;             // +0x4C: sampled ground height; opcode 0x55 writes here.
    float previousGroundHeight50 = 0.0f;     // +0x50: previous sampled ground height.
    // Defaults are type id 1's static descriptor (DAT_00318b68 + 0x00, the
    // record FUN_0022a418 falls back to when DAT_0058beb0 == 0 -- the lead
    // player's own type), read directly out of SLUS_200.11: radius0x08 =
    // 0.15, height0x0c = 0.8. Prior placeholders of 0.35/1.25 were guesses
    // and made the lead player noticeably wider and taller than every
    // descriptor-driven script actor, which use this same table.
    float radius54 = 0.15f;                  // +0x54: collision radius, descriptor +0x08.
    float height58 = 0.8f;                   // +0x58: collision height, descriptor +0x0C.
    float facingRadians5c = 0.0f;            // +0x5C: facing angle.
    std::uint16_t state60 = 0;               // +0x60: field/player movement state.
    std::uint16_t fadeRamp62 = 0;            // +0x62: FUN_0023a568's fade ramp position.
    // +0x64: the entity this one's movement was blocked against this frame.
    // FUN_002262c0 clears it at the top of every solve and the four clamp
    // functions store the blocker's pool pointer here. Kept as a slot index
    // with -1 for "none", matching interactTarget68 rather than the original's
    // null pointer.
    std::int32_t blockedBy64 = -1;
    // +0x68: the entity this one is currently holding as an interaction
    // target, as a pool slot rather than the original's pointer. -1 when none.
    std::int32_t interactTarget68 = -1;
    std::uint32_t flagWord6c = 0;            // +0x6C: flag word the 0x8B warp mask tests, and opcode 0x61's primary word.
    std::uint32_t flagWord70 = 0;            // +0x70: opcode 0x61's alternate word.
    std::uint32_t rejectTerrainMask74 = 0;   // +0x74: reject terrain when 0x78-record +0x04 overlaps this mask.
    std::uint32_t requiredTerrainMask78 = 0; // +0x78: require common footprint terrain flags to overlap this mask.
    // +0x7C: how far below the lowest corner of a destination this entity may
    // stand and still take the step. FUN_002262c0:256-258 refuses a move when
    // `+0x4C - lowest > +0x7C` or `+0x7C < highest - lowest`. FUN_00229c40
    // seeds it to 100.0, where only a corner over nothing (128) trips it, and
    // eight scenes lower it through object register 0x21: 2.0 to 20.0.
    // Climbing over a lip parks it and writes 128.0 (FUN_002537A0), and
    // FUN_002596c8 stamps the lead's value onto a follower.
    float maxStepDown7c = 0.0f;
    // +0x80 is the **maximum walkable slope**, in radians, not a step height.
    // FUN_002262c0's only use of it is
    //   if ((float)puVar11[2] <= *(float *)(iVar12 + 0x80))
    // where workspace +0x08 is the destination surface's stored slope angle
    // (record78 +0x70). Type 1's descriptor value is 0.872665 = 50 degrees,
    // which is also the constant FUN_0022d258 compares the same field against.
    // The step height is a global, DAT_00352434 = 0.26.
    float slopeLimit80 = 0.872664626f;

    // +0x84..+0x90: the four corner heights FUN_00227070:133-138 publishes after
    // a four-corner sample, in its own order -- (-r,-r), (+r,-r), (+r,+r),
    // (-r,+r). FUN_002262c0:130-159 reads them back to decide which way an actor
    // is overhanging, so they are state, not diagnostics.
    float cornerHeight84 = 0.0f;
    float cornerHeight88 = 0.0f;
    float cornerHeight8c = 0.0f;
    float cornerHeight90 = 0.0f;

    // +0x94: FUN_00266240's last argument, a spawn parameter whose meaning is
    // per-type. Type 0x3A repurposes it as "this entity has ticked once".
    std::uint8_t spawnParam94 = 0;
    // +0x95: the byte next to it, object register 0x11. s01_e024's init writes it
    // once per party member. FUN_0025c8f8 writes it unsigned and FUN_0025c548
    // reads it back *signed*, which is the pair's only asymmetry.
    std::uint8_t byte95 = 0;
    // +0x96: bit 0 is raised by FUN_0023f8b8 the moment the entity is bound
    // into a battle actor record, so "this thing is a battle participant" can be
    // asked without walking the table. **Bit 0x20 suppresses the health bar** --
    // FUN_00216140:102 is its only reader, and a set bit is what skips
    // FUN_002D5630 on an otherwise ordinary hit. Scripts write the byte through
    // object register 0x40; s14_e031's target dummy takes 32 so the spell demo
    // lands damage without sliding a gauge on screen. FUN_002446e8 reads other
    // bits of it and is not ported. **Bit 0x40 is the Ball of Wind trap**: up on
    // a trapped target and on the lead's own attacks, and a hit where both
    // sides have it goes in at full power (FUN_00216140).
    std::uint8_t battleFlags96 = 0;
    // +0x98: index of the map placement record this entity was built from.
    // Written by both of FUN_0025eb48's branches; opcode 0x5A searches on it.
    std::int32_t placementRecordIndex98 = -1;
    // +0x98 again, for the type 0x58 field HP gauge: how long the bar has left
    // to stay up, in the same ticks every other timer counts in, saturating at
    // 0xF00. The original overlays it on the word above; the port keeps it
    // apart because a gauge is never built from a placement record and a
    // placement-built prop never runs FUN_002D0EA8, so the two can only ever
    // alias by accident. See original_field_hp_gauge.h.
    std::int32_t gaugeHold98 = 0;

    // +0xA0: animation id, an index into the table at +0x9C. FUN_00229c40
    // leaves it at the slot clear's zero; only FUN_00225bc8 ever selects one.
    std::uint16_t animationA0 = 0;
    std::uint16_t previousSubstateA2 = 0xffff;
    // +0xA4: state timer. FUN_00225bc8 resets it to 999 on an animation change,
    // and FUN_0023a068 advances it by the frame tick while the entity is frozen
    // so a timed state does not lose the frozen frames.
    std::uint16_t stateResetA4 = 999;
    // +0xA6/+0xA8/+0xAA/+0xAC/+0xAE and +0x13C: FUN_00225c90's animation
    // cursor. +0xA8 steps by 2 per six-byte timeline entry, +0xAC is the pose
    // column every bone track is indexed by, +0xAE the column it came from,
    // and +0x13C the blend between them.
    //
    // **+0xA8 has exactly one owner.** It used to be modelled twice -- once here
    // as the timeline cursor and once as a per-frame "substate frame" the player
    // controller incremented -- and script object register 6, which is
    // `param_1[0x54]` in FUN_0025c548, addresses this same halfword. A cutscene
    // that sets an animation and then polls register 6 for a keyframe therefore
    // watched a counter nothing was advancing, which is what stalled s01_e012's
    // opening. FUN_002534d8's jump-startup tests read it too, as keyframes
    // rather than frames.
    std::uint16_t keyframeTicksA6 = 0;
    std::uint16_t timelineCursorA8 = 0;
    std::uint16_t poseColumnAc = 0;
    std::uint16_t previousPoseColumnAe = 0;
    float animationBlend13c = 1.0f;
    std::uint16_t flagsAa = 0;               // +0xAA: bit 0x100 gates type 0x3A's effect.
    // +0xB0 and +0xB1..+0xB8: FUN_0020e840's motion trails. The low eight bits
    // of +0xAA are an enable mask over the model's header +0x38 table; +0xB0 is
    // last frame's copy of that byte, so an edge either way is visible, and the
    // eight bytes after it are the one-based handles into the 32-slot pool at
    // DAT_004FBC7C. Zero means "no slot held". The blade, grp_0179, runs two of
    // them through its animation 0 -- that is the sword trail.
    std::uint8_t previousTrailMaskB0 = 0;
    std::array<std::uint8_t, 8> trailSlotsB1{};
    // +0xBD: freeze / hit-stop countdown in frames, read by FUN_0023a068.
    std::int8_t freezeTimerBd = 0;

    // +0xBE: damage taken since the last tick, drained by FUN_002cd0a0.
    std::uint16_t pendingDamageBe = 0;
    // +0xC4: the direction the last hit came *from*. FUN_00258ab8 turns a
    // follower to face it (plus pi) before playing the stagger, so the
    // character reels away from the blow rather than in a fixed direction.
    float hitDirectionC4 = 0.0f;
    // +0xC8: a bias added to the attacker's +0x5C to get the direction it
    // stamps on a victim. Both hit tests read it; nothing in the executable
    // writes it, and it is zero on every entity in both EE dumps -- so the
    // stamped direction is the attacker's plain facing. Modelled because the
    // read is real, not because the value ever differs.
    float hitDirectionBiasC8 = 0.0f;

    // +0xBB: which kind of thing landed the last hit -- 1 when the attacker's
    // +0x02 carries 0x1001 (a player-side effect), 0 otherwise. Written by both
    // hit tests, FUN_002148a8 and FUN_00215670.
    std::uint8_t hitSourceKindBb = 0;
    // +0xBC: the hit record's byte 3, the reaction the victim should play.
    // FUN_00216140 stores it before it has decided on any damage.
    std::uint8_t hitReactionBc = 0;
    // +0xC0: the attack id FUN_00215670 copies out of its parameter block.
    // FUN_002148a8 only reads it, as a gate: a victim with a non-zero +0xC0 is
    // already committed to another attack this frame and is skipped.
    std::uint16_t hitSourceC0 = 0;
    // +0xC2: the hit record's halfword 0, the element/behaviour bit set. Kept
    // because FUN_00216140 tests bit 0x4000 on it and FUN_00273610 clears it.
    std::uint16_t hitFlagsC2 = 0;
    // +0xCC: the pool slot of whatever landed the last hit. The original stores
    // a pointer; the port stores the slot, and -1 for "nothing".
    std::int16_t lastAttackerSlotCc = -1;

    // +0xD0..+0xF3: the swept hit test's already-hit set, one bit per pool
    // slot, so a single swing cannot hit the same target twice.
    //
    // **The window really is nine words and the two halves disagree.**
    // FUN_002148a8 and FUN_00215670 both start a `uint *` at +0xD0 and step it
    // *before* the first slot, so slot n's bit lives in word `(n >> 5) + 1` --
    // +0xD4 for slots 0..31, up to +0xF0 for slots 224..255. FUN_00215e48
    // clears eight words from +0xD0 down, so it clears +0xD0 (which no slot
    // uses) and misses +0xF0 (which slots 224..255 do). Both halves are
    // reproduced here rather than tidied, because the seam is the behaviour: a
    // slot 224 or above stays flagged for the rest of the scene once hit.
    //
    // A second seam sits on top of it. +0xF0 and +0x100 are also where
    // FUN_002148a8 caches last frame's blade endpoints, so on the real machine
    // the word slots 224..255 test is the float bits of that cached X. The port
    // keeps the two as separate members; s01_e024 never fills the pool past
    // slot 29, so nothing can observe the difference.
    std::array<std::uint32_t, 9> alreadyHitD0{};

    // +0xF0 and +0x100: last frame's interpolated blade endpoints, in the
    // blade's own local space. FUN_002148a8 writes them every frame it runs and
    // reads them back on the next one -- they are what makes the test a sweep
    // rather than an instant. +0x06 bit 0x40 marks them as valid.
    std::array<float, 3> sweptPreviousAf0{};
    std::array<float, 3> sweptPreviousB100{};

    // +0x110..+0x120: the volume the hit tests measure against, which is *not*
    // +0x54/+0x58 even though FUN_00229ef0 fills both from the same numbers.
    // +0x110..+0x118 is a centre offset (zero on everything in s01_e024),
    // +0x11C the horizontal radius and +0x120 the height above +0x28.
    std::array<float, 3> hitVolumeOffset110{};
    float hitVolumeRadius11c = 0.15f;
    float hitVolumeHeight120 = 0.8f;

    // +0x124: the half-angle of the victim's guard arc, in radians. Zero means
    // "no guard", which is every enemy in s01_e024; a non-zero value makes
    // FUN_00216140 compare the hit direction against +0x5C and negate the
    // damage when the blow lands inside the arc.
    float guardArc124 = 0.0f;
    // +0x128: maximum hit points, the denominator of the HP bar.
    std::uint16_t maxHitPoints128 = 0;
    // +0x12E: defence, subtracted from the attacker's scaled +0x12C. The
    // difference is floored at 1, so a hit always costs at least one point.
    std::uint16_t defence12e = 0;
    // +0x130: the placement record's id byte for a spawned prop. Script opcode
    // 0xB7 also writes it outright, which is how s01_e012's init tags its cast.
    std::int16_t recordId130 = -1;
    // +0x132: the object record's +0x09, copied by FUN_0025E7C0. A non-zero
    // value is what makes it raise +0x02 bit 0x100 beside it; nothing else in
    // the port reads either yet.
    std::uint8_t objectByte132 = 0;
    std::uint16_t staggerTimer12a = 0;       // +0x12A: hit points the +0xBE drain eats into.
    // +0x192: the pool slot of the entity this one is *attached to*, -1 when it
    // stands on its own. FUN_00229c40 seeds it to 0xFFFF for everything it
    // builds. FUN_0020cdc0 branches on it to build the world matrix, FUN_0020dc88
    // walks it to the root of an attachment chain, and FUN_00252a18 requires it
    // negative -- so "interactable" really means "not attached to anything".
    std::int16_t parentSlot192 = -1;
    // +0x194: which of the parent's bones to ride, as a *signed byte*. Negative
    // means follow the bone's position only, keeping this entity's own facing
    // (FUN_0020cdc0's middle branch); non-negative means inherit the whole bone
    // matrix. Only meaningful when +0x192 names a parent.
    std::int8_t attachBone194 = 0;
    // +0x195: the DAT_00343888 light slot this entity owns, -1 when it has
    // none. FUN_00256130 allocates one with FUN_00266050 when it spawns the
    // sword blade and FUN_002d21b8 drives the slot's position and colour from
    // there; nothing releases it explicitly, because the slot's radius is what
    // frees it and FUN_002d21b8 never zeroes that.
    std::int8_t lightSlot195 = -1;
    // +0x12C: attack power, the value FUN_00215670 subtracts the defender's
    // +0x12E from to get the damage a hit deals. FUN_00251dc0 fills it from the
    // party stat table (DAT_0034368F), which the port does not load, so it sits
    // at zero -- but the spawn paths copy it onto the effect entity that carries
    // the hit, so it is modelled rather than dropped.
    std::uint16_t attackPower12c = 0;
    // +0x133: a signed depth bias, copied from descriptor +0x02 by
    // FUN_00229c40:75. FUN_0020f510 scales it by DAT_003520a0 (0.08) and adds it
    // to the view depth before keying the GS z, so an effect descriptor carrying
    // the usual -12 pulls its sprite very nearly a whole unit toward the camera
    // without moving it on screen. Nothing else reads it.
    std::int8_t depthBias133 = 0;
    std::uint8_t fadeLevel134 = 0;           // +0x134: FUN_0023a568's fade-out level.
    std::uint32_t fadeColor138 = 0;          // +0x138: packed RGB ramp, 0x00FFFFFF when fully in.

    // +0x198: one field, meaning per type. Type 0x3A reads it as an event flag
    // id (the placement record's param + 0x400) -- see
    // analyzed/actor_behaviors/type_0x3A_treasure_chest.c -- and type 0x62 reads
    // it as the number of companion clones to spawn. Object register 0x38 writes
    // it, which is how s01_e024's script tells its enemy to bring five friends.
    std::uint32_t eventFlagId198 = 0;
    // +0x198 on an *effect* entity is the four attack bytes FUN_00216078
    // copied out of SCR.BIN resource 0xBE, packed little-endian the way the
    // original stores them. FUN_00256130 fills it when it spawns the sword
    // blade and FUN_002148a8 is the only reader; resource::HitParameters
    // unpacks it. Same halfword as eventFlagId198 in the original -- a blade is
    // never a chest and never an interaction candidate, so the three uses
    // cannot overlap.
    std::uint32_t hitParameters198 = 0;
    // +0x198 doubles as the player's interaction target: FUN_00252828 writes
    // the candidate there. Kept apart from eventFlagId198 because the port
    // stores a slot index, not a pointer, and the two uses never overlap -- the
    // chest is never the one interacting.
    std::int32_t interactTarget198 = -1;
    // +0x198 a third time, still on the lead player: whatever the current
    // action state has spawned, as a pool slot. State 0x1C (FUN_00256130) puts
    // the sword blade here and state 0x1D (FUN_002562b0) puts the magic
    // projectile here; the two states are exclusive, so one field covers both.
    //
    // The original stores it in the same word the interaction candidate uses
    // and does not clear the one before writing the other -- it re-reads the
    // word through a type test (`*effect == 0x42`) instead, which is the only
    // thing keeping a stale interaction target from being mistaken for a blade.
    // That test is reproduced where the slot is consumed, so the two readings
    // are kept in separate fields here the way eventFlagId198 and
    // interactTarget198 are.
    std::int32_t actionEffect198 = -1;
    // +0x19C on the lead, the second half of class 4's magic (state 0x21):
    // +0x198 holds the type 0x51 hand prop and this the type 0x52 projectile
    // it throws. The original stores a pointer and tests it against zero; -1
    // is that null.
    std::int32_t actionEffect19c = -1;

    // The party's own weapon props and projectiles, types 0x4E..0x56, spawned
    // by FUN_00256BB8 and states 0x1E..0x23 for the characters who are not
    // Orphen. See original_party_weapons.h. Each is a separate reading of the
    // same offsets, kept apart the way every other +0x198 alias is.
    //
    // Type 0x4F, Sephy's orb (FUN_002d06b0 / FUN_002d07d0):
    std::int32_t orbOwner198 = -1;         // +0x198: the caster, as a pool slot
    // Type 0x11E, the guard marker FUN_002F1420 hangs on a guarding enemy:
    // +0x198 the enemy (a pointer in the original, a pool slot here) and
    // +0x19C the ticks before it may drop, 0x3C0 at spawn.
    std::int32_t guardMarkerOwner198 = -1;
    std::int32_t guardMarkerTicks19c = 0;
    std::int32_t orbTarget19c = -1;        // +0x19C: FUN_002d2ca8's pick, never read
    std::int32_t orbWord1a0 = 0;           // +0x1A0: 0x2580, never read
    float orbSpeed1a4 = 0.0f;              // +0x1A4: DAT_003545f0, units per tick
    std::int16_t orbOwnerState1a8 = 0;     // +0x1A8: the caster's +0x60 at the spawn
    std::uint32_t hitParameters1aa = 0;    // +0x1AA: FUN_00216078(caster, 1)
    // Type 0x52, class 4's thrown projectile (FUN_002d0a30):
    float throwSpeed19c = 0.0f;            // +0x19C: current speed, per 1/8 tick
    float throwDecel1a0 = 0.0f;            // +0x1A0: uGpffffa6a0
    std::int16_t throwCaster130 = 0;       // +0x130: the caster's pool slot
    // Type 0x56, class 5's drifting projectile (FUN_002d0c00):
    std::int32_t driftTarget19c = -1;      // +0x19C: FUN_002d2ca8's pick
    float driftSpeed1a0 = 0.0f;            // +0x1A0: (rand % 10 + 5) / 1000 / 32
    float driftHeading1a4 = 0.0f;          // +0x1A4: the heading being turned toward
    float driftBobPhase1a8 = 0.0f;         // +0x1A8: the vertical bob's phase
    std::uint16_t interactParam1b8 = 0;      // +0x1B8: ticks the lead stays unhittable (+0x04 bit 0x10).
    // +0x1B0 / +0x1A4 / +0x1A8 on the **lead player**, written by FUN_00251ED8's
    // hit reaction and read by the three state handlers it hands the frame to.
    // +0x1B0 is the knockback speed FUN_002555D8 bleeds off by DAT_00352980 a
    // frame; the other two are where FUN_002555A8 parks the scale and the height
    // it flattens to zero, so it can put them back. Other types overlay the same
    // three words with their own fields -- see the type-specific blocks below --
    // and none of them ever runs these handlers.
    //
    // +0x1B0 is also the climbing speed in states 3..5, and it is one word: a
    // hit taken on a wall goes to the knockback without rewriting it, so the
    // body is thrown at climbing speed. Hence one field under a neutral name.
    float playerSpeed1b0 = 0.0f;
    float playerSavedScaleZ1a4 = 1.0f;
    float playerSavedHeight1a8 = 0.0f;
    // The rest of the lead's climbing block -- FUN_00252DE0 fills it and states
    // 3..5 (FUN_002537A0, FUN_00253BE8, FUN_002540D0) read it. The original
    // overlays +0x1A4 / +0x1A8 with the flatten's two words above; no state
    // reads one after the other has written it, so they are kept apart here.
    float climbTurnRate1a0 = 0.0f;       // +0x1A0: how fast +0x1A4 swings round a corner
    float climbHeading1a4 = 0.0f;        // +0x1A4: the camera's heading, eased to the face's
    float climbSavedStepDown1a8 = 0.0f;  // +0x1A8: +0x7C, parked while climbing over the lip
    float climbStartGround1ac = 0.0f;    // +0x1AC: +0x4C when the climb began
    std::int16_t climbFace1b4 = -1;      // +0x1B4: the primitive being climbed
    // +0x1BA: FUN_00252658's steep-slope slide counter. FUN_00256BB8 and
    // FUN_00252DE0 both refuse the pad on it.
    std::uint8_t slopeSlide1ba = 0;
    // +0x1A0 on types 0x66/0x67, the ice spikes: how fast the shards rise.
    float spikeRise1a0 = 0.0f;
    float slopeSlideHeight1a0 = 0.0f;    // +0x1A0: +0x28 on the last slide frame
    std::uint16_t effectTimer19c = 0;        // +0x19C: type 0x3A one-shot effect timer.
    // +0x19C on the *lead player*: the entity holding the item a chest just
    // gave up, as a pool slot rather than the original's pointer. Zero means
    // there is none, which is what routes the chest cutscene's state 0x0F
    // straight to 0x12 instead of through the item display.
    std::int32_t itemEntity19c = 0;
    std::uint8_t effectActive19e = 0;        // +0x19E: that timer's enable.

    // +0x19C on the party's seventh member, type 0x16 (party slot 6, flag
    // 0x507): a pointer to whichever entity is party class 1, type 3. The two
    // are tied elsewhere too -- FUN_002589c0 clears 0x507 whenever it releases
    // slot 1. Opcode 0xB0 re-aims it when a lead swap moves type 3 in or out
    // of slot 0. The port stores the pool slot; -1 is the original's null.
    // original_leki.cpp follows it.
    std::int16_t class1Slot19c = -1;

    // Type 0x62's own block, all written by FUN_002cd210 and read by its states.
    std::int32_t targetIndex19c = 0;         // +0x19C: pool index of the chase target.
    std::int32_t targetSlot1a0 = -1;         // +0x1A0: that target, resolved.
    // +0x1A0 again, under the party reading: the type this entity had before
    // opcode 0xAC made it a type 0x37 follower, which FUN_002589c0 restores when
    // the slot is released. Held separately from targetSlot1a0 rather than
    // aliased, the same way eventFlagId198 and interactTarget198 are -- an
    // entity is never both a party follower and a type 0x62 enemy.
    std::int16_t partyOriginalType1a0 = 0;

    // The *battle enemy* block: types 0x80, 0x8A and the twenty-eight others
    // whose behaviour is a preamble plus a dispatch on +0x60. See
    // ported/entity/original_battle_enemy.h.
    //
    // +0x198 is what FUN_0023f8b8 handed back, which is the battle actor record
    // **plus 0x0C** -- not the record itself. Every read the enemy makes off it
    // is therefore biased: +0x198 + 2 is the record's +0x0E pending action,
    // + 3 is +0x0F, + 0x20 is the +0x2C target and + 0x2C is the +0x38 flag
    // word. The port stores the record's own offset in the encounter blob and
    // does the bias in ActorEnvironment::battleActorRecord, so the field is
    // spelled as a plain record index; -1 is the original's unbound case, where
    // FUN_0023f8b8 returns the scratch at DAT_0031D178 rather than null.
    std::int32_t battleActorRecord198 = -1;
    // Port bookkeeping with no field behind it. FUN_0025EB48 stamps a group-2
    // battle placement's +0x95, and the enemy's own state 0 then binds it with
    // FUN_0023F8B8. Most enemy types have no ported state 0, so the actor loop
    // stands in for it: on the first tick this is set and +0x198 is still -1,
    // it binds. Doing it at the spawn instead was wrong for an entity parked
    // there by FUN_00244B40 -- its state 0 does not run until it is woken.
    bool deferredBattleBind = false;
    // +0x19C: the facing the enemy is turning *toward*. State 0 seeds it with
    // the placement's own +0x5C and the idle default (FUN_0027f5c0) re-aims it
    // at the target -- pool slot 0, the player, when there is none.
    float battleDesiredFacing19c = 0.0f;
    // +0x1A0. The two types read this word as different things, and the
    // original can overlay them because a pool slot is a pointer there: type
    // 0x80 parks a plain reach -- 40.0 to close, 60.0 to strike, 30.0 to back
    // off -- and type 0x8A parks the *target*, which 0x80 keeps at +0x1A4
    // instead. The port cannot overlay a float on an index, so both names
    // exist and each type touches only its own.
    float enemyReach1a0 = 0.0f;
    std::int32_t enemyTargetSlot1a0 = -1;
    std::int32_t enemyTargetSlot1a4 = -1;
    // +0x1A4 and +0x1A8 on type 0x8A: the two effect entities an attack links
    // to itself -- the bite volume FUN_002ec920 spawns and the spit
    // FUN_002ecc68 does. Neither is spawned yet, so both stay -1 and the state
    // handlers take their "nothing in flight" branch, which is the branch the
    // original takes between attacks too.
    std::int32_t enemyAttackLink1a4 = -1;
    std::int32_t enemyAttackLink1a8 = -1;
    // +0x1AC on type 0x8A, where type 0x80 keeps the second control point of
    // its X arc -- the same word, two owners, kept apart here for the same
    // reason the pair above is. FUN_0028b740 stamps 2 on a Maneater that grew
    // where a spit landed, and its state 5 reads bit 0 back to decide whether
    // the corpse releases its record. Nothing in the port writes it yet.
    std::uint8_t enemySpawnFlag1ac = 0;
    // +0x1A8..+0x1C8 on type 0x80: three quadratic Bezier control points, one
    // array per axis, that FUN_0023a990 walks to carry a leaping enemy from
    // where it stood to a point two units past its target. +0x1CC accumulates
    // ticks and +0x62 is the total the ratio is taken against, so the leap
    // lasts exactly the travel time FUN_0023a6d0 costed when the order landed.
    std::array<float, 3> enemyArcX1a8{};
    std::array<float, 3> enemyArcZ1b4{};
    std::array<float, 3> enemyArcY1c0{};
    float enemyArcProgress1cc = 0.0f;
    // +0x1D0: FUN_00280850's wobble phase in degrees, swept 25 per frame and
    // wrapped from 60 back to -40. Type 0x80 only.
    float enemyWobblePhase1d0 = 0.0f;

    // Type 0x8B's own reading of the same five words, kept apart from the two
    // above for the reason the comment on +0x1A0 gives: the original overlays
    // them and an entity is never two of these types at once.
    //
    //   +0x1A0  a speed, not a reach. Every state that moves reads it as
    //           `(speed + record +0x1A) * frameTicks / 32000`, and both places
    //           that set it write 10.0.
    //   +0x1A4  state 9's hold, in ticks, seeded from FUN_0023EC80 << 5.
    //   +0x1A8  bit 0 is "I was airborne last frame" -- the wrapper keys the
    //           landing cue 0x10C off its falling edge -- and bit 1 is "I am
    //           being carried", raised by state 11 when the grab lands.
    //   +0x1AA  state 11's carry timer, 0..0x319C, whose hundredths are also
    //           the fade level +0x134 the carried body dissolves with.
    //   +0x1AC  what it is aimed at, as a pool slot.
    float enemy8bSpeed1a0 = 0.0f;
    std::uint16_t enemy8bHoldTimer1a4 = 0;
    std::uint16_t enemy8bFlags1a8 = 0;
    std::uint16_t enemy8bCarryTimer1aa = 0;
    std::int32_t enemy8bTargetSlot1ac = -1;

    // Types 0x7C and 0x7D, s14_e005's flock and the thing that hovers over it.
    // See ported/entity/original_flock_enemies.h. Their own reading of the
    // same words, kept apart for the reason the comment on +0x1A0 gives.
    //
    //   +0x1A0  a speed, read as `(speed [+ record +0x1A]) * ticks / 32000`
    //   +0x1A4  what an attack is aimed at, as a pool slot
    //   +0x1A8  0x7C: the flock's leader, as a pool slot -- the leader's own
    //           slot once it is the leader, -1 for the original's null.
    //           0x7D: the strafe phase in radians, a float in the same word
    //   +0x1AC  0x7C: bit 0 leader, bit 1 follower, bit 2 "has splashed".
    //           0x7D: the attack state's phase, 0..3
    //   +0x1AE  0x7C state 9's bit 0, "still fading in"
    //   +0x1B0..+0x1D0  three quadratic Bezier control points, one array per
    //           axis, and +0x1D4 the ticks walked along them
    float flockSpeed1a0 = 0.0f;
    std::int32_t flockTarget1a4 = -1;
    std::int32_t flockLeader1a8 = -1;
    float flockPhase1a8 = 0.0f;
    std::uint8_t flockFlags1ac = 0;
    std::uint16_t flockFlags1ae = 0;
    std::array<float, 3> flockArcX1b0{};
    std::array<float, 3> flockArcZ1bc{};
    std::array<float, 3> flockArcY1c8{};
    float flockArcProgress1d4 = 0.0f;
    // Type 0x10A, one of the eight drops 0x7D's state 3 rains on its victim
    // (FUN_002E9FD8 / FUN_002E9EA0): the same three-axis arc at +0x198, +0x1A4
    // and +0x1B0, and +0x1C0 the ticks walked. +0x1BC is written 1.0 and never
    // read.
    std::array<float, 3> dropArcX198{};
    std::array<float, 3> dropArcZ1a4{};
    std::array<float, 3> dropArcY1b0{};
    float dropProgress1c0 = 0.0f;

    // Type 0xA5 and its two effects (original_charger.h).
    float chargerSpeed1a0 = 0.0f;
    std::int32_t chargerTarget1a4 = -1;       // +0x1A4: the spell's target, as a pool slot
    std::uint16_t chargerDustTimer1a8 = 0;
    // Type 0x116: three Bezier control points per axis, the ticks walked, the
    // tilt it takes when it leaves, the size pulse and the phase.
    std::array<float, 3> chargerShotX19c{};
    std::array<float, 3> chargerShotZ1a8{};
    std::array<float, 3> chargerShotY1b4{};
    float chargerShotTicks1c0 = 0.0f;
    float chargerShotTilt1c4 = 0.0f;
    float chargerShotPulse1c8 = 0.0f;
    std::uint8_t chargerShotPhase1cc = 0;
    // Type 0x121: its whole life in ticks, and which of three puffs it is.
    std::int16_t chargerDustLife198 = 0;
    std::int8_t chargerDustKind19a = 0;

    // Type 0x85 and its two effects (original_leaper.h).
    std::int32_t leaperTarget19c = -1;        // +0x19C: whoever it is after, as a pool slot
    float leaperAim1a0 = 0.0f;                // +0x1A0: the facing it turns toward
    float leaperWord1a4 = 0.0f;               // +0x1A4: 0.03 from its first frame, never read
    float leaperHomeX1a8 = 0.0f;              // +0x1A8/+0x1AC: where it goes back to
    float leaperHomeZ1ac = 0.0f;
    float leaperGoalX1b0 = 0.0f;              // +0x1B0/+0x1B4: where it is going now
    float leaperGoalZ1b4 = 0.0f;
    std::int16_t leaperGuardTicks1b8 = 0;
    std::uint8_t leaperClosing1ba = 0;        // +0x1BA: on its way to bite
    // Type 0x1B8, the ice burst: its reach and its light.
    float iceBurstReach198 = 0.0f;
    std::int16_t iceBurstLight1a4 = 0;
    // Type 0x1B9, the shot.
    float leaperShotSpeed19c = 0.0f;          // +0x19C: units per tick
    float leaperShotPitch1a0 = 0.0f;

    // Type 0x99 and its bones, 0xC7..0xD1 (original_boneman.h). Goal and
    // position triples are (x, z, height), as everywhere in the port.
    std::int32_t bonemanTarget19c = -1;       // +0x19C: whoever it is after; on a bone, its body
    std::array<float, 3> bonemanGoal1a8{}; // +0x1A8/AC/B0: where a bone belongs
    float bonemanGoalRoll1b4 = 0.0f;          // +0x1B4: a bone's roll, laid over model bone 0
    float bonemanHeadPitch1b8 = 0.0f;         // +0x1B8: the thrown head's climb
    float bonemanAim1bc = 0.0f;               // +0x1BC: the facing it turns toward
    float bonemanPitch1c0 = 0.0f;             // +0x1C0: a bone's climb on the way home
    float bonemanSpeed1c4 = 0.0f;
    std::int16_t bonemanTimer1c8 = 0;
    // +0x1CA..+0x1D4: the slot of each of the eleven bones, 0 for none. On a
    // bone the first byte is the skeleton that threw it.
    std::array<std::uint8_t, 11> bonemanBones1ca{};
    std::uint8_t bonemanReturning1d5 = 0;     // +0x1D5: the thrown head is on its way back

    // Type 0x192 as a swarm's rider (original_bug_swarm.h). +0x19A, its own
    // slot, is cursorTarget19a: that is what tells a rider from a cursor.
    std::array<float, 3> riderStep1a0{};      // +0x1A0/4/8: x, z, height per tick
    std::uint32_t riderPath1b8 = 0;           // +0x1B8: the path record
    std::int32_t riderLap1bc = 0;             // +0x1BC: its lap, in ticks
    std::int32_t riderTicks1c0 = 0;           // +0x1C0: ticks into the lap
    std::uint32_t riderDusted1c4 = 0;         // +0x1C4: contacts, up to ten
    std::uint16_t riderFuse1c8 = 0;           // +0x1C8: how long the target stays dusted
    std::int32_t riderRecord1cc = -1;         // +0x1CC: the actor record
    // Types 0x87 and 0x86, one of a swarm.
    float bugSpeed19c = 0.0f;
    float bugWobble1a0 = 0.0f;
    std::uint16_t bugTimer1a4 = 0;
    std::int16_t bugRider1a6 = -1;            // +0x1A6: the rider's slot
    std::int32_t bugRecord1a8 = -1;           // +0x1A8 (+0x1AC on a 0x86): the actor record
    std::uint16_t runnerCooldown1a8 = 0;      // Type 0x86 +0x1A8: ticks before it may touch

    // Type 0x5F, a pendulum (original_pendulum.h). +0x198 and +0x19C are the
    // script's: the limit and the pull, in 100000ths of a radian.
    std::int32_t scriptDword19c = 0;          // +0x19C: object register 0x39
    std::uint32_t pendulumRecord1b8 = 0;      // +0x1B8: attack record, a blob offset
    float pendulumLimit1bc = 0.0f;            // +0x1BC: the fastest it may swing
    float pendulumSpeed1c0 = 0.0f;            // +0x1C0
    float pendulumPull1c4 = 0.0f;             // +0x1C4: speed gained a frame
    float pendulumLastSide1c8 = 0.0f;         // +0x1C8: the roll when it last whooshed
    std::int8_t pendulumCooldown1cc = 0;      // +0x1CC: frames until it can hit again

    // Type 0x60, a crusher (original_crusher.h). +0x198, +0x19C and +0x1A0 are
    // the script's timings.
    std::int32_t scriptDword1a0 = 0;          // +0x1A0: object register 0x3A
    std::uint32_t crusherRecord1a4 = 0;       // +0x1A4: attack record, a blob offset
    float crusherHome1a8 = 0.0f;              // +0x1A8: the height it drops from

    // Type 0x61, a trap's dart (original_dart.h).
    float dartSpeed1a8 = 0.0f;                // +0x1A8
    std::uint32_t dartRecord1ac = 0;          // +0x1AC: attack record, a blob offset

    // Type 0x6C, the brazier: the ten flames round it, 0 for none.
    std::array<std::uint8_t, 10> brazierFlames19a{};

    // Types 0x127 / 0x143 / 0x144, the three shield barriers, at +0x19C and
    // +0x1A0. Both are plain one-shot latches in LAB_002DE0B8: +0x19C is "I am
    // up" -- raised when the rise animation ends, cleared when the drop cue has
    // played -- and +0x1A0 is "I have already keyed the cue for this half".
    std::int32_t barrierRaised19c = 0;
    std::int32_t barrierCued1a0 = 0;

    // Type 0x7F's block, the giant crab. See ported/entity/original_crab_boss.h.
    // Held apart from the 0x80/0x8A words above for the same reason every other
    // per-type overlay is: the original reuses the storage and an entity is
    // never two of these things at once.
    //
    // +0x1A0 is a *speed* here -- 50.0 while it walks, 20.0 while it carries --
    // where type 0x80 keeps a reach and 0x8A a target.
    float crabSpeed1a0 = 0.0f;
    // +0x1A4: state 11's beat counter, 0..3. The finale times each of its four
    // beats on +0x62 and steps this when one runs out.
    std::uint8_t crabFinaleBeat1a4 = 0;
    // +0x1A8: the entity it is aimed at, as a pool slot. State 3 parks pool
    // slot 0 there outright.
    std::int32_t crabTarget1a8 = -1;
    // +0x1AC..+0x1B4 and +0x1B8: the three victims the crab is holding, as pool
    // slots, and the cursor into them. FUN_0027ed58 walks all three every frame
    // and drops one the moment its clip says so.
    std::array<std::int32_t, 3> crabHeld1ac{{-1, -1, -1}};
    // Signed: state 4 parks 0xFF in it to mean "nothing in the claw", and its
    // own `cVar1 < 0` test is what ends the grab.
    std::int8_t crabHeldCursor1b8 = 0;
    // +0x1B9: state 4's sub-phase -- 0 wait for the rock to settle, 2 turn to
    // it, 3 close on it, 4 lift it, 5 throw it.
    std::uint8_t crabGrabPhase1b9 = 0;
    // +0x1BA: the splash cue's own countdown, reloaded to 0x140 each time it
    // fires. FUN_0027ce48 only runs it while the crab is below -2.0 in Y, which
    // is what makes the splashes stop when it climbs out of the water.
    std::uint16_t crabSplashTimer1ba = 0;
    // +0x1BC: how many of state 5's three stamps have gone.
    std::uint8_t crabStampCount1bc = 0;
    // +0x1BD: 0, 1 or 2 -- how far through its two damage thresholds the crab
    // is. FUN_0027ccd0 raises it and blows off a leg each time.
    std::uint8_t crabDamageStage1bd = 0;
    // +0x1C0: the pool slot of the entity tagged 12, half of the pair state 13
    // throws. That entity's own +0x198 names the other half.
    std::int32_t crabPartner1c0 = -1;
    // +0x1C4 / +0x1C5: FUN_0027c7b8's cursor into the move rotation, and which
    // rotation to read -- 0 is the seven-move opening table at DAT_00325910,
    // 1 the five-move DAT_00325920, anything else the three-move DAT_003552A0.
    // The damage reaction toggles bit 0 of +0x1C5 every time a threshold falls.
    std::uint8_t crabIdleCursor1c4 = 0;
    std::int8_t crabPhase1c5 = 0;
    // +0x1C6: FUN_0023a9d0's answer for the hit that just landed -- which
    // flinch to play.
    std::int16_t crabHitReaction1c6 = 0;
    // +0x1C8: damage accumulated toward the next threshold, which is 0.3 of
    // maximum hit points.
    std::int16_t crabDamageAccum1c8 = 0;
    // +0x1CA: invulnerability after a hit, 0x1900 ticks, and while it runs
    // +0x138 is held at 0x14C8 so the body flashes.
    std::uint16_t crabFlinchTimer1ca = 0;
    // +0x1CC: state 13's carry timer.
    std::uint16_t crabTimer1cc = 0;
    std::uint8_t crabByte1ce = 0;
    // +0x1CF: state 8 walks *backwards* to its station when it is already past
    // it, and this is the flag that puts a half turn between the facing and the
    // heading it moves along.
    std::uint8_t crabBackwards1cf = 0;
    // +0x1D0: state 13's sub-phase, 0..4. Also read by the wrapper's camera
    // helper, which is why the throw can drive the camera without the state
    // owning it.
    std::uint8_t crabSubPhase1d0 = 0;

    // ------------------------------------------------------ type 0x10B's block
    //
    // The rock state 4 picks up and throws, and the rubble FUN_0027E118 drops
    // into the water. FUN_002EA238 is its behaviour and +0x60 is a five-way
    // state of its own: 0 fall, 1 slide, 2 settle, 4 sink, 6 in flight.
    //
    // In flight it is the same shape as the 0x80's leap -- three quadratic
    // Bezier control points and the tick count the walk along them is taken
    // against -- at its own offsets, with +0x94 as the "arc is built" latch.
    std::int32_t rockOwner198 = -1;
    std::int32_t rockAttack19c = -1;
    std::array<float, 3> rockArcX1a0{};
    std::array<float, 3> rockArcZ1ac{};
    std::array<float, 3> rockArcY1b8{};
    float rockFlightTicks1c4 = 0.0f;

    // ------------------------------------------------------ type 0x7E's block
    //
    // The swarm the crab's corpse lets out. See
    // ported/entity/original_swarm_crab.h.
    //
    // +0x3C/+0x40 are a wander mark here, not the velocity pair FUN_00256AB0
    // publishes for the lead -- a 0x7E is never the player, so the two never
    // coexist.
    float swarmMarkX3c = 0.0f;
    float swarmMarkZ40 = 0.0f;
    // +0x1A0: its walk speed, rolled 10..29 for each leg of the wander and set
    // to a flat 20 or 30 for the mark correction and the leap.
    float swarmSpeed1a0 = 0.0f;
    // +0x1A4..+0x1C4: the leap's three quadratic Bezier control points, one
    // array per axis -- the same shape as type 0x80's, four bytes lower.
    std::array<float, 3> swarmArcX1a4{};
    std::array<float, 3> swarmArcZ1b0{};
    std::array<float, 3> swarmArcY1bc{};
    // +0x1C8: the pool slot the leap is aimed at, as a signed byte. Its own
    // state 6 zeroes it on the way in, so it is always the player.
    std::int8_t swarmVictim1c8 = 0;

    // Type 0x95's block, the s14_e002 mast boss (original_mast_boss.h). It
    // overlaps the crab's and the swarm's the same way those overlap each
    // other; an entity is never two of them at once. Everything the boss needs
    // beyond these five bytes lives in its own 0x5B8 work block rather than on
    // the entity, because the original allocates one from the script arena in
    // state 0 and reaches it through DAT_00355DB8.
    float mastSpawnFacing19c = 0.0f;     // +0x19C: +0x5C as state 0 found it.
    float mastTurnRate1a0 = 0.0f;        // +0x1A0: orbit rate, per 32000 ticks.
    float mastOrbitAngle1a4 = 0.0f;      // +0x1A4: where it is round the mast.
    float mastOrbitRadius1a8 = 0.0f;     // +0x1A8: how far out.
    std::uint16_t mastMoveTicks1ac = 0;  // +0x1AC: the move's full length.
    std::uint8_t mastPhase1b0 = 0;       // +0x1B0: sub-phase inside a move.
    std::uint8_t mastMoveCursor1ae = 0;  // +0x1AE: cursor into DAT_00325E28.
    std::uint8_t mastByte1af = 0;        // +0x1AF: cleared by state 0.
    std::uint8_t mastFlag1b1 = 0;        // +0x1B1: FUN_0029DED8 picks its arm on it.
    std::uint8_t mastFlag1b2 = 0;        // +0x1B2: gates the damage-bar arm.
    float mastBonePitch1b4 = 0.0f;       // +0x1B4: the body's pitch lag.
    float mastBoneYaw1b8 = 0.0f;         // +0x1B8: the body's yaw lag.
    std::uint16_t mastFlashTimer1bc = 0; // +0x1BC: the hit tint, stepped by FUN_0029CCB8.
    std::uint8_t mastSmashStage1be = 0;  // +0x1BE: which mast section state 10 has taken.
    std::uint8_t mastSwoopStage1bf = 0;  // +0x1BF: how many of states 8/9 have run.
    std::uint8_t mastInWater1c0 = 0;     // +0x1C0: below the water line last frame.
    std::uint8_t mastMirror1c1 = 0;      // +0x1C1: 0 = state 3's turn, 1 = state 4's.
    std::uint8_t mastCueLatch1c2 = 0;    // +0x1C2: one-shot for the pass's cue.
    std::int32_t mastChild1c4 = -1;      // +0x1C4: the effect entity a move owns.
    std::uint16_t mastSubTimer1c8 = 0;   // +0x1C8: the pass's own sub-timer.

    // Type 0x96's block, the s14_e024 corridor boss (original_corridor_boss.h),
    // and its effects. +0x19C (his spawn facing) and +0x1A4 (the last ring he
    // threw) are written and never read, so they are not kept.
    float corridorSpeed1a0 = 0.0f;               // +0x1A0: per 32000 ticks.
    std::uint8_t corridorRings1ac = 0;           // +0x1AC: great-wave rings thrown.
    std::uint16_t corridorRingTimer1ae = 0;      // +0x1AE: ticks to the next ring.
    std::uint16_t corridorRingEvery1b0 = 0;      // +0x1B0: what it reloads with.
    std::uint16_t corridorGlow1b2 = 0;           // +0x1B2: the burst light's clock.
    std::uint16_t corridorFadeSpan1b4 = 0;       // +0x1B4: the death fade's length.
    std::uint8_t corridorPhase1b7 = 0;           // +0x1B7: step inside a state.
    std::uint8_t corridorOpened1b8 = 0;          // +0x1B8: the opening has been played.
    std::uint16_t corridorFlash1bc = 0;          // +0x1BC: hit tint ticks left.
    std::uint8_t corridorVulnerable1c0 = 0;      // +0x1C0: a blow would count.
    std::int16_t corridorLinks198 = 0;           // Type 0x1EC +0x198: pieces still to come.

    // Type 0x9C's block, the s14_e027 boss (original_quaris_boss.h), and the
    // rubble round it. +0x19C (its spawn facing) is written and never read.
    float quarisSpeed1a0 = 0.0f;              // +0x1A0: round the shaft; a pass's climb.
    float quarisLift1a4 = 0.0f;               // +0x1A4: up or down, per 32000 ticks.
    float quarisAngle1a8 = 0.0f;              // +0x1A8: where on the circle it is.
    std::uint8_t quarisMove1ac = 0;           // +0x1AC: step in the move list.
    std::uint16_t quarisVolleyTimer1ae = 0;   // +0x1AE: ticks to the next volley.
    std::uint16_t quarisReload1b0 = 0;        // +0x1B0: what it reloads with.
    std::uint16_t quarisShotTimer1b2 = 0;     // +0x1B2: ticks to the next shot.
    std::int16_t quarisDeath1b8 = 0;          // +0x1B8: step of the death.
    std::uint16_t quarisFlash1bc = 0;         // +0x1BC: hit tint ticks left.
    std::uint8_t quarisStarted1bf = 0;        // +0x1BF: the state has set itself up.
    float quarisPitch1c0 = 0.0f;              // +0x1C0: what +0x154 eases to.
    std::uint8_t quarisVolley1c4 = 0;         // +0x1C4: a volley is running.
    std::uint8_t quarisKind1c5 = 0;           // +0x1C5: which arms.
    std::uint8_t quarisShots1c6 = 0;          // +0x1C6: fired so far.
    std::uint8_t quarisShotLimit1c7 = 0;      // +0x1C7
    std::uint8_t quarisAtPlayer1c8 = 0;       // +0x1C8: 1 = at him, 0 = at rubble.
    std::int16_t quarisRise198 = 0;           // Rubble +0x198: how fast it rises.
    std::int16_t quarisAcross19c = 0;         // Broken rubble +0x19C: how fast it spreads.
    std::int32_t quarisLife19c = 0;           // Targetable rubble +0x19C: ticks left.
    float waveBase198 = 0.0f;                    // Types 0x12C/0x12D +0x198.
    float waveLife19c = 0.0f;                    // Type 0x12D +0x19C: life at spawn.
    std::uint16_t waveTimer19c = 0;              // Type 0x12C +0x19C: ticks to the next flames.
    std::uint16_t waveEvery19e = 0;              // Type 0x12C +0x19E: what it reloads with.

    // Type 0x93's block, the s14_e004 tentacle monster
    // (original_tentacle_monster.h). Overlaps the crab, swarm and mast blocks
    // the same way they overlap each other.
    std::int16_t tentaclePhase19c = 0;      // +0x19C: the step inside states 2 and 8.
    std::uint8_t tentacleFlags19f = 0;      // +0x19F: bit 0, rising in place -- no turn.
    float tentacleHeading1a4 = 0.0f;        // +0x1A4: state 8's travel heading; state 2's
                                            //         angle to the target.
    float tentacleClimb1ac = 0.0f;          // +0x1AC: height change per tick.
    std::uint32_t tentaclePath1bc = 0;      // +0x1BC: its encounter path record, 0 = none.
    std::uint32_t tentaclePathTicks1c0 = 0; // +0x1C0: how far round the lap, in ticks.

    // Type 0x83's block, the s14_e032 ice cross (original_ice_cross.h). The
    // same overlay again; +0x19C is a pointer in the original, a slot here.
    std::int32_t crossTarget19c = -1;              // +0x19C: who it is aimed at.
    std::array<float, 3> crossHome1a4{};           // +0x1A4/8/AC: spawn x, z, height.
    float crossHeading1b0 = 0.0f;                  // +0x1B0: travel heading.
    float crossAim1b4 = 0.0f;                      // +0x1B4: the heading it turns toward.
    float crossSpeed1b8 = 0.0f;                    // +0x1B8: speed, or spin rate.
    float crossPhase1bc = 0.0f;                    // +0x1BC: bob phase; state 9's pitch.
    std::uint16_t crossTimer1c0 = 0;               // +0x1C0: shot / fade-in timer.
    // Type 0xDC, the shard it fires (FUN_00284ca0).
    float shardSpeed1b8 = 0.0f;                    // +0x1B8: distance per tick.
    float shardPitch1bc = 0.0f;                    // +0x1BC: climb angle.

    // Type 0x63's block, the s03_e003 field monster (original_field_walker.h).
    float walkerSpeed19c = 0.0f;                   // +0x19C: distance per tick.
    float walkerHeading1a0 = 0.0f;                 // +0x1A0: the heading it turns to.
    std::int16_t walkerLure1a4 = 0;                // +0x1A4: FUN_002CDC58's answer.
    std::int16_t walkerCooldown1a6 = 0;            // +0x1A6: ticks until it may attack.
    std::uint8_t walkerTurning1a8 = 0;             // +0x1A8: turning on the spot.

    // Type 0x64's block, the sand worm (original_sand_worm.h).
    float wormHeading19c = 0.0f;                   // +0x19C: the heading it turns to.
    float wormSpeed1a0 = 0.0f;                     // +0x1A0: 200 over 200000 ticks; in the air, per 8.
    float wormHoldHeight1a8 = 0.0f;                // +0x1A8: how far up the player it clings.
    float wormHoldAngle1ac = 0.0f;                 // +0x1AC: which side, off their facing.
    float wormDrag1bc = 0.0f;                      // +0x1BC: what the leap's speed loses.
    std::int16_t wormLure1c0 = 0;                  // +0x1C0: FUN_002CDC58's answer.
    std::int16_t wormCooldown1c2 = 0;              // +0x1C2: ticks until it may attack.

    // Type 0x82's block, the mimic (original_mimic.h).
    float mimicHeading19c = 0.0f;                  // +0x19C: the heading it turns to.
    float mimicSpeed1a0 = 0.0f;                    // +0x1A0: 60, over 200000 ticks.
    float mimicHopHeading1a4 = 0.0f;               // +0x1A4: which way it hops off.
    float mimicOffsetX1a8 = 0.0f;                  // +0x1A8: from the player, while holding on.
    float mimicOffsetZ1ac = 0.0f;                  // +0x1AC
    float mimicOffsetY1b0 = 0.0f;                  // +0x1B0
    std::uint32_t mimicFlags1b4 = 0;               // +0x1B4
    std::uint32_t mimicCounter1b8 = 0;             // +0x1B8: frames held; bit 0 a cue latch.
    std::int16_t mimicInvulnerable1bc = 0;         // +0x1BC: ticks left after a hit.
    std::int16_t mimicLure1be = 0;                 // +0x1BE: FUN_002CDC58's answer.

    // Type 0x8D's block, the s14_e032 grabber (original_grabber.h). +0x1A4 and
    // +0x1A8 are pointers in the original, slots here.
    float grabberAim19c = 0.0f;                    // +0x19C: the facing it turns to.
    float grabberReach1a0 = 0.0f;                  // +0x1A0: 60, 30 or 50, a speed.
    std::int32_t grabberTarget1a4 = -1;            // +0x1A4: its victim.
    std::int32_t grabberHeld1a8 = -1;              // +0x1A8: the victim it is holding.
    std::array<float, 3> grabberArcX1ac{};         // +0x1AC: Bezier, x
    std::array<float, 3> grabberArcZ1b8{};         // +0x1B8: Bezier, z
    std::array<float, 3> grabberArcY1c4{};         // +0x1C4: Bezier, height
    std::int16_t grabberTotal1d0 = 0;              // +0x1D0: the arc's length in ticks.
    // Type 0x115, the sparks its slam throws (FUN_002ed120).
    std::int16_t sparkBlink198 = 0;                // +0x198: blink period, 0 = none.
    std::int16_t sparkBlinkTimer19a = 0;           // +0x19A
    std::int16_t sparkLife19c = 0;                 // +0x19C: the life +0x62 started at.

    // Type 0x89's block, s14_e046's burrower (original_burrower.h). +0x19C is a
    // pointer in the original, a slot here.
    std::int32_t burrowerTarget19c = -1;           // +0x19C: its victim.
    float burrowerAim1a0 = 0.0f;                   // +0x1A0: the facing it turns to.
    float burrowerSpeed1a4 = 0.0f;                 // +0x1A4: 60, 80, 30 or 40.
    float burrowerWeave1a8 = 0.0f;                 // +0x1A8: phase of its side to side.
    std::array<float, 3> burrowerArcX1ac{};        // +0x1AC: Bezier, x
    std::array<float, 3> burrowerArcZ1b8{};        // +0x1B8: Bezier, z
    std::array<float, 3> burrowerArcY1c4{};        // +0x1C4: Bezier, height
    std::int16_t burrowerTotal1d0 = 0;             // +0x1D0: the arc's length in ticks.
    std::uint16_t burrowerDust1d2 = 0;             // +0x1D2: ticks to the next puff.
    std::int8_t burrowerFade1d4 = 0;               // +0x1D4: 1 coming up, -1 going under.
    // Type 0x111, what it spits. Its speed is shotSpeed1a0.
    float spitPitch19c = 0.0f;                     // +0x19C
    float spitHeading1a4 = 0.0f;                   // +0x1A4
    std::uint8_t spitTrail1a8 = 0;                 // +0x1A8: 1 on a piece of the trail.
    std::int16_t spitTimer1aa = 0;                 // +0x1AA: to the next piece; its life.

    // The element objects, types 0x6E..0x72 and 0x74 (original_element_object.h).
    std::int32_t elementTimer198 = 0;              // +0x198: ticks until it fades back.
    std::int16_t elementFade19c = 0;               // +0x19C: fade ramp, 0x319C down.

    // Type 0x1E6, the streak a pass sheds -- the same overlay again, on a
    // different entity. FUN_0029E4F8 stamps the three; FUN_0029E668 is the only
    // thing that ever moves one, because 0x1E6's own dispatch entry is the
    // shared no-op. +0x198 is *a byte* in the original and +0x1A0 is a pointer,
    // which is the pool slot here.
    std::uint8_t mastShedBone198 = 0;    // +0x198: the parent bone it rides.
    std::int32_t mastShedTrail1a4 = -1;  // +0x1A4: its type 0x1B0 trail, or -1.
    // Type 400, the debris FUN_0029E078 throws. Its +0x198 is a plain speed,
    // rolled 20..39, and FUN_0029E3B8 divides it by 32000 ticks.
    std::int16_t mastShardSpeed198 = 0;  // +0x198: units per 32000 ticks.

    // Type 0x28's block. FUN_002d2f40 builds a three-entity rig the first time
    // it runs -- FUN_00265e28(0x27), (0x26) and (0x19) -- parks the three pool
    // slots at +0x198 / +0x19C / +0x1A0 and latches +0x94 so it never runs
    // again. Held apart from the other readings of those bytes for the same
    // reason eventFlagId198 and interactTarget198 are: the original reuses the
    // storage per type, and an entity is never two of these things at once.
    std::int32_t rigHair198 = -1;  // +0x198: the type 0x27 (hair) on the bust's role-1 bone
    std::int32_t rigBust19c = -1;  // +0x19C: the type 0x26 bust on this entity's role-1 bone
    std::int32_t rigCloth1a0 = -1; // +0x1A0: the type 0x19 cloth on the bust's role-2 bone

    // Type 0x10D's block, the water splash. FUN_002EB278 seeds all three and
    // FUN_002EB180 does nothing but read them: +0x198 is the life the timer at
    // +0x62 started on, and the two scales are what +0x150 and +0x14C are
    // multiplied down from as it runs out.
    std::int16_t splashLife198 = 0;   // +0x198
    float splashScaleA19c = 0.0f;     // +0x19C
    float splashScaleB1a0 = 0.0f;     // +0x1A0

    // Type 0x10C's block, the bubble the crab's stamp throws up. FUN_002EAC48
    // seeds it and FUN_002EA7F0 spends it; held apart from the readings above
    // for the same reason those are held apart from each other.
    std::uint8_t bubblePhase198 = 0;  // +0x198, 0 while the first timer runs
    float bubbleSpeed19c = 0.0f;      // +0x19C
    float bubbleRise1a0 = 0.0f;       // +0x1A0
    std::int16_t bubbleLife1a4 = 0;   // +0x1A4, the second timer's full length
    // +0x1A8: the attack record the pop applies. A pointer in the original too
    // -- the crab hands it 0x0057378C, its own second record.
    const orphen::ported::resource::HitParameters *bubbleAttack1a8 = nullptr;

    // Type 400's block -- the crab's debris, in all three of its pools. The
    // type is the no-op handler, so nothing but FUN_0027E5D8, FUN_0027EBE0 and
    // FUN_0027E770 ever reads these.
    std::int16_t debrisSpeed198 = 0;    // +0x198, units per 32000 ticks
    std::uint8_t debrisFlagged19a = 0;  // +0x19A
    std::uint8_t debrisFlagged19b = 0;  // +0x19B
    std::int32_t debrisTimer19c = 0;    // +0x19C, a full word here, not a short
    // +0x1D4. Which of FUN_0027E770's three shapes this is, or 8 for a piece of
    // wreckage. FUN_002797D0 stamps it and nothing else writes it.
    std::uint16_t debrisKind1d4 = 0;

    // Types 0x1AA / 0x1AB / 0x1AC, the burning ship's fire and smoke. Same
    // storage again, under a fourth reading -- see ported/entity/
    // original_ship_fire.h for what the three types are and how they chain.
    //
    //   +0x198  a countdown of how many more puffs this one may chain. Seeded
    //           to 2 and decremented by each link, so a ring is three deep.
    //   +0x199  the ring's divisor, 5. A link's radius is `rng % this`.
    //   +0x19A  which ring this link is, stepped by one per chain. It is what
    //           turns the ring: the angle is `ring * 120` degrees.
    //   +0x19C  the fade's full length in ticks, 0 when it is not fading.
    //   +0x1A0/+0x1A4/+0x1A8  the origin the whole ring is measured from,
    //           carried down the chain unchanged.
    std::uint8_t shipFireChain198 = 0;
    std::uint8_t shipFireDivisor199 = 0;
    std::uint8_t shipFireRing19a = 0;
    std::int16_t shipFireFade19c = 0;
    float shipFireOriginX1a0 = 0.0f;
    float shipFireOriginY1a4 = 0.0f;
    float shipFireOriginZ1a8 = 0.0f;

    // Type 0x44's block, the homing magic projectile. FUN_002d2e00 seeds it and
    // FUN_002d2470 spends it. Held apart from the readings above for the same
    // reason those are held apart from each other: the original reuses the
    // storage per type and an entity is never two of these things at once.
    //
    // +0x198: the entity it is chasing, as a pool slot, chosen once at spawn by
    // FUN_002d2ca8 and never revisited -- so the projectile locks on and stays
    // locked, which is why it can be dodged by moving after it is cast.
    std::int32_t homingTarget198 = -1;
    // +0x19C: units per tick. uGpffffa740, 0.0018 -- about 0.058 per frame.
    float projectileSpeed19c = 0.0f;
    // +0x1A0: the elevation it is travelling at, in radians. The yaw is the
    // ordinary +0x5C; this is the second angle a homing projectile needs and
    // the reason it can climb to something standing above it.
    float projectilePitch1a0 = 0.0f;
    // +0x1A4: how far it may turn per frame, ramped from 0 by 0.005 up to
    // 0.349 (20 degrees). It starts unable to turn at all, which is what makes
    // the first half of its flight look aimed rather than guided.
    float projectileTurnRate1a4 = 0.0f;
    // +0x1A8: ticks of homing left, 0x2580. Once it runs out the projectile
    // flies straight.
    std::uint16_t homingTimer1a8 = 0;
    // +0x1AA: ticks before the hit test is allowed to run, 0xA0 -- five frames,
    // so a projectile cannot hit whatever it was just launched out of.
    std::uint16_t hitCooldown1aa = 0;
    std::int32_t secondaryTarget1a4 = -1;    // +0x1A4: alternate target used when +0x1C4 == 2.
    float desiredFacing1a8 = 0.0f;           // +0x1A8: the angle state 3 turns toward.
    float desiredHeight1ac = 0.0f;           // +0x1AC: the height state 3 holds; also the party's move speed.
    // +0x1AC on a type 0x44 magic projectile: the four attack bytes
    // FUN_00216078 copied out of SCR.BIN resource 0xBE, packed the way the
    // original stores them. Record *1* of the caster's type, where the sword
    // blade takes record 0 -- `10 00 0a 00` for the lead player, element 4 at
    // +10%. FUN_00215ac8 is the only reader. Kept apart from desiredHeight1ac
    // because a projectile never holds a hover height and a flyer never carries
    // an attack record.
    std::uint32_t hitParameters1ac = 0;
    // +0x1B0: FUN_002cdb28's wing phase, in degrees. Ramps 25 per frame and
    // wraps from 60 back to -40, so one flap is four frames.
    float wingPhase1b0 = 0.0f;
    float homeX1b4 = 0.0f;                   // +0x1B4: spawn position, three floats.
    float homeZ1b8 = 0.0f;
    float homeY1bc = 0.0f;
    std::int16_t attackChance1c0 = 0;        // +0x1C0: attack roll threshold out of 1000.
    std::uint16_t hitFlash1c2 = 0;           // +0x1C2: hit tint countdown.
    std::int16_t alertState1c4 = 0;          // +0x1C4: 1 forces state 2, 2 selects the alternate target.
    std::uint16_t repathTimer1c6 = 0;        // +0x1C6: FUN_002cd0a0's FUN_002cde50 period.
    std::uint8_t enemyFlags1c8 = 0;          // +0x1C8: 0 halves state 3's repath period.

    // The script-driven NPC block, type 0x38. It **overlaps** the type 0x62
    // fields above -- +0x1C0, +0x1C4, +0x1C6 and +0x1C8 are the same bytes under
    // both readings, and the fields here are only the offsets the enemy has no
    // name for. Opcode 0x66 converts an entity to type 0x38 and clears all of
    // them together, so a slot is never both things at once.
    //
    // +0x1BC is the step counter the choreography opcodes advance: 0xEE..0xF1
    // increment it on arrival, 0xEC writes it and 0xED reads it. That counter is
    // how a cutscene keeps its place across frames, because the VM has no yield
    // and every script slot restarts from the top each frame.
    std::uint8_t stepCounter1bc = 0;
    // +0x1BE: which movement opcode ran last, so 0xEE..0xF1 can tell a fresh
    // move from a continuing one and only stamp the animation once.
    std::int16_t lastMoveOpcode1be = 0;
    // +0x1C4 and +0x1C8 again, as the choreography opcodes read them: the turn
    // rate in radians per frame and the angle being turned toward. Held apart
    // from alertState1c4 / enemyFlags1c8 for the same reason the other unions
    // are -- an entity is never both a script-driven actor and a type 0x62.
    float npcTurnRate1c4 = 0.0f;
    float npcTargetAngle1c8 = 0.0f;
    std::uint16_t npcWord1ca = 0;            // +0x1CA
    // +0x1CC: the "was just interacted with" byte. FUN_0025b978 sets it on a
    // type 0x38 before running the interaction entry; opcode 0xE9 reads and
    // clears it.
    std::uint8_t interactPulse1cc = 0;
    // +0x1CE: the type this entity had before 0x66 made it a 0x38. Opcode 0xF1
    // and FUN_002298d0 read it to recover the real character class.
    std::int16_t originalType1ce = 0;

    // The type 0x18F (399) cast marker, FUN_002d9c88 -- the ring on the ground
    // under a battle character. One is spawned per party member by
    // FUN_00242df0 and parked in DAT_0031da8c; it also spawns *copies of
    // itself* as the expanding pulses, and a copy is told to shrink and die by
    // being given a +0x198 that names another marker rather than a character
    // (its +0x95 is 0, which is the whole test).
    std::uint16_t markerCaster198 = 0;   // +0x198: the pool slot it rides.
    std::uint16_t markerCharge19a = 0;   // +0x19A: the charge, from FUN_002d9b78.
    std::uint16_t markerRingTimer19c = 0; // +0x19C: ticks to the next pulse.
    std::uint16_t markerFlags19e = 0;    // +0x19E: bit 0 suppresses one pulse cue.

    // +0x19E again, under the elemental-object reading: FUN_002F0608 parks the
    // type id the placement spawned -- a streamed 0x373-band id -- here before
    // it overwrites +0x00 with the 0x6C..0x74 element type the readout knows.
    // Nothing reads it back yet; it is stored because the original stores it.
    std::int16_t elementOriginalType19e = 0;

    // +0x1A8 on a map-streamed prop: its breakage table, written by opcode 0xD9
    // (FUN_00264E30). A run of 0x24-byte records in the scene script, ended by
    // a 0xFFFF halfword; FUN_002CFE08 drains +0xBE from +0x12A only when the
    // hit's +0xC2 has the bit a record's halfword 0 names, and hands that record
    // to FUN_002D0058 when the prop breaks. The original stores an absolute
    // pointer; the port stores the blob offset, 0 for none.
    std::uint32_t breakTable1a8 = 0;
    // +0x1AC / +0x1B0 / +0x1B4 on the same prop. FUN_002D0058 copies a break
    // record's +0x10 into +0x1AC (the type state 3 spawns once its timer runs
    // out, 0 for none) and its +0x12 / 100 into +0x1B0 (that entity's scale).
    // State 2, FUN_002CFEE8, reads +0x1B0 as a speed instead, bleeding 0.005 a
    // frame off it while it pushes the prop along heading +0x1B4. One word, two
    // readings, as in the original.
    std::uint16_t breakSpawnType1ac = 0;
    float breakSpeedOrScale1b0 = 0.0f;
    float pushHeading1b4 = 0.0f;
    // +0x198 on what a break leaves behind -- the type 0x47 pieces and the
    // type 0x45 a prop's state 3 spawns: the prop they came from. The original
    // stores a pointer; the port stores the pool slot, -1 for none.
    std::int16_t breakParent198 = -1;

    // The type 0x192 target cursor, FUN_002d73e8 -- the marker drawn over an
    // enemy while a battle is running. One is spawned per bound actor record by
    // FUN_002d86b0 the frame the pre-battle countdown reaches zero, and its
    // pool slot is parked in the record's +0x0D. Yet another reading of the
    // same bytes; a cursor is never a marker, a fireball or a follower.
    std::int16_t cursorTarget19a = -1;   // +0x19A: the pool slot it rides.
    std::uint8_t cursorFlags198 = 0;     // +0x198: bit 4 hides it, bit 0x20 dims it.
    float cursorOffsetX1a0 = 0.0f;       // +0x1A0/+0x1A4/+0x1A8: a world offset,
    float cursorOffsetY1a4 = 0.0f;       // zero for a battle cursor and non-zero
    float cursorOffsetZ1a8 = 0.0f;       // only for the scripted markers.
    float cursorScreenX1ac = 0.0f;       // +0x1AC/+0x1B0/+0x1B4: where FUN_002d73e8
    float cursorScreenY1b0 = 0.0f;       // last projected it, which FUN_002d8690
    float cursorScreenZ1b4 = 0.0f;       // hands back to the on-screen pickers.
    // +0x28 again. A screen-space entity keeps FUN_0020b600's *integer* depth
    // word there rather than a world z, and FUN_0020f510's bit-0x1000 branch
    // reads it back as an int -- so the port holds it beside +0x28 rather than
    // reinterpreting a float.
    std::int32_t cursorProjectedDepth28 = 0;

    // The type 0x68 health bar, FUN_002d5748 -- the segmented gauge that slides
    // on when something takes a hit. Two live at once, pool slots 2 and 3, both
    // built by FUN_0022a418 and both screen-space (+0x08 bit 0x1000), so they
    // share the cursor's reading of +0x28 above rather than a world z.
    std::uint16_t healthBarPhase198 = 0;      // +0x198: 0..0x4F, the whole animation
    float healthBarY19c = 0.0f;               // +0x19C: the screen row it slides along
    float healthBarStep1a0 = 0.0f;            // +0x1A0: how far it slides per frame
    std::int32_t healthBarSegments1a4 = 0;    // +0x1A4: pips still lit, drains toward
    std::int32_t healthBarTarget1a8 = 0;      // +0x1A8: the pip count the hit leaves
    std::uint16_t healthBarAnimationBase1ac = 0; // +0x1AC: 0 for the lower bar, 0x14 upper

    // The four effect entities the two battle enemies throw. See
    // original_enemy_attack.h; each is a distinct reading of the same bytes,
    // written by exactly one spawner and read by exactly one behaviour.
    //
    //   0x10E  the flyer's shot         FUN_002ebad8 -> FUN_002eb990
    //   0x10F  the swoop's dust ring    FUN_002ebd20 -> FUN_002ebc30
    //   0x112  the Maneater's seed      FUN_002ec920 -> FUN_002ec750
    //   0x113  its poison spores        FUN_002ecc68 -> FUN_002ecb08
    //
    // The shot reads its attack record out of hitParameters198 above, which is
    // the same +0x198 the sword blade uses -- one field, one meaning, so it is
    // not repeated here.
    float shotDrop19c = 0.0f;   // +0x19C: type 0x10E, how fast the shot sinks
    float shotSpeed1a0 = 0.0f;  // +0x1A0: type 0x10E, units per 32000 ticks

    std::uint16_t puffLife198 = 0; // +0x198: type 0x10F, the lifetime its scale ramps against

    // Type 0x1AE, the wash the s14_e002 creature's strafing run fires -- the
    // same three-point Bezier again, four bytes earlier than the crab's rock.
    // FUN_002EDC40 lays the three control points down once, aimed at wherever
    // the player is standing at the moment the run releases, and then walks
    // them: +0x19C..+0x1A4 from +0x20, +0x1A8..+0x1B0 from +0x24 and
    // +0x1B4..+0x1BC from +0x28. It reads its attack record out of
    // hitParameters198, the same field the sword blade uses.
    std::array<float, 3> washArcX19c{};
    std::array<float, 3> washArcZ1a8{};
    std::array<float, 3> washArcY1b4{};
    // +0x1C0: the tick total the ratio is taken against -- 0xC80 when the wash
    // is stood up in state 0, which is the only way FUN_0029D168 makes one.
    std::int16_t washDuration1c0 = 0;

    // Type 0x112. The same three-point Bezier the enemies fly, sixteen bytes
    // earlier in the struct.
    std::array<float, 3> seedArcX198{};
    std::array<float, 3> seedArcZ1a4{};
    std::array<float, 3> seedArcY1b0{};
    float seedProgress1bc = 0.0f; // +0x1BC

    float sporeSpeed198 = 0.0f;   // +0x198: type 0x113, units per 32000 ticks
    float sporeRise19c = 0.0f;    // +0x19C: and how fast it climbs
    std::int16_t sporeLife1a4 = 0; // +0x1A4: the lifetime its scale ramps against

    // The type 0x118 status aura, one per party member at DAT_0031DA7C.
    // FUN_002d8b38 arms it when a hit lands a status: it floats over the
    // victim, plays the icon for whichever status it was handed, and runs its
    // own +0x62 out. FUN_002d8ce0, the behaviour that draws it, is not ported.
    std::uint16_t auraVictim198 = 0; // +0x198: the pool slot it hangs over
    std::int16_t auraStatus19a = 0;  // +0x19A: which status, 0..12
    float auraHeight19c = 0.0f;      // +0x19C: the offset it floats at

    // The type 0x15B fireball, FUN_002dae60 -- what Hand of Pyro actually
    // launches. Another overlapping reading of the same bytes, seeded in one
    // place (FUN_002dab70) and read in one place, so nothing else can collide
    // with it.
    //
    // The chain is the interesting part. A cast produces exactly **one**
    // fireball; each fireball arms +0x62 with FUN_00248e48(8 - chargeLevel) and
    // spawns its own successor when that expires, passing `chainIndex + 1`.
    // FUN_002dab70 only arms the timer while `chargeLevel != chainIndex`, so the
    // chain stops after `chargeLevel + 1` of them -- which is why holding
    // Triangle longer throws more fire, with tighter spacing as the charge rises.
    float fireballOriginX19c = 0.0f; // +0x19C/+0x1A0/+0x1A4: where it was cast from,
    float fireballOriginZ1a0 = 0.0f; // kept so the successor spawns at the same
    float fireballOriginY1a4 = 0.0f; // point rather than at this one's position.
    float fireballVelX1a8 = 0.0f;    // +0x1A8/+0x1AC: horizontal velocity components.
    float fireballVelZ1ac = 0.0f;
    float fireballRise1b0 = 0.0f;    // +0x1B0: vertical rate, per tick.
    float fireballBaseFacing1b4 = 0.0f; // +0x1B4: the yaw the spread is measured from.
    float fireballRiseOffset1b8 = 0.0f; // +0x1B8: this frame's vertical trim.
    float fireballSpeed1bc = 0.0f;      // +0x1BC: horizontal speed, per tick.
    std::int16_t fireballTarget1c0 = 0; // +0x1C0: the pool slot it was aimed at, 0/1 for none.
    std::int16_t fireballCaster1c2 = 0; // +0x1C2: the pool slot that cast it.
    std::uint16_t fireballLife1c4 = 0;  // +0x1C4: ticks left; 0 destroys it.
    std::uint8_t fireballChain1c6 = 0;  // +0x1C6: position in the chain, 0 for the first.
    std::uint8_t fireballCharge1c7 = 0; // +0x1C7: the charge level the cast was released at.
    // +0x19B: the hit-spark variant, chargeLevel + 0x14, or 0x18 at full charge.
    std::uint8_t fireballSparkId19b = 0;
    // Bolt of Thunder's type 0x155 moves the pair two bytes up and takes +0x1C6
    // for something else entirely. FUN_002DB258 writes the chain to **+0x1C8**
    // and the charge to **+0x1C9**, and +0x1C6 becomes a short: the flight time
    // FUN_0030BD20 costed for the aimed shot, plus 0xF00, counted down by the
    // projectile and used as its "am I still allowed to home" gate. The other
    // three kind-12 spells and the fireball all use +0x1C6/+0x1C7.
    std::uint16_t boltFlight1c6 = 0;
    std::uint8_t boltChain1c8 = 0;
    std::uint8_t boltCharge1c9 = 0;

    // The Bite of Lightning burst block, shared by types 0x15C (the ground
    // disc FUN_002de650 lays down and the one FUN_002de9e8 plants on each
    // victim) and 0x178 (the one-shot flash). It **overlaps** the enemy and
    // fireball blocks above the same way those overlap each other -- +0x1AC is
    // the enemy's hover height and the fireball's horizontal velocity, +0x1B0
    // the wing phase and the rise rate -- and an entity is never two of these
    // at once.
    std::int16_t lightningTarget1ac = 0; // +0x1AC: the pool slot the cast was aimed at.
    std::int16_t lightningCaster1ae = 0; // +0x1AE: the pool slot that cast it.
    std::uint16_t lightningTimer1b0 = 0; // +0x1B0: FUN_00248e48(0x20), 32 frames of life.
    std::uint8_t lightningByte1b2 = 0;   // +0x1B2: cleared on spawn; nothing in src/ reads it.
    std::int8_t lightningLevel1b3 = 0;   // +0x1B3: the charge level, 1..5.
    // Dance of Ice's bursts (0x17B, 0x1A9; FUN_002e5998 / FUN_002e5de0) use the
    // same block two bytes on: +0x1B4 cleared, +0x1B5 the charge level. Neither
    // stub behaviour reads them.
    std::uint8_t danceByte1b4 = 0;
    std::int8_t danceLevel1b5 = 0;
    // The Dance summon (0x1A8, FUN_002e65d0) adds three more: which Dance row
    // it is at +0x1B2 (a short, over the lightning byte), its light's ramp at
    // +0x1B6 (1 growing, 99 held, 2 shrinking, 0 none) and, at +0x1B7, which
    // of its two voice lines have been spoken (bits 1 and 2).
    std::int16_t danceVariant1b2 = 0;
    std::uint8_t danceLightState1b6 = 0;
    std::uint8_t danceVoiceFlags1b7 = 0;

    // The level-5 summon block, types 0x13F..0x142. It sits **on top of** the
    // burst block above rather than beside it: FUN_002E00D8 and its three
    // siblings write +0x1AC, +0x1AE, +0x1B0 and +0x1B3 at exactly the offsets
    // the burst uses, so those four fields are shared and only the anchor is
    // new. +0x19C/+0x1A0/+0x1A4 are where the cast was aimed -- the creature
    // rides the caster, so this is the only record of the landing point, and
    // the damage pass at the end of the animation reads it back.
    float summonAnchorX19c = 0.0f;
    float summonAnchorZ1a0 = 0.0f;
    float summonAnchorY1a4 = 0.0f;

    // Bite of Lightning's summon, type 0x13E, moves every one of those. Its own
    // spawner FUN_002DEEF0 writes the target to **+0x1A8**, the caster to
    // +0x1AA, the timer to +0x1AC and the level to +0x1B4, which is why it
    // cannot share the block above even though it does the same job.
    std::int16_t biteSummonTarget1a8 = 0;
    std::int16_t biteSummonCaster1aa = 0;
    std::uint16_t biteSummonTimer1ac = 0;
    std::int8_t biteSummonLevel1b4 = 0;

    // The type 0x37 party follower's block, PTR_FUN_0031e1a0's states. It
    // **overlaps** the two blocks above the same way they overlap each other --
    // +0x1B0..+0x1BC are the enemy's wing phase and home position, +0x1C0 its
    // attack roll, +0x1C8 its flags -- and an entity is never two of these
    // things at once, because opcode 0xAC stamps type 0x37 over whatever it was.
    //
    // FUN_002631f0 seeds +0x1A2 (180) and +0x1C6/+0x1C7; FUN_002596c8, state 0,
    // seeds +0x1BC.
    std::int16_t followSpeedBase1a2 = 0; // +0x1A2: base walk speed, in the 200000ths FUN_0025a500 divides by.
    // +0x1B0/+0x1B4/+0x1B8: the point this follower is walking to, in the
    // original's x/z/y order. Either the formation spot beside the lead
    // (FUN_00259520) or a navmesh cell centre (FUN_00259378).
    float followTargetX1b0 = 0.0f;
    float followTargetZ1b4 = 0.0f;
    float followTargetY1b8 = 0.0f;
    // +0x1BC: where in the ring around the lead this follower walks, as an
    // angle added to the lead's facing. FUN_002596c8 hands the first follower
    // +150 degrees and every later one the negation of the previous one's, so
    // two followers end up on opposite shoulders.
    float followFormationAngle1bc = 0.0f;
    // +0x198 again, this time as the follower's current path node: the
    // FUN_00355038 record FUN_00258c70 last handed back. The original keeps a
    // raw pointer there; so does this, for the same reason the other +0x198
    // aliases exist.
    const struct NavRecord *pathNode198 = nullptr;
    std::int16_t followPathNode1c0 = -1; // +0x1C0: waypoint index states 5 and 6 walk to.
    std::int8_t followSpot1c6 = 0;       // +0x1C6: which of three collision lanes this follower paths in.
    std::int8_t followPartySlot1c7 = 0;  // +0x1C7: the party slot it was bound to.
    std::int8_t followBumpCount1c8 = 0;  // +0x1C8: consecutive walls hit in state 2; three gives up to state 6.
    std::int8_t followStuckCount1c9 = 0; // +0x1C9: consecutive blocked frames in state 8.
    // +0x1CA: set while a *recovery* state is re-entering state 1, so state 1
    // skips its idle look-at and goes straight to the follow decision.
    std::int8_t followBlocked1ca = 0;

    // The type to resolve a model, descriptor or character class from.
    //
    // Type 0x38 is a *role*, not a character: opcode 0x66 stamps it over the
    // entity's real type when a scene takes an actor over for choreography, and
    // parks the real one at +0x1CE. Every original that needs the character
    // behind the role does this same test -- FUN_002298d0 for the class,
    // FUN_002658c0 for the walk animation. Looking a model up by the raw type
    // after 0x66 finds nothing, which is what stopped s01_e012's cast animating
    // and left the cutscene waiting on a frame counter that never advanced.
    // +0x15C in the original: the model FUN_00229c40 bound at spawn. **A later
    // rewrite of +0x00 does not move it**, which is what makes FUN_002de650's
    // retype trick work -- both of its spawns are allocated as type 0x174 and
    // then stamped 0x15C and 0x178, so they get 0x174's model and the other
    // two types' behaviour. -1 is "resolve the model from the type id", which
    // is what every normally spawned entity does; only a deliberate retype
    // fills it in.
    std::int16_t modelTypeId15c = -1;

    std::int16_t effectiveTypeId() const
    {
      if (modelTypeId15c >= 0)
      {
        return modelTypeId15c;
      }
      if (typeId00 == 0x38)
      {
        return originalType1ce;
      }
      // 0x37 is the same idea one rung up: opcode 0xAC stamps it over a
      // follower's real type and parks that at +0x1A0, which FUN_002589c0
      // restores when the slot is released.
      if (typeId00 == 0x37)
      {
        return partyOriginalType1a0;
      }
      return typeId00;
    }
    // +0x14C: the entity's size scale, applied to the descriptor's radius and
    // height by FUN_00229ef0. 1.0 for a normally spawned actor; the type 0x62
    // leader gives its clones its own scale times 0.7.
    float scale14c = 1.0f;
    // +0x150/+0x154/+0x158: the rest of what FUN_0020cdc0 feeds FUN_0020cf28 to
    // build the entity's root matrix -- z scale, then pitch and roll layered on
    // top of the facing in +0x5C. FUN_00229c40 sets +0x14C and +0x150 to 1.0
    // and leaves the two angles at the slot clear's zero.
    float scaleZ150 = 1.0f;
    // +0x140/+0x144, how far an entity reaches when FUN_0020C810 asks whether it
    // is on screen (it takes the larger). FUN_00229EF0 derives them from the size,
    // which the port does at the test; opcode 0x57 writes them on their own, and
    // these hold only that. Rescaling drops them.
    bool drawReachWritten = false;
    float drawReach140 = 0.0f;
    float drawReach144 = 0.0f;
    float rotationX154 = 0.0f;
    float rotationY158 = 0.0f;

    // +0x168..+0x180: seven per-quad rotation angles, in radians. **This
    // aliases the 42 per-bone override modes** the skinned path keeps at the
    // same offset -- a sprite entity carries +0x02 bit 0x200 and can never
    // reach FUN_0020C5A8, so the two uses never coexist. The port splits them:
    // bone modes live in EntityBoneOverrides, angles here. FUN_0020F510
    // reads them only when +0x08 carries bit 0x400, and then uses index 0 to
    // swing the quad's centre about the sprite origin and index N -- N being
    // the sprite record's own descending index -- to spin the quad about its
    // own centre. Every writer so far fills them all with the same value, so
    // the two indices only differ in principle.
    float spriteAngle168[7] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};

    std::uint16_t idleTimer1b6 = 0;          // +0x1B6: idle fidget timer, 16-bit wrap.
    std::uint8_t motionFlags1bb = 0;

    // Port-side bookkeeping with no PS2 offset. These are decisions the ported
    // code has already made this frame, not fields of the original struct.
    bool running = false;
    bool pendingJumpImpulse = false;

    // Index of the descriptor's model record, or -1 when unresolved. The
    // original stores a resolved pointer at +0x15C/+0x160; the port keeps the
    // index because it has no loaded model to point at.
    std::int32_t modelIndex = -1;
  };

} // namespace orphen::ported::entity
