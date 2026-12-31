#include "ported/battle/battle_character_update.h"

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity_sound.h"
#include "ported/model/psc3_skeleton.h"

#include <array>
#include <cmath>
#include <algorithm>
#include <optional>

namespace orphen::ported::battle
{
  namespace
  {
    using orphen::ported::entity::OriginalEntity;

    // The five action-pair members plus the three the battle module writes
    // itself. Signed-char spellings from the decompilation in the comments.
    constexpr std::uint8_t kActionIdle06 = 0x06;
    constexpr std::uint8_t kActionRecover87 = 0x87;  // -0x79
    constexpr std::uint8_t kActionStagger83 = 0x83;  // -0x7D
    constexpr std::uint8_t kActionSummon94 = 0x94;   // -0x6C
    constexpr std::uint8_t kActionSpellC8e = 0x8E;   // -0x72, the kind -1 hold
    // FUN_00249610:141, the second half of "is this character standing still".
    // 0x96 is the pre-start hold the opener parks an idle member in.
    constexpr std::uint8_t kActionOpenerHold96 = 0x96;

    // 0x003527A8 / 0x003527AC: the guard arcs states 115 and 117 write into
    // +0x124. Both are pi (as stored, 3.141592), so either guard faces every
    // direction. 0x003527B0: how far in front of the character state 117 puts
    // the 0x1C7 spark when a blow lands on the shield.
    constexpr float kDAT_003527a8_shieldArc = 3.141592025756836f;
    constexpr float kDAT_003527ac_guardArc = 3.141592025756836f;
    constexpr float kDAT_003527b0_sparkOffset = 0.20000000298023224f;
    // DAT_00352740 (0x3ABE0DED), the vertical velocity FUN_00249610 gives a
    // lead that was standing still when the killing blow landed.
    constexpr float kDAT_00352740_deathNudge = 0.0014499999815598130f;

    // FUN_0024a540 and FUN_0024a190, the damage state's own constants.
    constexpr std::uint16_t kFUN_0024a540_hurtCue = 0x52;
    // DAT_0035277c: the upward nudge a corpse gets if it was standing still.
    constexpr float kDAT_0035277c_deathRise = 0.014499999582767487f;
    // The seven bits of +0xC2 that are a status rather than an element. 0x40 is
    // *not* among them, which is why FUN_0024a190's case for it is dead code --
    // reproduced anyway, because the switch really is written that way.
    constexpr std::uint16_t kFUN_0024a190_statusMask = 0x1632;
    constexpr std::uint16_t kFUN_0024a190_statusTicks = 0x04B0;
    // fGpffffa864: how far above the victim's head the aura floats.
    constexpr float kFGpffffa864_auraLift = 0.30000001192092896f;

    // The bones the face-the-target block drives. 10 and 9 are the two arms --
    // FUN_0020DD78's role nibble puts them there -- and 0x20 is the spine.
    constexpr std::size_t kBoneArm10 = 10;
    constexpr std::size_t kBoneArm09 = 9;
    constexpr std::size_t kBoneSpine20 = 0x20;

    // The turn's thirteen constants, dumped from the ELF at 0x00352744.
    //
    //   +0x00 / +0x04   -+5 degrees, the snap band
    //   +0x08 / +0x0C   -+45 degrees, fast or slow
    //   +0x10 / +0x14   the two idle turn rates, radians a tick
    //   +0x18           the snap band's own rate
    //   +0x1C / +0x20   -+50 degrees, the spine twist limit
    //   +0x24 .. +0x30  the three aim-pose biases
    //   +0x34           the spine's lift floor
    constexpr float kDAT_00352744_snapLow = -0.0872664452f;
    constexpr float kDAT_00352748_snapHigh = 0.0872664452f;
    constexpr float kDAT_0035274c_wideLow = -0.785398006f;
    constexpr float kDAT_00352750_wideHigh = 0.785398006f;
    constexpr float kDAT_00352754_fastTurnRate = 0.00610865094f;
    constexpr float kDAT_00352758_slowTurnRate = 0.00261799339f;
    constexpr float kDAT_0035275c_snapTurnRate = 0.00436332216f;
    constexpr float kDAT_00352760_spineTwistMin = -0.872664452f;
    constexpr float kDAT_00352764_spineTwistMax = 0.872664452f;
    constexpr float kDAT_00352768_arm10PitchBias = 0.558f;
    constexpr float kDAT_0035276c_arm09PitchBias = 0.118f;
    constexpr float kDAT_00352770_arm09Roll = 0.736f;
    constexpr float kDAT_00352774_spineLiftFloor = -0.715584815f;

    // FUN_00249270: min(party record +0x3C, 0x2580) / divisor. With 0x780 that
    // is the **charge level, 0..4** -- the number the fire states stamp into
    // the effect entity's +0x94, which is what makes a charged Hand of Pyro
    // throw more projectiles than a tapped one.
    std::int32_t FUN_00249270_charge(const BattleParty &party, std::uint32_t member, std::int16_t divisor)
    {
      std::int32_t timer =
          party.tables().read<std::int16_t>(BattleTables::partyRecord(member) + record::kChargeTimer3c);
      if (timer > 0x2580)
      {
        timer = 0x2580;
      }
      if (timer == 0 || divisor == 0)
      {
        return 0;
      }
      return timer / divisor;
    }

    // FUN_00249128: accumulate that timer by this frame's ticks, capped at
    // 0x2D00. The first tick also starts the charge sound loop.
    // FUN_00249218 (0x00249218): the raw charge accumulator, party record +0x3C,
    // divided. Unlike FUN_00249270 it does not cap.
    std::int32_t FUN_00249218_charge(const BattleParty &party, std::uint32_t member,
                                     std::int16_t divisor)
    {
      const std::int32_t timer =
          party.tables().read<std::int16_t>(BattleTables::partyRecord(member) + record::kChargeTimer3c);
      if (timer == 0 || divisor == 0)
      {
        return 0;
      }
      return timer / divisor;
    }

    // FUN_0024c058:60-76 and :98-103, the spell voice's load-and-speak walk.
    // Shared verbatim by state 113, which carries the same block.
    //
    // The steps are the original's: 1 asks for the bank, 2 waits for the load,
    // 3 is "loaded and not yet spoken". Step 3 becomes 100 at the charge marker
    // once the clip actually starts, and 100 is what state 112 reads to know it
    // owes a release line.
    void FUN_0024c058_step_spell_voice(const BattleUpdateEnvironment &environment,
                                       std::uint32_t slot)
    {
      BattleParty &party = *environment.party;
      const std::uint32_t at = kDAT_0031da60_voiceState + slot * 2;
      const std::int16_t step = party.tables().read<std::int16_t>(at);
      if (step == 1)
      {
        const std::uint32_t bank =
            party.tables().read<std::uint32_t>(kDAT_0031da54_family + slot * 4);
        if (environment.FUN_00206ae0_cache_voice &&
            environment.FUN_00206ae0_cache_voice(bank, slot))
        {
          party.tables().write<std::int16_t>(at, 2);
        }
      }
      if (party.tables().read<std::int16_t>(at) != 2)
      {
        return;
      }
      if (environment.FUN_00206c28_voice_load_idle && environment.FUN_00206c28_voice_load_idle())
      {
        party.tables().write<std::int16_t>(at, 3);
      }
    }

    // FUN_002d9b78 (0x002d9b78): drive the caster's ground ring from the charge,
    // and answer whether the charge is allowed to keep building.
    //
    // **This is the gate the port was missing.** States 111, 113 and 107 do not
    // accumulate unconditionally -- they accumulate only while this returns
    // non-zero, and it returns non-zero only while the ring (type 0x18F,
    // DAT_0031da8c) is at animation 0, its open state. A ring that is closed,
    // opening, or gone stops the charge dead. That is why the ring is not
    // decoration: it *is* the charge indicator, and the state it is in is the
    // charge's own state.
    //
    // `scaleRing` is the original's param_2 as a boolean: the hold states pass
    // 1 and get the ring resized, FUN_0024bae0's release passes 0 and only
    // reads the gate.
    std::int32_t FUN_002d9b78_drive_cast_ring(const BattleUpdateEnvironment &environment,
                                              std::uint32_t member,
                                              bool scaleRing)
    {
      BattleParty &party = *environment.party;
      const std::int32_t markerSlot =
          party.entitySlotAt(kDAT_0031da8c_slotEntity + member * 4);
      if (markerSlot == kNoEntity)
      {
        return -1; // 0xffff, the original's "no ring" answer -- still non-zero.
      }
      auto &marker = environment.pool->slot(static_cast<std::size_t>(markerSlot));

      std::int32_t charge = 0;
      if (scaleRing)
      {
        charge = FUN_00249218_charge(party, member, 0x3C);
        if (static_cast<std::int16_t>(marker.animationA0) == 2)
        {
          orphen::ported::entity::FUN_00225bc8_set_animation(marker, 1);
        }
      }
      if (static_cast<std::int16_t>(marker.animationA0) != 0)
      {
        return 0;
      }
      // 1.4 and 1.2 over 160: at a full 0x2D00 charge the ring reaches about
      // 7.7x wide and 6.2x tall.
      marker.scale14c = (static_cast<float>(charge) * 1.4f) / 160.0f + 1.0f;
      marker.scaleZ150 = (static_cast<float>(charge) * 1.2f) / 160.0f + 0.5f;
      marker.markerCharge19a =
          static_cast<std::uint16_t>(FUN_00249218_charge(party, member, 0x20));
      return charge | 1;
    }

    void FUN_00249128_accumulate_charge(BattleParty &party,
                                        std::uint32_t member,
                                        std::uint16_t frameTicks)
    {
      const std::uint32_t at = BattleTables::partyRecord(member) + record::kChargeTimer3c;
      std::uint32_t value = party.tables().read<std::uint16_t>(at);
      value += frameTicks;
      if (value > 0x2D00)
      {
        value = 0x2D00;
      }
      party.tables().write<std::uint16_t>(at, static_cast<std::uint16_t>(value));
    }

    // FUN_00248ee0: set the animation and clear entity +0x06 bits 0 and 0x11.
    void FUN_00248ee0_set_animation(OriginalEntity &entity, std::uint16_t animation)
    {
      orphen::ported::entity::FUN_00225bc8_set_animation(entity, animation);
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEE);
    }

    // FUN_00248e98: the same, but only when the animation is actually changing.
    void FUN_00248e98_set_animation_if_changed(OriginalEntity &entity, std::uint16_t animation)
    {
      if (entity.animationA0 != animation)
      {
        orphen::ported::entity::FUN_00225bc8_set_animation(entity, animation);
      }
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEE);
    }

    // FUN_00249348: "is this the player, and is the player a class that gets
    // the spell voice line". Class 4 and 7 do not.
    bool FUN_00249348_is_voiced_player(const BattleParty &party, const OriginalEntity &entity)
    {
      if (entity.byte95 != 1)
      {
        return false;
      }
      const std::int16_t leadClass =
          party.tables().read<std::int16_t>(BattleTables::partyRecord(0) + record::kClass00);
      return leadClass != 4 && leadClass != 7;
    }

    // FUN_00245a00: spawn an effect entity and put it in the state the battle
    // states expect -- animation 2, unattached, scale 1.
    std::int32_t FUN_00245a00_spawn_effect(const BattleUpdateEnvironment &environment,
                                           std::int32_t typeId)
    {
      if (environment.pool == nullptr || environment.descriptors == nullptr || typeId == 0)
      {
        return kNoEntity;
      }
      const std::size_t slot =
          environment.pool->FUN_00265e28_allocate_and_initialize(typeId, *environment.descriptors);
      if (slot >= orphen::ported::entity::kEntitySlotCount)
      {
        return kNoEntity;
      }
      auto &effect = environment.pool->slot(slot);
      effect.animationA0 = 2;
      effect.parentSlot192 = -1;
      effect.flags06 = static_cast<std::uint16_t>(effect.flags06 | 0x11);
      effect.state60 = 0;
      effect.attachBone194 = 0;
      return static_cast<std::int32_t>(slot);
    }

    // FUN_002d6c68: the bare allocation, without FUN_00245a00's effect setup.
    std::int32_t FUN_002d6c68_spawn(const BattleUpdateEnvironment &environment, std::int32_t typeId)
    {
      if (environment.pool == nullptr || environment.descriptors == nullptr)
      {
        return kNoEntity;
      }
      const std::size_t slot =
          environment.pool->FUN_00265e28_allocate_and_initialize(typeId, *environment.descriptors);
      if (slot >= orphen::ported::entity::kEntitySlotCount)
      {
        return kNoEntity;
      }
      return static_cast<std::int32_t>(slot);
    }

    // The three lines every spell state repeats on entry: destroy whatever
    // effect entity the slot held, spawn the one the loadout names, and hang it
    // off the caster's hand bone.
    //
    //   FUN_00265ec0(table[member]);
    //   table[member] = FUN_00245a00(DAT_0031da3a[member*6 + slot*2]);
    //   effect->+0x192 = casterSlot;  effect->+0x194 = 0x12 for class 1
    //
    // Bone 0x12 is the hand for Orphen (class 1) and 0x0E for class 4.
    //
    // `onlyWhenTypeChanged` is the one place the states disagree. The charge
    // states swap the entity unconditionally; FUN_0024ac88 guards the swap with
    // `if (*(short *)table[member] != wantedType)`, so a re-press that keeps the
    // same slot re-uses the blade already in the caster's hand rather than
    // dropping and rebuilding it mid-swing. The tail -- attachment, power,
    // element block -- runs either way.
    //
    // `attachToCaster` is the other. **FUN_0024BD30 writes neither +0x192 nor
    // +0x194**, where FUN_0024C058:41-47 and the state-113 body both do, so the
    // shield barrier keeps the -1 FUN_00245A00 spawned it with and stands in the
    // world on its own +0x20..+0x28. `shield_of_immunity` confirms it: slot 10
    // is a type 0x143 whose +0x192 is -1. Leaving the hand attachment on rooted
    // the barrier in the caster's hand bone -- a tilted matrix a metre off the
    // floor -- which unrolled the cylinder into a slab beside him.
    std::int32_t respawnSlotEffect(const BattleUpdateEnvironment &environment,
                                   std::uint32_t member,
                                   std::uint32_t tableBase,
                                   std::size_t casterSlot,
                                   bool onlyWhenTypeChanged,
                                   bool assignHitParameters,
                                   bool attachToCaster = true)
    {
      BattleParty &party = *environment.party;
      const auto &caster = environment.pool->slot(casterSlot);
      const std::uint8_t chosen = party.selectedSlot(static_cast<std::int16_t>(caster.byte95));
      const std::uint16_t effectType = party.tables().read<std::uint16_t>(
          kDAT_0031da3a_effectTypes + member * 6 + static_cast<std::uint32_t>(chosen) * 2);

      const std::int32_t previous = party.entitySlotAt(tableBase + member * 4);
      bool swap = true;
      if (onlyWhenTypeChanged && previous != kNoEntity &&
          environment.pool->slot(static_cast<std::size_t>(previous)).typeId00 ==
              static_cast<std::int16_t>(effectType))
      {
        swap = false;
      }
      std::int32_t spawned = previous;
      if (swap)
      {
        if (previous != kNoEntity)
        {
          environment.pool->releaseSlot(static_cast<std::size_t>(previous));
        }
        spawned = FUN_00245a00_spawn_effect(environment, effectType);
        party.setEntitySlotAt(tableBase + member * 4, spawned);
      }
      if (spawned == kNoEntity)
      {
        return kNoEntity;
      }

      auto &effect = environment.pool->slot(static_cast<std::size_t>(spawned));
      if (attachToCaster)
      {
        effect.parentSlot192 = static_cast<std::int16_t>(casterSlot);
        const std::int16_t characterClass = party.tables().read<std::int16_t>(
            BattleTables::partyRecord(member) + record::kClass00);
        if (characterClass == 1)
        {
          effect.attachBone194 = 0x12;
        }
        else if (characterClass == 4)
        {
          effect.attachBone194 = 0x0E;
        }
      }

      // +0x12C is the effect's attack power: the caster's, plus the per-slot
      // byte the party record took from the item's +0x07.
      //
      // **Only the kind-0 states do this on entry.** FUN_0024b7d0 (107) and
      // FUN_0024ac88 (105) stamp the power and the element block on the blade
      // as they spawn it; FUN_0024c058 (111) and FUN_0024c538 (113) do not --
      // their release states, FUN_0024bae0 and FUN_0024c910, write both at the
      // throw marker instead, off the slot that is selected by then.
      if (!assignHitParameters)
      {
        return spawned;
      }
      effect.attackPower12c = static_cast<std::uint16_t>(
          caster.attackPower12c +
          party.tables().read<std::int8_t>(BattleTables::partyRecord(member) + record::kSpellByte14 +
                                           chosen));
      // +0x198 points at the party record's four-byte element block for the
      // slot, which is what the hit test reads the element and power out of.
      effect.hitParameters198 = BattleTables::partyRecord(member) + record::kSpellBlock18 +
                                static_cast<std::uint32_t>(chosen) * 4;
      return spawned;
    }

    // ------------------------------------------------------------ the handlers
    //
    // Signature matches the original's: the entity and its +0x62, returning the
    // value to write back into +0x62.

    struct StateContext
    {
      const BattleUpdateEnvironment *environment;
      BattleParty *party;
      OriginalEntity *entity;
      std::size_t entitySlot;
      std::uint32_t member;
      std::uint32_t control;
    };

    using StateHandler = std::uint16_t (*)(const StateContext &, std::uint16_t);

    void setAction(const StateContext &context, std::uint8_t action)
    {
      context.party->tables().write<std::uint8_t>(context.control + control::kCurrentAction0f, action);
    }

    // LAB_0024a538 / LAB_0024a868 / LAB_0024cf18: `jr ra; move v0, zero`. States
    // 101, 103, 104 and 119 do nothing at all.
    // LAB_0024A538 (101), LAB_0024A868 (103 and 104) and LAB_0024CF18 (119)
    // are each two instructions, `jr ra; move v0, zero`. **They return zero,
    // and the return is the charge**: FUN_00249610 writes it straight back
    // into +0x62 and raises control block +0x38 bit 0 whenever it is not zero,
    // so handing the old value back would leave the pad locked out.
    std::uint16_t stateNothing(const StateContext &, std::uint16_t) { return 0; }

    // LAB_0024bd08 (state 116) and LAB_0024cef8 (state 118): end the action and
    // fall back to the battle-ready idle. Four instructions each.
    //
    //   DAT_00355cb8[3] = 6;  entity->+0x60 = 120;  [+0x06 &= 0xFFEF for 116]
    //
    // Both spell `move v0, zero` before the `jr ra`: the charge is spent.
    std::uint16_t stateEndAction116(const StateContext &context, std::uint16_t)
    {
      setAction(context, kActionIdle06);
      context.entity->state60 = 120;
      context.entity->flags06 = static_cast<std::uint16_t>(context.entity->flags06 & 0xFFEF);
      return 0;
    }
    std::uint16_t stateEndAction118(const StateContext &context, std::uint16_t)
    {
      setAction(context, kActionIdle06);
      context.entity->state60 = 120;
      return 0;
    }

    // FUN_0024cf20 (states 120 and 122), and FUN_0024d128 (121) which tail-calls
    // it. The battle-ready idle: hold the stance, and if the character has
    // drifted from where the control block last recorded it, hand over to the
    // walk-back state 108.
    std::uint16_t stateIdle120(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      auto &tables = context.party->tables();

      if (static_cast<std::int16_t>(entity.pendingDamageBe) < 0)
      {
        entity.pendingDamageBe = 0;
      }
      context.party->FUN_00249108_clear_turn_flags(context.member);

      // The control block's target is forced positive here, and to 1 when it is
      // zero -- a leftover of the enemy-side bookkeeping. With no enemies this
      // parks it at 1 rather than -1, so it is written exactly as the original
      // does and the no-target branch keys off `< 3` rather than off -1.
      std::int16_t target = tables.read<std::int16_t>(context.control + control::kTarget2c);
      if (target < 0)
      {
        target = static_cast<std::int16_t>(-target);
        tables.write<std::int16_t>(context.control + control::kTarget2c, target);
      }
      if (target == 0)
      {
        tables.write<std::int16_t>(context.control + control::kTarget2c, 1);
      }

      if ((entity.state60 & 0x4000) != 0 || (entity.flags06 & 0x10) != 0 ||
          entity.stateResetA4 == 0x7FFF)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        if ((entity.animationA0 != 2 && entity.animationA0 != 7) || (entity.flags06 & 0x10) != 0)
        {
          FUN_00248e98_set_animation_if_changed(entity, 2);
        }
      }
      if (tables.read<std::uint32_t>(kDAT_0031da6c_memberFlags + context.member * 4) != 0)
      {
        FUN_00248e98_set_animation_if_changed(entity, 6);
      }
      if ((entity.flags06 & 1) != 0)
      {
        entity.state60 = 0x4078;
        setAction(context, kActionIdle06);
      }

      // The walk-back timer lives in party record +0x28 + 0x1A. While it runs
      // nothing else happens; when it expires and the character has drifted
      // more than fGpffff8844 from its recorded spot, state 108 walks it home.
      const std::uint32_t timerAt = BattleTables::partyRecord(context.member) + record::kReturnTimer42;
      const std::int16_t walkTimer = tables.read<std::int16_t>(timerAt);
      if (walkTimer != 0)
      {
        const std::uint16_t stepped =
            FUN_00248e58_step_timer(static_cast<std::uint16_t>(walkTimer),
                                    context.environment->frameTicks);
        tables.write<std::int16_t>(timerAt, static_cast<std::int16_t>(stepped));
        if (stepped != 0)
        {
          return 0;
        }
      }
      tables.write<std::int16_t>(timerAt, FUN_00248e48_arm_timer(0x3C));

      const float homeX =
          static_cast<float>(tables.read<std::int16_t>(context.control + control::kPosX14)) / 10.0f;
      const float homeZ =
          static_cast<float>(tables.read<std::int16_t>(context.control + control::kPosY16)) / 10.0f;
      const float distance = std::hypot(homeZ - entity.positionZ24, homeX - entity.positionX20);
      // fGpffff8844 at 0x003527B4, read out of SLUS_200.11: **0.2**, not the
      // 0.3 this used to carry. FUN_0024CF20:0x24D0E4 loads it and runs
      // `c.olt.s threshold, distance`, so anything at or inside 0.2 counts as
      // already home.
      if (distance <= kFGpffff8844_driftThreshold)
      {
        return 0;
      }
      entity.state60 = 0x406C;
      setAction(context, kActionRecover87);
      return 1;
    }

    // FUN_0024a870 (state 108): the walk back to the mark. **Every attack ends
    // here**, and until it was ported the character stopped dead in its last
    // animation frame and stopped taking input entirely -- FUN_002462c8 returns
    // on `current == 0x87` before it reads a single button, so a state 108 that
    // never finishes is a soft lock.
    //
    // Control block +0x14/+0x16/+0x18 is where the member stood when the battle
    // started, in tenths. The state measures how far the character has drifted
    // from it and takes one of two exits:
    //
    //   under fGpffff8810 (0.2)  -> state 120 straight away, action 6
    //   at or over it            -> a three-point path walk home, then 120
    //
    // Swinging in place with no target moves nobody, so the no-target case takes
    // the first exit on its first frame. The walk is the other half and it is
    // what a real approach needs.
    std::uint16_t stateWalkBack108(const StateContext &context, std::uint16_t charge)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      auto &tables = party.tables();

      const auto endInIdle = [&](std::uint16_t state) {
        entity.state60 = state;
        setAction(context, kActionIdle06);
      };

      // DAT_0031da0c bit 0 is the option that turns the return walk off; with it
      // set the character simply stands where it is.
      if ((tables.read<std::uint32_t>(kDAT_0031da0c_memberFlags2 + context.member * 4) & 1) != 0)
      {
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        entity.state60 = 0x78;
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFF7);
        setAction(context, kActionIdle06);
        return 0;
      }

      const float homeX =
          static_cast<float>(tables.read<std::int16_t>(context.control + control::kPosX14)) / 10.0f;
      const float homeZ =
          static_cast<float>(tables.read<std::int16_t>(context.control + control::kPosY16)) / 10.0f;
      const float homeY =
          static_cast<float>(tables.read<std::int16_t>(context.control + control::kPosZ18)) / 10.0f;

      if ((entity.state60 & 0x4000) != 0)
      {
        // ---- entry ----
        const float distance =
            std::hypot(homeZ - entity.positionZ24, homeX - entity.positionX20);
        if (distance >= kDAT_00352780_returnDistance)
        {
          if (context.environment->paths == nullptr)
          {
            entity.state60 = 0x4078;
            entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
            setAction(context, kActionIdle06);
            return 0;
          }
          orphen::ported::psm2::Vec3 mid{(entity.positionX20 + homeX) * 0.5f,
                                        (entity.positionZ24 + homeZ) * 0.5f,
                                        (entity.positionY28 + homeY) * 0.5f};
          // Walk under 1.5 units, run over it -- and between 1.5 and 2.0 the
          // original sets the run animation, arcs the midpoint, then puts the
          // walk back. Transcribed rather than tidied: the arc and the +0x04
          // bit are what that band actually gets.
          FUN_00248ee0_set_animation(entity, 0x37);
          if (distance > 1.5f)
          {
            FUN_00248ee0_set_animation(entity, 0x0C);
            entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 8);
            mid.z += std::min(distance, 8.0f) * 0.125f;
            if (distance < 2.0f)
            {
              FUN_00248ee0_set_animation(entity, 0x37);
            }
          }
          const std::uint16_t duration =
              static_cast<std::uint16_t>(static_cast<std::int32_t>(distance * 200.0f));
          const int started = context.environment->paths->FUN_0024a870_start_return_walk(
              context.entitySlot,
              orphen::ported::psm2::Vec3{entity.positionX20, entity.positionZ24, entity.positionY28},
              mid, orphen::ported::psm2::Vec3{homeX, homeZ, homeY}, duration,
              (entity.halfword04 & 8) != 0);
          if (started != 0)
          {
            entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
            entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEF);
          }
          // Either way the state stays 108 and the action is untouched: a full
          // path table simply retries next frame.
          return 1;
        }
        // Close enough. Straight to the battle idle.
        entity.state60 = 0x4078;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        setAction(context, kActionIdle06);
        return 0;
      }

      // ---- walking ----
      const int progress = context.environment->paths != nullptr
                               ? context.environment->paths->FUN_002445c8_progress(context.entitySlot)
                               : 0;
      const float distance = std::hypot(homeZ - entity.positionZ24, homeX - entity.positionX20);
      if (distance > kDAT_00352784_audibleDistance)
      {
        // +0x04 bit 0 is "make noise": footsteps only on a walk long enough to
        // be worth hearing.
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 1);
      }
      // The last fifth of the walk drops the run into its slow-down. A raw write,
      // not FUN_00248ee0 -- the timeline must not restart.
      if (progress < 500 && entity.animationA0 == 0x0C)
      {
        entity.animationA0 = 0x0D;
      }
      if (progress != 0)
      {
        return 1;
      }

      // Arrived.
      FUN_00248ee0_set_animation(entity, entity.animationA0 == 0x0D ? 0x10 : 2);
      if (distance > kDAT_00352788_settleDistance)
      {
        tables.write<std::int16_t>(BattleTables::partyRecord(context.member) + record::kReturnTimer42,
                                   FUN_00248e48_arm_timer(0x3C));
      }
      entity.state60 = 0x78;
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFF6);
      endInIdle(0x78);
      (void)charge;
      return 0;
    }

    // FUN_0024b7d0 (state 107): the kind-0 charge, which with the shipped
    // loadout is Cross holding Sword of the Fallen Devil.
    //
    // On entry it swaps the attack entity for the one this slot names, hangs it
    // off the hand, plays animation 0x33 and resets the charge accumulator.
    // After that it does nothing per frame *except* grow the effect: the blade
    // **elongates** as the charge builds, because +0x150 -- the effect's Z
    // scale, its length -- is written straight from the charge level.
    std::uint16_t stateChargeAttack107(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      auto &tables = party.tables();

      if (party.entitySlotAt(kDAT_0031daac_shieldEntity + context.member * 4) == kNoEntity)
      {
        entity.state60 = 0x4078;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        setAction(context, kActionIdle06);
        return 0;
      }

      if ((entity.state60 & 0x4000) != 0)
      {
        // Unconditional here, unlike state 105's, which only respawns when the
        // slot's type has changed under it.
        respawnSlotEffect(*context.environment, context.member, kDAT_0031da9c_attackEntity,
                          context.entitySlot, false, true);
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        FUN_00248e98_set_animation_if_changed(entity, 0x33);
        party.FUN_00249108_clear_turn_flags(context.member);

        // DAT_00355cb0[0..2] -- party record +0x28..+0x30 -- take the target's
        // world position at the instant the charge starts. State 106's approach
        // does not read it back; FUN_0023fd30's AI does.
        const std::int16_t target = tables.read<std::int16_t>(context.control + control::kTarget2c);
        if (target >= 0 &&
            static_cast<std::size_t>(target) < orphen::ported::entity::kEntitySlotCount)
        {
          const auto &at = context.environment->pool->slot(static_cast<std::size_t>(target));
          const std::uint32_t base = BattleTables::partyRecord(context.member) + record::kTargetPos28;
          tables.write<float>(base, at.positionX20);
          tables.write<float>(base + 4, at.positionZ24);
          tables.write<float>(base + 8, at.positionY28);
        }
      }

      // +0xAA bit 0x800 is the timeline marker the animation raises on the
      // frames the charge is allowed to build; +0x06 bit 2 is "the timeline
      // advanced this frame".
      if ((entity.flagsAa & 0x800) != 0 && (entity.flags06 & 4) != 0)
      {
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        // **The gate.** FUN_002d9b78 answers whether the caster's ground ring
        // is still open, and the charge only builds while it is -- exactly as
        // in states 111 and 113. Accumulating without asking is what let a held
        // Cross keep charging after the ring had closed.
        if (FUN_002d9b78_drive_cast_ring(*context.environment, context.member, true) != 0)
        {
          const std::int32_t attack =
              party.entitySlotAt(kDAT_0031da9c_attackEntity + context.member * 4);
          if (attack != kNoEntity)
          {
            auto &effect = context.environment->pool->slot(static_cast<std::size_t>(attack));
            if (static_cast<std::int16_t>(effect.animationA0) == 2)
            {
              FUN_00248ee0_set_animation(effect, 1);
            }
            FUN_00249128_accumulate_charge(party, context.member, context.environment->frameTicks);
            // FUN_00249270(entity, 6): the charge on a fine divisor, so the
            // blade grows continuously rather than in the four steps the 0x780
            // level moves in. 0x2580/6 + 700 = 2300, so a full charge is a
            // 2.3x-long blade.
            effect.scaleZ150 =
                static_cast<float>(static_cast<std::int16_t>(
                    FUN_00249270_charge(party, context.member, 6) + 700)) /
                1000.0f;
            effect.scale14c = 1.0f;
          }
        }
      }
      return 0;
    }

    // FUN_0024ac88 (state 105): the kind-0 release -- the swing that lands, and
    // the two follow-ups the player can chain onto it.
    //
    // **This handler is entered once per press, not once per swing.** Every
    // route into it goes through FUN_0024a360, which sets `state60 = 0x84 +
    // 0x3FE5` -- state 105 *with bit 0x4000*. So the restart bit is the press,
    // and the handler's first job is to tell a fresh entry from a re-press:
    //
    //   +0x06 bit 0x10 set   -> fresh: respawn the blade, arm the 60-frame
    //                          swing timer, clear the bit
    //   +0x06 bit 0x10 clear -> a re-press: step the animation chain
    //                          0x33 -> 0x30 -> 0x31, one slash per press
    //
    // and the third slash, 0x31, only chains back to the first while the entity
    // named by the blade's +0x19C is still alive -- with nothing to hit, three
    // slashes is the end of it.
    //
    // **The return value is the input lock**, not a charge. FUN_00249610 writes
    // it to +0x62 and raises control block +0x38 bit 0 whenever it is non-zero,
    // and FUN_002462c8 refuses a re-press while that bit is up. This handler
    // returns 0 in exactly one case: the animation has raised +0xAA bit 0x400,
    // the cancel window, and is not already on the last slash. That window is
    // what makes the follow-ups a timed input rather than a mash.
    std::uint16_t stateFireAttack105(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      auto &tables = party.tables();
      const std::uint32_t recordBase = BattleTables::partyRecord(context.member);
      const std::uint8_t chosen = party.selectedSlot(static_cast<std::int16_t>(entity.byte95));
      const std::uint32_t attackAt = kDAT_0031da9c_attackEntity + context.member * 4;

      const auto attackEntity = [&]() -> OriginalEntity * {
        const std::int32_t slot = party.entitySlotAt(attackAt);
        return (slot == kNoEntity)
                   ? nullptr
                   : &context.environment->pool->slot(static_cast<std::size_t>(slot));
      };

      // Retire the blade and hand back to state 108, the walk home. Four call
      // sites in the original, all identical.
      const auto endSwing = [&] {
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        entity.state60 = 0x406C;
        setAction(context, kActionRecover87);
        if (OriginalEntity *effect = attackEntity())
        {
          FUN_00248ee0_set_animation(*effect, 2);
        }
      };

      // Advance one link of the swing chain. Reached from a re-press only.
      const auto advanceChain = [&] {
        if ((entity.flagsAa & 0x200) == 0 || (entity.flags06 & 5) == 0)
        {
          return;
        }
        if (entity.animationA0 == 0x33)
        {
          FUN_00248ee0_set_animation(entity, 0x30);
        }
        else if (entity.animationA0 == 0x30)
        {
          FUN_00248ee0_set_animation(entity, 0x31);
        }
        else
        {
          FUN_00248ee0_set_animation(entity, 0x33);
        }
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
      };

      if ((entity.flagsAa & 0x200) != 0 && (entity.flags06 & 5) != 0 &&
          (entity.state60 & 0x4000) == 0)
      {
        // The swing ran past its marker with no new press: park the blade.
        if (OriginalEntity *effect = attackEntity())
        {
          FUN_00248ee0_set_animation(*effect, 2);
        }
      }

      if ((entity.state60 & 0x4000) != 0)
      {
        // LAB_0024ad14. A press landed.
        tables.write<std::int16_t>(recordBase + record::kHitCounter40, 0);
        OriginalEntity *effect = attackEntity();
        bool freshEntry = true;
        if (effect != nullptr && static_cast<std::int16_t>(effect->animationA0) != 2 &&
            (entity.flags06 & 0x10) == 0)
        {
          freshEntry = false;
          bool chain = true;
          if (entity.animationA0 == 0x31)
          {
            // The last slash chains back to the first only while the thing the
            // blade is aimed at is still standing.
            chain = false;
            const std::int32_t aimed = effect->targetIndex19c;
            if (aimed >= 0 &&
                static_cast<std::size_t>(aimed) < orphen::ported::entity::kEntitySlotCount)
            {
              const auto &victim = context.environment->pool->slot(static_cast<std::size_t>(aimed));
              if (static_cast<std::int16_t>(victim.staggerTimer12a) >= 1 && victim.typeId00 != 0)
              {
                chain = true;
              }
            }
            if (!chain)
            {
              // Hold the press rather than spend it -- the next frame retries.
              entity.state60 = static_cast<std::uint16_t>(entity.state60 | 0x4000);
            }
          }
          if (chain)
          {
            advanceChain();
          }
        }

        if (freshEntry)
        {
          // ---- the first swing of the press chain ----
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEF);
          if (entity.animationA0 != 0x33)
          {
            FUN_00248e98_set_animation_if_changed(entity, 0x33);
          }
          // Wait for the animation timeline to actually start. Returning 1
          // keeps the input locked until it does.
          if (static_cast<std::int16_t>(entity.timelineCursorA8) < 2)
          {
            return 1;
          }
          entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);

          respawnSlotEffect(*context.environment, context.member, attackAt, context.entitySlot, true,
                            true);
          orphen::ported::entity::FUN_00215e48_clear_hit_set(entity);
          effect = attackEntity();
          if (effect != nullptr)
          {
            orphen::ported::entity::FUN_00215e48_clear_hit_set(*effect);
          }
          // 60 frames is how long the swing has to connect before the character
          // gives up and walks back.
          tables.write<std::int16_t>(recordBase + record::kSwingTimer3e,
                                     FUN_00248e48_arm_timer(0x3C));
          if (effect != nullptr && static_cast<std::int16_t>(effect->animationA0) == 2)
          {
            FUN_00248ee0_set_animation(*effect, 1);
          }

          // The blade remembers what it was swung at, and the control block's
          // target goes negative to mark "committed".
          const std::int16_t target = tables.read<std::int16_t>(context.control + control::kTarget2c);
          if (target >= 1)
          {
            tables.write<std::int16_t>(context.control + control::kTarget2c,
                                       static_cast<std::int16_t>(-target));
          }
          if (effect != nullptr)
          {
            effect->targetIndex19c = (target < 1) ? -static_cast<std::int32_t>(target)
                                                  : static_cast<std::int32_t>(target);
          }

          // A charge past level 4 asks FUN_0023f620 for the heavy-swing count.
          if (FUN_00249270_charge(party, context.member, 0x780) > 4)
          {
            party.FUN_0023f620_count(0, static_cast<std::int8_t>(entity.byte95));
          }
          if (effect != nullptr)
          {
            // The blade keeps the length the charge gave it.
            effect->scaleZ150 =
                static_cast<float>(static_cast<std::int16_t>(
                    FUN_00249270_charge(party, context.member, 6) + 700)) /
                1000.0f;
            effect->scale14c = 1.0f;
          }
        }
      }

      // ---- LAB_0024b0bc: every frame, whichever way we got here ----

      // The spell block's fourth byte is the attack id, and it names which of
      // the three slashes landed the hit.
      const std::uint32_t attackIdAt = recordBase + record::kSpellBlock18 + chosen * 4u + 3u;
      if (entity.animationA0 == 0x33)
      {
        tables.write<std::uint8_t>(attackIdAt, 0x19);
      }
      else if (entity.animationA0 == 0x30)
      {
        tables.write<std::uint8_t>(attackIdAt, 0x1A);
      }
      else if (entity.animationA0 == 0x31)
      {
        tables.write<std::uint8_t>(attackIdAt, 0x1B);
      }

      // +0xAA bit 0x100 is the swing's own whoosh marker.
      if ((entity.flagsAa & 0x100) != 0 && (entity.flags06 & 4) != 0)
      {
        if (context.environment->FUN_00267d38_play_at_entity)
        {
          context.environment->FUN_00267d38_play_at_entity(0xCA, context.entitySlot);
        }
        if (OriginalEntity *effect = attackEntity())
        {
          orphen::ported::entity::FUN_00215e48_clear_hit_set(*effect);
        }
      }

      // Words 0..7 of the blade's already-hit set: any bit means this swing
      // connected, and connecting buys another 60 frames.
      if (OriginalEntity *effect = attackEntity())
      {
        std::uint32_t hits = 0;
        for (std::size_t index = 0; index < 8; ++index)
        {
          hits |= effect->alreadyHitD0[index];
        }
        if (hits != 0)
        {
          tables.write<std::int16_t>(recordBase + record::kSwingTimer3e,
                                     FUN_00248e48_arm_timer(0x3C));
        }
      }
      // The third slash is the last one: no more waiting after it.
      if (entity.animationA0 == 0x31)
      {
        tables.write<std::int16_t>(recordBase + record::kSwingTimer3e, 0);
      }
      const std::int16_t swingTimer = tables.read<std::int16_t>(recordBase + record::kSwingTimer3e);
      if (swingTimer != 0)
      {
        const std::uint16_t stepped = FUN_00248e58_step_timer(
            static_cast<std::uint16_t>(swingTimer), context.environment->frameTicks);
        tables.write<std::int16_t>(recordBase + record::kSwingTimer3e,
                                   static_cast<std::int16_t>(stepped));
        if (stepped == 0)
        {
          endSwing();
          return 1;
        }
      }

      // The player's own hit-stop on the final slash: sixteen frames of freeze
      // plus the pad rumble the port has no motor for. +0x40 is the countdown.
      if (entity.byte95 == 1)
      {
        const std::uint32_t holdAt = recordBase + record::kHitCounter40;
        const bool marker = entity.animationA0 == 0x31 && (entity.flags06 & 4) != 0 &&
                            (entity.flagsAa & 0x800) != 0;
        std::int16_t hold = tables.read<std::int16_t>(holdAt);
        if (marker && hold == 0 && (entity.flags06 & 0x10) == 0)
        {
          party.FUN_0023f620_count(1, 1);
          // uGpffffaf1c / uGpffffaf1e = 0x10: both rumble motors. No motor here.
          hold = 0x10;
          tables.write<std::int16_t>(holdAt, hold);
        }
        if (hold != 0)
        {
          tables.write<std::int16_t>(holdAt, static_cast<std::int16_t>(hold - 1));
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        }
        else
        {
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEF);
        }
      }

      const std::uint16_t animation = entity.animationA0;
      if (animation == 0x31)
      {
        if (entity.timelineCursorA8 == 10 && (entity.flags06 & 4) != 0)
        {
          if (OriginalEntity *effect = attackEntity())
          {
            FUN_00248ee0_set_animation(*effect, 2);
          }
        }
        if (entity.animationA0 == 0x31 && (entity.flagsAa & 0x200) != 0 &&
            (entity.flags06 & 4) != 0)
        {
          entity.state60 = 0x406C;
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
          setAction(context, kActionRecover87);
          return 1;
        }
      }

      if ((entity.flags06 & 1) != 0)
      {
        endSwing();
        return 1;
      }
      // **The cancel window.** Only here does the handler unlock the input.
      if ((entity.flagsAa & 0x400) == 0 || animation == 0x31)
      {
        return 1;
      }
      return ((entity.state60 & 0x4000) != 0) ? 1 : 0;
    }

    // FUN_0024b410 (state 106): the charge across the arena, between releasing
    // a held Cross and the swing landing.
    //
    // With a target it runs the character at it -- animation 8, a travel timer
    // in +0x62 sized by the distance, and a velocity along +0x5C every frame --
    // and asks for the swing when it arrives inside 0.7 units, when the target
    // drifts outside a +/-30 degree cone, when a wall stops it, or when the
    // timer runs out. The player can cut it short at any point: FUN_002462c8's
    // action-0x85 arm turns a press into a pending 0x84, which is the swing.
    //
    // **With no target it is a single frame.** State 120 forces control block
    // +0x2C to 1 when it is zero, this state negates it to -1, and the read
    // back below negates it again to 1, which fails `< 2` and asks for the
    // swing immediately. That is why Orphen swings in place with nothing locked
    // on -- it is the original's own arithmetic, not a stub.
    std::uint16_t stateApproach106(const StateContext &context, std::uint16_t charge)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      auto &tables = party.tables();
      const std::uint32_t targetAt = context.control + control::kTarget2c;

      const auto requestSwing = [&] {
        tables.write<std::uint8_t>(context.control + control::kPendingAction0e, 0x84);
      };
      const auto poolEntity = [&](std::int32_t slot) -> const OriginalEntity * {
        if (slot < 0 || static_cast<std::size_t>(slot) >= orphen::ported::entity::kEntitySlotCount)
        {
          return nullptr;
        }
        return &context.environment->pool->slot(static_cast<std::size_t>(slot));
      };

      if ((tables.read<std::uint32_t>(kDAT_0031da0c_memberFlags2 + context.member * 4) & 3) != 0)
      {
        requestSwing();
        return 0;
      }
      if (party.entitySlotAt(kDAT_0031da9c_attackEntity + context.member * 4) == kNoEntity)
      {
        entity.state60 = 0x406C;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        setAction(context, kActionRecover87);
        return 1;
      }

      // Footsteps on timeline frames 2 and 8 of the run cycle.
      if ((entity.timelineCursorA8 == 2 || entity.timelineCursorA8 == 8) &&
          (entity.flags06 & 8) != 0 && context.environment->FUN_00267d38_play_at_entity)
      {
        const std::optional<std::uint32_t> terrain =
            context.environment->FUN_00255d88_terrain_word
                ? context.environment->FUN_00255d88_terrain_word(context.entitySlot)
                : std::nullopt;
        context.environment->FUN_00267d38_play_at_entity(
            orphen::ported::entity::FUN_00255d88_surface_cue(
                entity.typeId00, terrain, entity.interactTarget68 >= 0,
                orphen::ported::entity::SurfaceSoundKind::Run),
            context.entitySlot);
      }

      const std::int16_t characterClass =
          tables.read<std::int16_t>(BattleTables::partyRecord(context.member) + record::kClass00);

      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        FUN_00248e98_set_animation_if_changed(entity, (characterClass == 6) ? 0xC5 : 8);
        const std::int16_t target = tables.read<std::int16_t>(targetAt);
        if (target < 1)
        {
          requestSwing();
          return 0;
        }
        tables.write<std::int16_t>(targetAt, static_cast<std::int16_t>(-target));
        // fGpffff8848 = 0.064, which is exactly the per-frame step below at the
        // nominal 0x20 ticks -- so this division is "distance, in frames".
        if (const OriginalEntity *at = poolEntity(target))
        {
          const float distance = std::hypot(at->positionZ24 - entity.positionZ24,
                                            at->positionX20 - entity.positionX20);
          charge = static_cast<std::uint16_t>(FUN_00248e48_arm_timer(
              static_cast<std::int32_t>(distance / kDAT_0035278c_stepPerFrame)));
        }
      }

      const std::uint16_t stored = tables.read<std::uint16_t>(targetAt);
      if (stored != 0)
      {
        const std::int32_t aimed =
            static_cast<std::int32_t>(-(static_cast<std::int32_t>(stored) << 16)) >> 16;
        if (aimed < 2)
        {
          requestSwing();
          return 0;
        }
        const OriginalEntity *at = poolEntity(aimed);
        if (at == nullptr)
        {
          requestSwing();
          return 0;
        }
        const float distance =
            std::hypot(at->positionZ24 - entity.positionZ24, at->positionX20 - entity.positionX20);
        if (distance < kDAT_00352790_arriveDistance)
        {
          // Arrived. Swing, and hop if the target is standing above us.
          requestSwing();
          const float rise = at->positionY28 - entity.positionY28;
          if (rise > 2.0f)
          {
            entity.verticalVelocity44 = kDAT_00352794_hopVelocity;
          }
          if (rise > entity.height58 + kDAT_00352798_stepUp)
          {
            float lift = at->positionY28 - (entity.positionY28 + entity.height58);
            if (characterClass == 5)
            {
              lift += 2.5f;
            }
            entity.verticalVelocity44 = lift / 240.0f + entity.verticalAcceleration48 * 60.0f +
                                        entity.verticalAcceleration48 * 4.0f;
          }
          return 0;
        }
        // The target has moved out of the cone the run was started along.
        const float toTarget = std::atan2(at->positionZ24 - entity.positionZ24,
                                          at->positionX20 - entity.positionX20);
        const float delta =
            orphen::ported::model::FUN_002166e8_angle_delta(entity.facingRadians5c, toTarget);
        if (delta < kDAT_0035279c_coneLow || delta > kDAT_003527a0_coneHigh)
        {
          requestSwing();
          return 0;
        }
      }

      // +0x0C bits 0x262 are the physics results that mean "blocked": run into
      // a wall and the approach ends in a swing rather than a shove.
      if ((entity.collisionFlags0c & 0x262u) == 0)
      {
        charge = FUN_00248e58_step_timer(charge, context.environment->frameTicks);
        if (charge != 0)
        {
          const std::int32_t ticks = static_cast<std::int32_t>(context.environment->frameTicks);
          const float speed =
              static_cast<float>((ticks < 0 ? ticks + 15 : ticks) >> 4) * kDAT_003527a4_stepPerTick;
          entity.desiredDeltaX30 = speed * std::cos(entity.facingRadians5c);
          entity.desiredDeltaZ34 = speed * std::sin(entity.facingRadians5c);
          return charge;
        }
      }
      requestSwing();
      return 0;
    }

    // FUN_0024bae0 (state 109) -- and the tail of FUN_0024c3e0 (112) and
    // FUN_0024c4e0 (110), both of which end by calling it. The spell *release*:
    // the frame the timeline reaches its throw marker, the effect entity is
    // handed the charge level and cut loose.
    std::uint16_t stateReleaseSpell109(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      const std::int32_t shield = party.entitySlotAt(kDAT_0031daac_shieldEntity + context.member * 4);
      if (shield == kNoEntity)
      {
        entity.state60 = 0x4078;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        setAction(context, kActionIdle06);
        return 0;
      }
      auto &effect = context.environment->pool->slot(static_cast<std::size_t>(shield));

      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        FUN_00248e98_set_animation_if_changed(entity, 0x14);
        // FUN_00215e48: forget whatever the previous cast already hit.
        orphen::ported::entity::FUN_00215e48_clear_hit_set(entity);
      }

      // +0xAA bit 0x100 is the throw marker.
      if ((entity.flagsAa & 0x100) != 0 && (entity.flags06 & 4) != 0)
      {
        const std::uint8_t chosen = party.selectedSlot(static_cast<std::int16_t>(entity.byte95));
        const std::uint32_t recordBase = BattleTables::partyRecord(context.member);
        effect.attackPower12c = static_cast<std::uint16_t>(
            entity.attackPower12c +
            party.tables().read<std::int8_t>(recordBase + record::kSpellByte14 + chosen));
        effect.hitParameters198 =
            recordBase + record::kSpellBlock18 + static_cast<std::uint32_t>(chosen) * 4;
        effect.state60 = 1;
        // **The charge level.** FUN_00249270(entity, 0x780) is 0..4, and
        // `(level + 1) - 1` puts it into the effect's +0x94 -- the projectile
        // count for Hand of Pyro, the blade length for a sword spell.
        effect.spawnParam94 =
            static_cast<std::uint8_t>(FUN_00249270_charge(party, context.member, 0x780));
        // FUN_0024bae0:38. Read-only here: it stops the ring pulsing without
        // resizing it, because the charge is about to be spent.
        FUN_002d9b78_drive_cast_ring(*context.environment, context.member, false);
      }

      // The clip has not raised its end flag yet, so the cast is still
      // running: a non-zero return holds control block +0x38 bit 0 up and
      // the pad stays locked out until it lands.
      if ((entity.flags06 & 1) == 0)
      {
        return 1;
      }
      if (effect.animationA0 != 2)
      {
        FUN_00248ee0_set_animation(effect, 2);
        effect.halfword08 = static_cast<std::uint16_t>(effect.halfword08 | 0x10);
      }
      setAction(context, kActionIdle06);
      const std::uint32_t roll =
          context.environment->FUN_00216868_random ? context.environment->FUN_00216868_random() : 0;
      entity.animationA0 = (roll & 1) ? 0x13 : 0x2F;
      entity.state60 = 120;
      setAction(context, kActionIdle06);
      return 0;
    }

    // FUN_0024c058 (state 111): the kind > 0 hold -- Triangle with Hand of
    // Pyro. Same shape as 107: swap the effect in on entry, then accumulate.
    std::uint16_t stateChargeSpellA111(const StateContext &context, std::uint16_t charge)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      if (party.entitySlotAt(kDAT_0031daac_shieldEntity + context.member * 4) == kNoEntity)
      {
        entity.state60 = 0x4078;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        setAction(context, kActionIdle06);
        return 0;
      }

      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        respawnSlotEffect(*context.environment, context.member, kDAT_0031daac_shieldEntity,
                          context.entitySlot, false, false);
        FUN_00248e98_set_animation_if_changed(entity, 0x14);
        // :37-40. Only a voiced character arms the spell voice.
        if (FUN_00249348_is_voiced_player(party, entity))
        {
          party.tables().write<std::int16_t>(
              kDAT_0031da60_voiceState + party.selectedSlot(static_cast<std::int16_t>(entity.byte95)) * 2,
              1);
        }
        party.FUN_00249108_clear_turn_flags(context.member);
      }

      // :60-76. The bank load walks whether or not the charge is building.
      const std::uint32_t voiceSlot = party.selectedSlot(static_cast<std::int16_t>(entity.byte95));
      if (FUN_00249348_is_voiced_player(party, entity))
      {
        FUN_0024c058_step_spell_voice(*context.environment, voiceSlot);
      }

      if ((entity.flagsAa & 0x800) != 0 && (entity.flags06 & 4) != 0)
      {
        const std::int32_t shield =
            party.entitySlotAt(kDAT_0031daac_shieldEntity + context.member * 4);
        if (entity.animationA0 == 0x14 && (entity.flags06 & 0x10) == 0 && shield != kNoEntity)
        {
          auto &effect = context.environment->pool->slot(static_cast<std::size_t>(shield));
          FUN_00248ee0_set_animation(effect, 1);
          effect.halfword08 = static_cast<std::uint16_t>(effect.halfword08 | 0x10);
        }
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        // FUN_0024c058:95. The charge builds only while the ground ring is
        // open; FUN_002d9b78 both resizes it and answers the gate.
        if (FUN_002d9b78_drive_cast_ring(*context.environment, context.member, true) != 0)
        {
          FUN_00249128_accumulate_charge(party, context.member, context.environment->frameTicks);
          // :98-103. The incantation, clip 0, on the first charge frame after
          // the bank has landed -- and only if nothing else is speaking, which
          // is what stops a spell talking over a cutscene line.
          if (FUN_00249348_is_voiced_player(party, entity) && entity.state60 != 0x6B &&
              party.tables().read<std::int16_t>(kDAT_0031da60_voiceState + voiceSlot * 2) == 3 &&
              context.environment->FUN_00206a90_voice_busy &&
              !context.environment->FUN_00206a90_voice_busy() &&
              context.environment->FUN_00206f08_play_voice &&
              context.environment->FUN_00206f08_play_voice(voiceSlot, 0))
          {
            party.tables().write<std::int16_t>(kDAT_0031da60_voiceState + voiceSlot * 2, 100);
          }
        }
      }
      // FUN_0024c058 ends `jr ra; move v0, zero` -- the charge halfword is not
      // what it hands back.
      return 0;
    }

    // FUN_0024c3e0 (state 112): the kind > 0 release. Its own body is the
    // voice-line bookkeeping; the work is FUN_0024bae0, which it tail-calls.
    std::uint16_t stateReleaseSpellA112(const StateContext &context, std::uint16_t charge)
    {
      auto &entity = *context.entity;
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEF);
      if (entity.timelineCursorA8 == 10 && (entity.flags06 & 4) != 0 &&
          FUN_00249348_is_voiced_player(*context.party, entity))
      {
        if (FUN_00249270_charge(*context.party, context.member, 0x780) > 4)
        {
          context.party->FUN_0023f620_count(3, static_cast<std::int8_t>(entity.byte95));
        }
        // :21-31. The release shout, clip 1 of the same bank. 101 means it was
        // spoken, 102 that something else had the voice and it was dropped --
        // the original does not queue it.
        BattleParty &party = *context.party;
        const std::uint32_t voiceSlot =
            party.selectedSlot(static_cast<std::int16_t>(entity.byte95));
        const std::uint32_t at = kDAT_0031da60_voiceState + voiceSlot * 2;
        if (party.tables().read<std::int16_t>(at) == 100)
        {
          const bool busy = context.environment->FUN_00206a90_voice_busy &&
                            context.environment->FUN_00206a90_voice_busy();
          if (!busy)
          {
            if (context.environment->FUN_00206f08_play_voice)
            {
              context.environment->FUN_00206f08_play_voice(voiceSlot, 1);
            }
            party.tables().write<std::int16_t>(at, 0x65);
          }
          else
          {
            party.tables().write<std::int16_t>(at, 0x66);
          }
        }
      }
      return stateReleaseSpell109(context, charge);
    }

    // FUN_0024c538 (state 113): the kind < 0 hold -- Circle with Bite of
    // Lightning. It looks like state 111 and it is not: **111 captures the
    // target position once, on entry; 113 tracks it every frame until the cast
    // pose lands**, and it gates on +0xAA bits 0x200/0x400 rather than 111's
    // 0x800.
    //
    // The thing that makes the difference legible is party record +0x45, which
    // is a **frame number, not a flag**. It starts at -1. When the cast
    // animation raises +0xAA bit 0x200 the state copies the animation cursor
    // +0xA8 into it, halved; from then on the last line writes it back into
    // +0xA8 every frame, which is what freezes the character in the cast pose
    // for as long as Circle is held. Nothing charges before that: while +0x45
    // is -1 the state is still steering the landing spot onto the target.
    std::uint16_t stateChargeSpellB113(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      auto &tables = party.tables();
      if (party.entitySlotAt(kDAT_0031daac_shieldEntity + context.member * 4) == kNoEntity)
      {
        entity.state60 = 0x4078;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        setAction(context, kActionIdle06);
        return 0;
      }

      const std::uint32_t voiceSlot = party.selectedSlot(static_cast<std::int16_t>(entity.byte95));
      const std::uint32_t recordBase = BattleTables::partyRecord(context.member);
      const std::uint32_t aimAt = recordBase + record::kAimMarker45;

      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        const std::int32_t shield =
            respawnSlotEffect(*context.environment, context.member, kDAT_0031daac_shieldEntity,
                              context.entitySlot, false, false);
        FUN_00248e98_set_animation_if_changed(entity, 0x3A);
        // :37-40. Ask for the spell voice bank, exactly as 111 does.
        if (FUN_00249348_is_voiced_player(party, entity))
        {
          tables.write<std::int16_t>(kDAT_0031da60_voiceState + voiceSlot * 2, 1);
        }
        party.FUN_00249108_clear_turn_flags(context.member);
        tables.write<std::int8_t>(aimAt, -1);
        if (shield != kNoEntity)
        {
          auto &effect = context.environment->pool->slot(static_cast<std::size_t>(shield));
          FUN_00248ee0_set_animation(effect, 1);
          effect.halfword08 = static_cast<std::uint16_t>(effect.halfword08 | 0x10);
        }
      }

      // +0xAA bit 0x200: the cast pose has arrived. Half the cursor, because
      // the pin below doubles it again.
      if ((entity.flagsAa & 0x200) != 0)
      {
        tables.write<std::int8_t>(
            aimAt, static_cast<std::int8_t>(static_cast<std::int16_t>(entity.timelineCursorA8) / 2));
      }

      if (tables.read<std::int8_t>(aimAt) == -1)
      {
        // Still aiming. The landing spot follows the target; FUN_002493f0 reads
        // it back out of the same three floats.
        const std::int16_t target = tables.read<std::int16_t>(context.control + control::kTarget2c);
        if (target >= 0 &&
            static_cast<std::size_t>(target) < orphen::ported::entity::kEntitySlotCount)
        {
          const auto &body = context.environment->pool->slot(static_cast<std::size_t>(target));
          tables.write<float>(recordBase + record::kTargetPos28 + 0, body.positionX20);
          tables.write<float>(recordBase + record::kTargetPos28 + 4, body.positionZ24);
          tables.write<float>(recordBase + record::kTargetPos28 + 8, body.positionY28);
        }
        // With no enemy table the target is -1 and the original indexes the
        // pool one stride *below* slot 0. What it copies there is never read --
        // FUN_002493f0 takes its no-target branch on the same -1 -- so the port
        // simply leaves the three floats alone rather than reproducing a read
        // off the front of the pool.
      }
      else
      {
        FUN_00249128_accumulate_charge(party, context.member, context.environment->frameTicks);
      }

      // :78-90. The bank load walks whether or not the charge is building.
      if (FUN_00249348_is_voiced_player(party, entity))
      {
        FUN_0024c058_step_spell_voice(*context.environment, voiceSlot);
      }

      if (tables.read<std::int8_t>(aimAt) != -1)
      {
        // The ring gate, the same one 107 and 111 use: no incantation while the
        // ground ring is anything but open.
        if (FUN_002d9b78_drive_cast_ring(*context.environment, context.member, true) != 0 &&
            FUN_00249348_is_voiced_player(party, entity))
        {
          const std::uint32_t at = kDAT_0031da60_voiceState + voiceSlot * 2;
          if (tables.read<std::int16_t>(at) == 3 && context.environment->FUN_00206a90_voice_busy &&
              !context.environment->FUN_00206a90_voice_busy() &&
              context.environment->FUN_00206f08_play_voice &&
              context.environment->FUN_00206f08_play_voice(voiceSlot, 0))
          {
            tables.write<std::int16_t>(at, 100);
          }
        }
      }

      // The pose pin. +0x45 is read back as an *unsigned* byte here, which is
      // the original's own spelling.
      if ((entity.flagsAa & 0x400) != 0 && (entity.flags06 & 4) != 0)
      {
        entity.timelineCursorA8 =
            static_cast<std::uint16_t>(tables.read<std::uint8_t>(aimAt) << 1);
      }
      return 0;
    }

    // FUN_0024c910 (state 114): the kind < 0 release. **It does not tail-call
    // FUN_0024bae0** -- 112 does, 114 does not, and it is the only release
    // state that carries its own body. The differences are real: it holds
    // animation 0x3A rather than 0x14, it clears the *character's* hit set on
    // entry rather than the effect's, and its charge level runs 0..5 rather
    // than 0..4, because five is the summon.
    std::uint16_t stateReleaseSpellB114(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      auto &tables = party.tables();
      const std::int32_t shield =
          party.entitySlotAt(kDAT_0031daac_shieldEntity + context.member * 4);
      if (shield == kNoEntity)
      {
        entity.state60 = 0x4078;
        setAction(context, kActionIdle06);
        return 0;
      }
      auto &effect = context.environment->pool->slot(static_cast<std::size_t>(shield));

      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        FUN_00248e98_set_animation_if_changed(entity, 0x3A);
        // FUN_00215e48: forget whatever the previous cast already hit.
        orphen::ported::entity::FUN_00215e48_clear_hit_set(entity);
      }

      // The release shout, clip 1 of the same bank. 101 means it was spoken,
      // 102 that something else had the voice and it was dropped.
      if (FUN_00249348_is_voiced_player(party, entity))
      {
        const std::uint32_t voiceSlot =
            party.selectedSlot(static_cast<std::int16_t>(entity.byte95));
        const std::uint32_t at = kDAT_0031da60_voiceState + voiceSlot * 2;
        if (tables.read<std::int16_t>(at) == 100)
        {
          const bool busy = context.environment->FUN_00206a90_voice_busy &&
                            context.environment->FUN_00206a90_voice_busy();
          if (!busy)
          {
            if (context.environment->FUN_00206f08_play_voice)
            {
              context.environment->FUN_00206f08_play_voice(voiceSlot, 1);
            }
            tables.write<std::int16_t>(at, 0x65);
          }
          else
          {
            tables.write<std::int16_t>(at, 0x66);
          }
        }
      }

      // +0xAA bit 0x100 is the release marker.
      if ((entity.flagsAa & 0x100) != 0 && (entity.flags06 & 4) != 0)
      {
        // FUN_00249270(entity, 0x780) over a charge capped at 0x2580: **0..5**.
        // Five with a live target is the summon, which FUN_002de650 branches to
        // and which is not ported.
        const std::int32_t level = FUN_00249270_charge(party, context.member, 0x780);
        if (level >= 5)
        {
          party.FUN_0023f620_count(2, static_cast<std::int8_t>(entity.byte95));
        }
        const std::uint8_t chosen = party.selectedSlot(static_cast<std::int16_t>(entity.byte95));
        const std::uint32_t recordBase = BattleTables::partyRecord(context.member);
        effect.attackPower12c = static_cast<std::uint16_t>(
            entity.attackPower12c +
            tables.read<std::int8_t>(recordBase + record::kSpellByte14 + chosen));
        effect.hitParameters198 =
            recordBase + record::kSpellBlock18 + static_cast<std::uint32_t>(chosen) * 4;
        effect.state60 = 1; // <<< the trigger FUN_002deae8 waits on
        effect.spawnParam94 = static_cast<std::uint8_t>(level);
        // Read-only: stop the ring pulsing without resizing it.
        FUN_002d9b78_drive_cast_ring(*context.environment, context.member, false);
      }

      if ((entity.flags06 & 1) == 0)
      {
        // The animation is still running. A non-zero return raises control
        // block +0x38 bit 0, which is what locks the pad out mid-cast.
        return 1;
      }
      if (effect.animationA0 != 2)
      {
        FUN_00248ee0_set_animation(effect, 2);
        effect.halfword08 = static_cast<std::uint16_t>(effect.halfword08 | 0x10);
      }
      setAction(context, kActionIdle06);
      const std::uint32_t roll =
          context.environment->FUN_00216868_random ? context.environment->FUN_00216868_random() : 0;
      entity.animationA0 = (roll & 1) ? 0x13 : 0x2F;
      entity.state60 = 0x78;
      return 0;
    }

    // FUN_0024cba0 (state 117): the shield. Holds animation 0x3C, raises the
    // guard entity, and -- the part that matters for damage -- writes entity
    // +0x124, the guard arc FUN_00216140 tests an incoming hit against.
    std::uint16_t stateGuard117(const StateContext &context, std::uint16_t charge)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      const std::int32_t guard = party.entitySlotAt(kDAT_0031dabc_guardEntity + context.member * 4);

      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        FUN_00248e98_set_animation_if_changed(entity, 0x3C);
        if (guard != kNoEntity)
        {
          auto &shield = context.environment->pool->slot(static_cast<std::size_t>(guard));
          FUN_00248ee0_set_animation(shield, 1);
          shield.spawnParam94 = static_cast<std::uint8_t>(context.entitySlot);
          shield.halfword04 = static_cast<std::uint16_t>(shield.halfword04 | 0x11);
        }
        if (context.environment->FUN_00267d38_play_at_entity)
        {
          context.environment->FUN_00267d38_play_at_entity(0xE7, context.entitySlot);
        }
      }
      if (entity.animationA0 != 0x3C)
      {
        FUN_00248e98_set_animation_if_changed(entity, 0x3C);
      }
      // The action byte is forced back to 0x90 every frame, which is what stops
      // anything else claiming the character while the shield is up.
      if (party.tables().read<std::uint8_t>(context.control + control::kCurrentAction0f) != 0x90)
      {
        setAction(context, 0x90);
      }
      // uGpffff883c (0x003527AC). The guard arc: a hit arriving inside this
      // half-angle of the character's facing is negated by FUN_00216140. It is
      // pi, so the shield takes a blow from any direction. The port had 60
      // degrees here, which let side and rear hits through.
      entity.guardArc124 = kDAT_003527ac_guardArc;
      if ((entity.flags06 & 1) != 0)
      {
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
      }

      // :39-130. **A blocked hit has to be spent here.** FUN_00216140 left it
      // in +0xBE negated, and FUN_0024a360 drops every pending request while
      // +0xBE is non-zero -- the Square release included -- so leaving it
      // parked holds the shield up for good. That was the softlock.
      const auto blocked = static_cast<std::int16_t>(entity.pendingDamageBe);
      if (blocked == 0)
      {
        return 0;
      }
      if (context.environment->FUN_00267d38_play_at_entity)
      {
        context.environment->FUN_00267d38_play_at_entity(0xE8, context.entitySlot);
      }
      entity.hitSourceC0 = 0;
      entity.pendingDamageBe = 0;
      entity.freezeTimerBd = 0;

      // :48-74. The spark: a fresh 0x1C7, 0.2 in front of the character along
      // the bearing to whoever landed the blow, at half its height.
      const std::int32_t spark = context.environment->party != nullptr
                                     ? FUN_002d6c68_spawn(*context.environment, 0x1C7)
                                     : kNoEntity;
      if (spark != kNoEntity)
      {
        auto &effect = context.environment->pool->slot(static_cast<std::size_t>(spark));
        effect.halfword04 = static_cast<std::uint16_t>(effect.halfword04 | 0x10);
        float bearing = entity.facingRadians5c;
        if (entity.lastAttackerSlotCc >= 0 &&
            static_cast<std::size_t>(entity.lastAttackerSlotCc) <
                orphen::ported::entity::kEntitySlotCount)
        {
          const auto &attacker =
              context.environment->pool->slot(static_cast<std::size_t>(entity.lastAttackerSlotCc));
          if (attacker.positionZ24 != entity.positionZ24 ||
              attacker.positionX20 != entity.positionX20)
          {
            bearing = std::atan2(attacker.positionZ24 - entity.positionZ24,
                                 attacker.positionX20 - entity.positionX20);
          }
        }
        effect.facingRadians5c = bearing;
        effect.scaleZ150 = 1.0f;
        effect.scale14c = 1.0f;
        effect.positionX20 = std::cos(bearing) * kDAT_003527b0_sparkOffset + entity.positionX20;
        effect.halfword08 = static_cast<std::uint16_t>(effect.halfword08 | 0x80);
        effect.positionZ24 = std::sin(bearing) * kDAT_003527b0_sparkOffset + entity.positionZ24;
        const float height = entity.positionY28 + entity.height58 * 0.5f;
        effect.groundHeight4c = height;
        effect.positionY28 = height;
        effect.previousGroundHeight50 = height;
      }

      // :75-88. Half the blow leaks through, but only while the guard entity's
      // animation has its +0xAA bit 0x100 up; otherwise none of it does.
      std::int32_t leaked = blocked < 0 ? -blocked : blocked;
      const std::int32_t guardNow =
          party.entitySlotAt(kDAT_0031dabc_guardEntity + context.member * 4);
      const bool leaks =
          guardNow != kNoEntity &&
          (context.environment->pool->slot(static_cast<std::size_t>(guardNow)).flagsAa & 0x100) != 0;
      leaked = leaks ? static_cast<std::int16_t>(leaked / 2) : 0;

      if (leaked != 0)
      {
        // :92. FUN_0023bbd8(0, 9), the lead's hurt rumble -- no motor here.
        const auto hitPoints = static_cast<std::int16_t>(entity.staggerTimer12a);
        if (leaked < hitPoints)
        {
          if (spark != kNoEntity)
          {
            context.environment->pool->slot(static_cast<std::size_t>(spark)).animationA0 = 4;
          }
          // :103. The bar is armed with the leak, but nothing here takes it off
          // +0x12A -- the disassembly at 0x0024CE7C has no store to it.
          if (context.environment->FUN_002d5630_damage_bar)
          {
            context.environment->FUN_002d5630_damage_bar(
                false, hitPoints, static_cast<std::int16_t>(entity.maxHitPoints128), leaked);
          }
          return 0;
        }
        // :106-110. A leak that would kill is the full stagger, state 102.
        entity.pendingDamageBe = static_cast<std::uint16_t>(leaked);
        setAction(context, kActionStagger83);
        entity.state60 = 0x4066;
        return 1;
      }
      if (spark != kNoEntity)
      {
        context.environment->pool->slot(static_cast<std::size_t>(spark)).animationA0 = 3;
      }
      // :117-120. FUN_0023bbd8(0, 8) and uGpffffaf1c = 3 for the lead: the
      // clean-block rumble. No motor here.
      return 0;
    }

    // FUN_002d8b38: **arm a status.** Every party member owns a type 0x118 aura
    // entity, built with the rest of its effects at DAT_0031DA7C and parked
    // hidden; this un-hides it over the victim, tells it which status to draw
    // and how long for, and raises that status's bit in the member's
    // DAT_0031DA6C word -- which is the bit the command input already reads
    // (0x1000, confusion, is what makes a spell come out of the wrong slot).
    //
    // `height` is an offset added on top of the victim's own head. Status 5
    // additionally cancels the member's action through FUN_00249388, which this
    // slice does not reach because nothing that inflicts 5 is ported.
    void FUN_002d8b38_arm_status(const StateContext &context,
                                 float height,
                                 std::uint16_t ticks,
                                 std::int16_t status)
    {
      BattleParty &party = *context.party;
      const std::int32_t auraSlot =
          party.entitySlotAt(kDAT_0031da7c_auraEntity + context.member * 4);
      if (auraSlot == kNoEntity)
      {
        return;
      }
      auto &aura = context.environment->pool->slot(static_cast<std::size_t>(auraSlot));

      // FUN_00266098: hand the light slot back. Nothing in the battle module
      // allocates one for a type 0x118, so this only ever clears the sentinel;
      // the light table is not reachable from here for the same reason.
      aura.lightSlot195 = -1;

      const OriginalEntity &victim = *context.entity;
      aura.auraVictim198 = static_cast<std::uint16_t>(context.entitySlot & 0xFFu);
      // Coming back from hidden is what resets the scale; an aura already up
      // keeps whatever size it had grown to.
      if ((aura.halfword08 & 1u) != 0)
      {
        aura.scaleZ150 = 1.0f;
        aura.scale14c = 1.0f;
      }
      aura.positionX20 = victim.positionX20;
      aura.fadeRamp62 = ticks;
      aura.positionZ24 = victim.positionZ24;
      aura.staggerTimer12a = victim.staggerTimer12a;
      aura.flags06 = static_cast<std::uint16_t>(aura.flags06 & 0xFFEFu);
      aura.halfword08 = static_cast<std::uint16_t>(aura.halfword08 & 0xFFFEu);
      aura.auraHeight19c = height + kFGpffffa864_auraLift;
      const float top = victim.height58 + victim.positionY28 + height;
      aura.auraStatus19a = status;
      aura.groundHeight4c = top;
      aura.positionY28 = top;
      aura.previousGroundHeight50 = top;

      const std::uint32_t at = kDAT_0031da6c_memberFlags + context.member * 4u;
      party.tables().write<std::uint32_t>(
          at, party.tables().read<std::uint32_t>(at) |
                  (1u << (static_cast<std::uint32_t>(status) & 0x1Fu)));
    }

    // FUN_0024a190: **what a hit leaves behind.** The element halfword the hit
    // stamped on +0xC2 is not only damage -- seven of its bits are statuses, and
    // this is where they land. A member that already carries any status is
    // immune to a second one; otherwise the reaction byte at +0xBC is the odds,
    // as tenths, that the status is shrugged off.
    //
    // The two the two enemies in s14_e012 actually carry: the Maneater's spit
    // is 0x0200 -> status 9, and the flyer's shot is 0x1000 -> status 12, which
    // is the confusion bit FUN_002462c8 reads.
    std::uint32_t FUN_0024a190_apply_status(const StateContext &context)
    {
      auto &entity = *context.entity;
      // DAT_003555C7, the debug "no status effects" switch. Zero in a shipped
      // build and never written outside the debug menu.
      BattleParty &party = *context.party;
      if (party.tables().read<std::uint32_t>(kDAT_0031da6c_memberFlags + context.member * 4u) != 0)
      {
        entity.hitFlagsC2 = 0;
        return 1;
      }
      if ((entity.hitFlagsC2 & kFUN_0024a190_statusMask) == 0)
      {
        entity.hitFlagsC2 = 0;
        return 1;
      }

      // +0xBC is a resistance in tenths, capped at ten -- a reaction byte of 0
      // means two in ten, which is the default the hit records carry.
      std::uint32_t odds = 2;
      if (entity.hitReactionBc != 0)
      {
        odds = entity.hitReactionBc < 10 ? static_cast<std::uint32_t>(entity.hitReactionBc) : 10u;
      }
      const std::uint32_t rolled =
          (context.environment->FUN_00216868_random ? context.environment->FUN_00216868_random()
                                                    : 0u) &
          0xFFFFu;
      if (odds < rolled % 10u)
      {
        entity.hitReactionBc = 0;
        entity.hitFlagsC2 = 0;
        return 0;
      }

      // One bit, one status, and nothing else in the halfword is looked at.
      std::int16_t status = -1;
      switch (entity.hitFlagsC2)
      {
      case 0x0002: status = 1; break;
      case 0x0010: status = 4; break;
      case 0x0020: status = 5; break;
      case 0x0040: status = 6; break;
      case 0x0200: status = 9; break;
      case 0x0400: status = 10; break;
      case 0x1000: status = 12; break;
      default: break;
      }
      if (status >= 0)
      {
        FUN_002d8b38_arm_status(context, 0.0f, kFUN_0024a190_statusTicks, status);
      }
      entity.hitFlagsC2 = 0;
      return 1;
    }

    // FUN_0024a540 (state 102): **taking a hit, and dying of it.** Every other
    // class-1 state is something the player asked for; this is the one the game
    // puts them in. FUN_0024a360 routes here the moment +0xBE is non-zero, with
    // the restart bit set, and the first frame does all the work:
    //
    //   drain +0xBE out of +0x12A, and pick the reel from the reaction byte --
    //   0x12, or being off the ground, gives the knock-down (0x20) rather than
    //   the flinch (0x1C);
    //   raise the control block's +0x38 bit 0x800, and 0x400 as well when the
    //   hit crossed a fifth of the character's maximum -- that is the "this one
    //   hurt" flag the readout reads;
    //   at zero hit points, lie down and teleport to where the control block
    //   last recorded the character standing; otherwise roll for a status.
    //
    // The frames after it are the getting up: 0x20 down, 0x22 the push-up after
    // fifteen frames on the floor, 0x23 the stand, and finally state 108 with
    // action 0x87 -- the walk back to the recorded spot. **Without this the port
    // sat in state 102 forever the first time anything hit the player**, because
    // nothing else drains +0xBE and FUN_00216140 refuses a victim that still has
    // damage pending.
    std::uint16_t stateDamage102(const StateContext &context, std::uint16_t charge)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      BattleTables &tables = party.tables();
      const std::uint32_t control = context.control;
      const std::uint32_t recordDownTimer =
          BattleTables::partyRecord(context.member) + record::kDownTimer3e;

      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        // FUN_00206ce0: cut the line the character was speaking. Mixer-level;
        // the port reaches the engine only through FUN_00267d38.
        if (FUN_00249348_is_voiced_player(party, entity) &&
            context.environment->FUN_00206a90_voice_busy &&
            context.environment->FUN_00206a90_voice_busy())
        {
          // FUN_00206ce0()
        }
        if (entity.byte95 == 1)
        {
          // FUN_0023bbd8(0, 9): the lead's hurt rumble. No rumble path.
        }

        if (static_cast<std::int16_t>(entity.pendingDamageBe) >= 0)
        {
          if (entity.animationA0 != 0x1C && context.environment->FUN_00267d38_play_at_entity)
          {
            context.environment->FUN_00267d38_play_at_entity(kFUN_0024a540_hurtCue,
                                                             context.entitySlot);
          }
          // Reaction 0x12, or already off the ground, knocks the character
          // down; anything else is the flinch it can stand through.
          const bool knockedDown =
              entity.hitReactionBc == 0x12 || (entity.collisionFlags0c & 1u) == 0;
          FUN_00248e98_set_animation_if_changed(entity,
                                                knockedDown ? static_cast<std::uint16_t>(0x20)
                                                            : static_cast<std::uint16_t>(0x1C));

          const auto maximum = static_cast<std::int16_t>(entity.maxHitPoints128);
          const auto before = static_cast<std::int16_t>(entity.staggerTimer12a);
          const auto after = static_cast<std::int16_t>(
              static_cast<std::int32_t>(entity.staggerTimer12a) -
              static_cast<std::int32_t>(entity.pendingDamageBe));
          entity.staggerTimer12a = static_cast<std::uint16_t>(after);

          // A fifth of the maximum is one bar segment; crossing one raises
          // 0x400 on top of the 0x800 every hit raises.
          const std::int32_t band = maximum / 5;
          if (band != 0 && (after / band) < (before / band))
          {
            tables.write<std::uint32_t>(
                control + control::kFlags38,
                tables.read<std::uint32_t>(control + control::kFlags38) | 0x400u);
          }
          tables.write<std::uint32_t>(control + control::kFlags38,
                                      tables.read<std::uint32_t>(control + control::kFlags38) |
                                          0x800u);
          entity.freezeTimerBd = 0;

          if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
          {
            FUN_00248e98_set_animation_if_changed(entity, 0x20);
            entity.fadeLevel134 = 0x28;
            entity.positionX20 =
                static_cast<float>(tables.read<std::int16_t>(control + control::kPosX14)) / 10.0f;
            entity.positionZ24 =
                static_cast<float>(tables.read<std::int16_t>(control + control::kPosY16)) / 10.0f;
            entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFF7u);
            entity.positionY28 =
                static_cast<float>(tables.read<std::int16_t>(control + control::kPosZ18)) / 10.0f;
            if (entity.verticalVelocity44 == 0.0f)
            {
              entity.verticalVelocity44 = kDAT_0035277c_deathRise;
            }
          }
          else
          {
            FUN_0024a190_apply_status(context);
          }

          entity.hitReactionBc = 0;
          entity.hitSourceC0 = 0;
          entity.hitFlagsC2 = 0;
          entity.pendingDamageBe = 0;
        }
      }

      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        if ((entity.flags06 & 1u) != 0)
        {
          FUN_00248e98_set_animation_if_changed(entity, 0x21);
          return 1;
        }
        // Falls out of the original's if-chain to its single tail `return 1`.
        return 1;
      }

      if ((entity.collisionFlags0c & 1u) == 0)
      {
        // Still in the air: hold the knock-down pose and swallow the clip
        // events, so landing is what starts the recovery.
        FUN_00248e98_set_animation_if_changed(entity, 0x20);
        entity.flags06 = 0;
        return 1;
      }

      if (entity.animationA0 == 0x20)
      {
        FUN_00248e98_set_animation_if_changed(entity, 0x22);
        tables.write<std::uint16_t>(
            recordDownTimer, static_cast<std::uint16_t>(FUN_00248e48_arm_timer(0x0F)));
        return 1;
      }

      if (entity.animationA0 == 0x22)
      {
        const std::uint16_t timer = tables.read<std::uint16_t>(recordDownTimer);
        if (timer == 0)
        {
          if ((entity.flags06 & 1u) != 0)
          {
            FUN_00248e98_set_animation_if_changed(entity, 0x23);
            return 0;
          }
        }
        else
        {
          tables.write<std::uint16_t>(
              recordDownTimer,
              FUN_00248e58_step_timer(timer, context.environment->frameTicks));
        }
        return 0;
      }

      if ((entity.flags06 & 1u) != 0)
      {
        // The stand is over: state 108 walks back to the recorded spot, and
        // action 0x87 is what FUN_0024a360 turns straight back into idle.
        entity.state60 = 0x406C;
        entity.animationA0 = 2;
        tables.write<std::uint8_t>(control + control::kCurrentAction0f, kActionRecover87);
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEEu);
        tables.write<std::uint32_t>(control + control::kFlags38,
                                    tables.read<std::uint32_t>(control + control::kFlags38) &
                                        0xFFFFF3FFu);
      }
      return 0;
    }

    // FUN_0024bd30 (state 115): the **shield** hold -- the kind == -1 spells,
    // Shield of Immunity, Shield of Inferno and Armor of Purity. Unlike 111 and
    // 113 it does not charge; the effect entity is a barrier that stands until
    // something hits it, and the handler's whole body is what happens when
    // something does.
    //
    // Three ways out:
    //
    //   nothing hit it            +0x124 takes uGpffff8838, and the shield's own
    //                             animation reaching 2 asks for the release
    //   the element **matched**   the shield eats the blow: its state goes to 1,
    //                             the damage and its element are cleared, cue
    //                             0xD0 plays and the turn ends
    //   the element did not       the damage is **negated** -- +0xBE = -damage,
    //                             which is how a resisted hit is spelled -- and
    //                             the character drops straight back to idle
    //
    // The comparison is the party record's own element halfword for the equipped
    // slot against the hit's +0xC2, so a shield only stops what it is made for.
    std::uint16_t stateShieldHold115(const StateContext &context, std::uint16_t charge)
    {
      (void)charge;
      auto &entity = *context.entity;
      BattleParty &party = *context.party;

      if (party.entitySlotAt(kDAT_0031daac_shieldEntity + context.member * 4) == kNoEntity)
      {
        entity.state60 = 0x4078;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        setAction(context, kActionIdle06);
        return 0;
      }

      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        FUN_00248e98_set_animation_if_changed(entity, 0x14);
        const std::int32_t spawned =
            respawnSlotEffect(*context.environment, context.member, kDAT_0031daac_shieldEntity,
                              context.entitySlot, false, false, false);
        // FUN_0024BD30:32-39. **The four writes 111 and 113 do not do**, and
        // the barrier's behaviour needs all of them:
        //
        //   +0x94  the caster's pool slot -- LAB_002DE0B8 reads it every frame
        //          to ride the caster, where 111 and 113 use +0x192 instead
        //   the animation, which must be **1** (the rise). The barrier walks
        //          1 -> 0 -> 2 and state 115 ends the cast the moment it sees
        //          2, so spawning it at 0 releases on the very first frame --
        //          which is exactly what the port did before this line, and
        //          why all three shield demos played with nothing on screen
        //   +0x12C and +0x198, the power and element block for the slot,
        //          stamped here rather than at a release marker
        if (spawned != kNoEntity && context.environment->pool != nullptr)
        {
          auto &shieldEffect =
              context.environment->pool->slot(static_cast<std::size_t>(spawned));
          shieldEffect.spawnParam94 = static_cast<std::uint8_t>(context.entitySlot);
          FUN_00248ee0_set_animation(shieldEffect, 1);
          const std::uint32_t chosen =
              party.selectedSlot(static_cast<std::int16_t>(entity.byte95));
          const std::uint32_t shieldRecord = BattleTables::partyRecord(context.member);
          shieldEffect.attackPower12c = static_cast<std::uint16_t>(
              party.tables().read<std::int8_t>(shieldRecord + record::kSpellByte14 + chosen));
          shieldEffect.hitParameters198 = shieldRecord + record::kSpellBlock18 + chosen * 4;
        }
      }

      const std::uint32_t slot = party.selectedSlot(static_cast<std::int16_t>(entity.byte95));
      const std::uint32_t record = BattleTables::partyRecord(context.member);
      const std::int32_t shield =
          party.entitySlotAt(kDAT_0031daac_shieldEntity + context.member * 4);

      std::int16_t reactionSource = static_cast<std::int16_t>(entity.timelineCursorA8);

      // FUN_0024BD30:42, every frame. The port never wrote this, so a shield
      // spell blocked nothing on the hit test's side.
      entity.guardArc124 = kDAT_003527a8_shieldArc;

      if (entity.pendingDamageBe == 0)
      {
        // FUN_0024BD30:40-45. The barrier's own animation reaching 2 is the
        // end of it; the release is asked for through the *pending* byte, not
        // the current one.
        if (shield != kNoEntity && context.environment->pool != nullptr &&
            context.environment->pool->slot(static_cast<std::size_t>(shield)).animationA0 == 2)
        {
          party.tables().write<std::uint8_t>(context.control + control::kPendingAction0e, 0x8F);
        }
      }
      else
      {
        const std::uint16_t shieldElement =
            party.tables().read<std::uint16_t>(record + record::kSpellBlock18 + slot * 4);
        if (shieldElement == entity.hitFlagsC2 && shield != kNoEntity &&
            context.environment->pool != nullptr &&
            context.environment->pool->slot(static_cast<std::size_t>(shield)).animationA0 == 0)
        {
          // The shield absorbs it outright and the turn is over.
          context.environment->pool->slot(static_cast<std::size_t>(shield)).state60 = 1;
          entity.hitSourceC0 = 0;
          entity.hitFlagsC2 = 0;
          entity.pendingDamageBe = 0;
          party.tables().write<std::uint8_t>(context.control + control::kPendingAction0e, 0x8F);
          if (context.environment->FUN_00267d38_play_at_entity)
          {
            context.environment->FUN_00267d38_play_at_entity(0xD0, context.entitySlot);
          }
          // FUN_0023BBD8(0, 8) is the player's guard-broke rumble (no rumble
          // path) and FUN_0023F620(4, slot) the turn bookkeeping, which is not
          // in this slice.
          return 0;
        }

        reactionSource = static_cast<std::int16_t>(entity.pendingDamageBe);
        entity.guardArc124 = 0.0f;
        // **The negation is the resist.** FUN_002CD0A0 drains +0xBE into the
        // hit points, so a negative value heals the difference back and the bar
        // does not move.
        entity.pendingDamageBe = static_cast<std::uint16_t>(-reactionSource);
        // FUN_002D6CE0(0.5, 0.5, 1, &entity +0x20) is the sparkle at the point
        // of impact and FUN_002D5630 the floating number; neither is ported.
        entity.state60 = 0x4078;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEF);
        setAction(context, kActionIdle06);
        reactionSource = static_cast<std::int16_t>(entity.timelineCursorA8);
      }

      // FUN_0024BD30's tail, shared by both halves: a timeline cursor of 6 with
      // the contact bit up raises +0x06 bit 0x10.
      if (reactionSource == 6 && (entity.flags06 & 4) != 0)
      {
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
      }
      return 0;
    }

    // ===================================================== class 5 (Sephy)
    //
    // The nine handlers the class-5 table at 0x0031DDC0 does not share with
    // class 1. They are recognisably the same machines -- a hold that charges,
    // a release that hands the effect its hit parameters -- but they key off
    // different timeline markers, and every one of them hangs its effect off
    // the bone whose role nibble is 4 rather than a fixed hand bone.

    // FUN_0020dd78(caster, 4) and the caster's slot into +0x192: the attachment
    // states 111 and 113 give a freshly spawned effect.
    void attachToRoleBone4(const StateContext &context, OriginalEntity &effect)
    {
      effect.parentSlot192 = static_cast<std::int16_t>(context.entitySlot & 0xFFu);
      const auto &boneForRole = context.environment->FUN_0020dd78_bone_for_role;
      effect.attachBone194 =
          static_cast<std::int8_t>(boneForRole ? boneForRole(context.entitySlot, 4) : 0);
    }

    OriginalEntity *tableEntity(const StateContext &context, std::uint32_t tableBase)
    {
      const std::int32_t slot = context.party->entitySlotAt(tableBase + context.member * 4);
      return slot == kNoEntity ? nullptr
                               : &context.environment->pool->slot(static_cast<std::size_t>(slot));
    }

    // The bail-out every spell state opens with when the member has no spell
    // entity: back to the idle, action 6.
    std::uint16_t abandonToIdle(const StateContext &context)
    {
      context.entity->state60 = 0x4078;
      context.entity->flags06 = static_cast<std::uint16_t>(context.entity->flags06 | 0x10);
      setAction(context, kActionIdle06);
      return 0;
    }

    // The effect's hit parameters, as every release writes them: the caster's
    // attack power plus the slot's item byte (+ `bonus`), and +0x198 pointed at
    // the slot's element block. `bonus` is the charge level for state 105 only.
    void stampHitParameters(const StateContext &context, OriginalEntity &effect, std::int32_t bonus)
    {
      const auto chosen =
          static_cast<std::int8_t>(context.party->selectedSlot(static_cast<std::int16_t>(context.entity->byte95)));
      const std::uint32_t recordBase = BattleTables::partyRecord(context.member);
      effect.attackPower12c = static_cast<std::uint16_t>(
          context.entity->attackPower12c +
          context.party->tables().read<std::int8_t>(recordBase + record::kSpellByte14 +
                                                    static_cast<std::uint32_t>(chosen)) +
          bonus);
      effect.hitParameters198 = recordBase + record::kSpellBlock18 + static_cast<std::uint32_t>(chosen) * 4;
    }

    // The release shout, clip 1, owed once state 100 has been reached. 101
    // when it started, 102 when the voice was busy and the line was dropped.
    // FUN_00206f08's own result is not looked at.
    void speakReleaseLine(const StateContext &context)
    {
      BattleParty &party = *context.party;
      const std::uint32_t voiceSlot = party.selectedSlot(static_cast<std::int16_t>(context.entity->byte95));
      const std::uint32_t at = kDAT_0031da60_voiceState + voiceSlot * 2;
      if (party.tables().read<std::int16_t>(at) != 100)
      {
        return;
      }
      const auto &environment = *context.environment;
      if (environment.FUN_00206a90_voice_busy && environment.FUN_00206a90_voice_busy())
      {
        party.tables().write<std::int16_t>(at, 0x66);
        return;
      }
      if (environment.FUN_00206f08_play_voice)
      {
        environment.FUN_00206f08_play_voice(voiceSlot, 1);
      }
      party.tables().write<std::int16_t>(at, 0x65);
    }

    // Clip 0, the incantation, if the bank has landed (step 3) and nothing
    // else is speaking. Only a clip that actually started moves the step on.
    void speakChargeLine(const StateContext &context, std::uint32_t voiceSlot)
    {
      BattleParty &party = *context.party;
      const auto &environment = *context.environment;
      const std::uint32_t at = kDAT_0031da60_voiceState + voiceSlot * 2;
      if (party.tables().read<std::int16_t>(at) == 3 && environment.FUN_00206a90_voice_busy &&
          !environment.FUN_00206a90_voice_busy() && environment.FUN_00206f08_play_voice &&
          environment.FUN_00206f08_play_voice(voiceSlot, 0))
      {
        party.tables().write<std::int16_t>(at, 100);
      }
    }

    // The end of every class-5 cast: action 6, one of the two idle animations
    // written raw, and state 120 *without* the restart bit.
    void finishCast(const StateContext &context)
    {
      setAction(context, kActionIdle06);
      const std::uint32_t roll =
          context.environment->FUN_00216868_random ? context.environment->FUN_00216868_random() : 0;
      context.entity->animationA0 = (roll & 1) ? 0x13 : 0x2F;
      context.entity->state60 = 0x78;
    }

    // FUN_0024d670 (class 5, state 105): the kind-0 release, Sephy's three-cut
    // combo 0x33 -> 0x30 -> 0x31 -> 0x33. The effect (DAT_0031da9c) plays
    // animations 3, 4 and 5 alongside.
    //
    // Unlike Orphen's 105 a re-press is not spent at once. The restart bit
    // stays up, and the handler returns 1, until the cut reaches its link frame
    // -- cursor 6 on 0x33 and 0x30, 12 on 0x31 -- and only then moves to the
    // next cut. The input unlocks (return 0) only in the windows below the
    // link frames, and only with no press already waiting.
    std::uint16_t stateComboAttack105Class5(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      const auto requestRecover = [&] {
        entity.state60 = 0x406C;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        setAction(context, kActionRecover87);
      };
      if (tableEntity(context, kDAT_0031da9c_attackEntity) == nullptr)
      {
        requestRecover();
        return 0;
      }

      if ((entity.state60 & 0x4000) != 0)
      {
        const std::uint16_t animation = entity.animationA0;
        if (animation != 0x33 && animation != 0x30 && animation != 0x31)
        {
          // ---- the first cut ----
          respawnSlotEffect(*context.environment, context.member, kDAT_0031da9c_attackEntity,
                            context.entitySlot, true, false, false);
          entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
          FUN_00248ee0_set_animation(entity, 0x33);
          orphen::ported::entity::FUN_00215e48_clear_hit_set(entity);
          OriginalEntity *effect = tableEntity(context, kDAT_0031da9c_attackEntity);
          if (effect != nullptr)
          {
            FUN_00248ee0_set_animation(*effect, 3);
            orphen::ported::entity::FUN_00215e48_clear_hit_set(*effect);
          }
          // The charge level rides on the power as a signed byte.
          const auto level =
              static_cast<std::int8_t>(FUN_00249270_charge(party, context.member, 0x780));
          if (effect != nullptr)
          {
            stampHitParameters(context, *effect, level);
          }
          if (level >= 5)
          {
            party.FUN_0023f620_count(0, static_cast<std::int8_t>(entity.byte95));
          }
        }

        OriginalEntity *effect = tableEntity(context, kDAT_0031da9c_attackEntity);
        if (effect == nullptr)
        {
          return 0;
        }
        // The effect's *state* is the caster's slot.
        effect->state60 = static_cast<std::uint16_t>(context.entitySlot & 0xFFu);
        effect->parentSlot192 = static_cast<std::int16_t>(context.entitySlot & 0xFFu);

        const bool ticked = (entity.flags06 & 4) != 0;
        const auto cursor = static_cast<std::int16_t>(entity.timelineCursorA8);
        std::uint16_t nextCut = 0;
        std::uint16_t effectAnimation = 0;
        if (entity.animationA0 == 0x33 && cursor == 6 && ticked)
        {
          nextCut = 0x30;
          effectAnimation = 4;
        }
        else if (entity.animationA0 == 0x30 && cursor == 6 && ticked)
        {
          nextCut = 0x31;
          effectAnimation = 5;
        }
        else if (entity.animationA0 == 0x31 && cursor == 0x0C && ticked)
        {
          nextCut = 0x33;
          effectAnimation = 3;
        }
        else
        {
          return 1;
        }
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        FUN_00248ee0_set_animation(entity, nextCut);
        FUN_00248ee0_set_animation(*effect, effectAnimation);
        orphen::ported::entity::FUN_00215e48_clear_hit_set(*effect);
        if (context.environment->FUN_00267d38_play_at_entity)
        {
          context.environment->FUN_00267d38_play_at_entity(0xE5, context.entitySlot);
        }
      }

      if ((entity.flags06 & 1) != 0)
      {
        if (OriginalEntity *effect = tableEntity(context, kDAT_0031da9c_attackEntity))
        {
          FUN_00248ee0_set_animation(*effect, 0);
        }
        requestRecover();
        return 1;
      }
      // The cancel windows.
      const auto cursor = static_cast<std::int16_t>(entity.timelineCursorA8);
      const bool open = (entity.animationA0 == 0x33 && cursor < 9) ||
                        ((entity.animationA0 == 0x30 || entity.animationA0 == 0x31) &&
                         (cursor == 4 || cursor == 6));
      if (!open)
      {
        return 1;
      }
      return ((entity.state60 & 0x4000) != 0) ? 1 : 0;
    }

    // FUN_0024d4d8 (class 5, state 107): the kind-0 hold. Respawns the attack
    // effect only if the slot's type changed, holds it on animation 7 (written
    // raw every frame, so its timeline never advances) and charges while the
    // ground ring is open. No timeline marker gates the charge here.
    std::uint16_t stateChargeAttack107Class5(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        respawnSlotEffect(*context.environment, context.member, kDAT_0031da9c_attackEntity,
                          context.entitySlot, true, false, false);
        OriginalEntity *effect = tableEntity(context, kDAT_0031da9c_attackEntity);
        if (effect != nullptr)
        {
          effect->state60 = static_cast<std::uint16_t>(context.entitySlot & 0xFFu);
          effect->parentSlot192 = static_cast<std::int16_t>(context.entitySlot & 0xFFu);
        }
        orphen::ported::entity::FUN_00215e48_clear_hit_set(entity);
        if (effect != nullptr)
        {
          FUN_00248ee0_set_animation(*effect, 7);
        }
        FUN_00248e98_set_animation_if_changed(entity, 0xAB);
        party.FUN_00249108_clear_turn_flags(context.member);
      }
      if (OriginalEntity *effect = tableEntity(context, kDAT_0031da9c_attackEntity))
      {
        effect->animationA0 = 7;
      }
      if (FUN_002d9b78_drive_cast_ring(*context.environment, context.member, true) != 0)
      {
        FUN_00249128_accumulate_charge(party, context.member, context.environment->frameTicks);
      }
      return 0;
    }

    // FUN_0024dbf0 (class 5, state 109): the kind > 0 release, and the body
    // state 112 tail-calls. The throw marker is +0xAA bit **0x200**, where
    // Orphen's is 0x100, and the effect is left on whatever animation it has.
    std::uint16_t stateReleaseSpell109Class5(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      OriginalEntity *effect = tableEntity(context, kDAT_0031daac_shieldEntity);
      if (effect == nullptr)
      {
        return abandonToIdle(context);
      }
      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        FUN_00248e98_set_animation_if_changed(entity, 0x14);
        orphen::ported::entity::FUN_00215e48_clear_hit_set(entity);
      }
      if ((entity.flagsAa & 0x200) != 0 && (entity.flags06 & 4) != 0)
      {
        stampHitParameters(context, *effect, 0);
        effect->state60 = 1;
        effect->spawnParam94 = static_cast<std::uint8_t>(FUN_00249270_charge(party, context.member, 0x780));
        FUN_002d9b78_drive_cast_ring(*context.environment, context.member, false);
      }
      if ((entity.flags06 & 1) == 0)
      {
        return 1;
      }
      finishCast(context);
      return 0;
    }

    // FUN_0024d148 (class 5, state 111): the kind > 0 hold. The effect is
    // respawned, shown (animation 1, +0x08 bit 0x10) and hung off role bone 4
    // on entry; the charge builds on the frames animation 0x14 raises +0xAA
    // bit 0x100.
    //
    // The 0x6B branches are for the same handler entered with state 107, which is
    // class 7's (Mar) table.
    std::uint16_t stateChargeSpellA111Class5(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      if (tableEntity(context, kDAT_0031daac_shieldEntity) == nullptr)
      {
        return abandonToIdle(context);
      }
      const bool voiced = FUN_00249348_is_voiced_player(party, entity);
      const std::uint32_t voiceSlot = party.selectedSlot(static_cast<std::int16_t>(entity.byte95));

      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        if (entity.state60 == 0x6B)
        {
          FUN_00248e98_set_animation_if_changed(entity, 0x33);
        }
        else
        {
          respawnSlotEffect(*context.environment, context.member, kDAT_0031daac_shieldEntity,
                            context.entitySlot, false, false, false);
          FUN_00248e98_set_animation_if_changed(entity, 0x14);
          if (OriginalEntity *effect = tableEntity(context, kDAT_0031daac_shieldEntity))
          {
            FUN_00248ee0_set_animation(*effect, 1);
            effect->halfword08 = static_cast<std::uint16_t>(effect->halfword08 | 0x10);
            attachToRoleBone4(context, *effect);
          }
          if (voiced)
          {
            party.tables().write<std::int16_t>(kDAT_0031da60_voiceState + voiceSlot * 2, 1);
          }
        }
        party.FUN_00249108_clear_turn_flags(context.member);
      }

      if (voiced && entity.state60 != 0x6B)
      {
        FUN_0024c058_step_spell_voice(*context.environment, voiceSlot);
      }

      if (entity.animationA0 == 0x14)
      {
        if ((entity.flagsAa & 0x100) != 0 && (entity.flags06 & 4) != 0)
        {
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
          if (FUN_002d9b78_drive_cast_ring(*context.environment, context.member, true) != 0)
          {
            FUN_00249128_accumulate_charge(party, context.member, context.environment->frameTicks);
            if (voiced)
            {
              speakChargeLine(context, voiceSlot);
            }
          }
        }
      }
      else if (entity.animationA0 == 0x33)
      {
        if (static_cast<std::int16_t>(entity.timelineCursorA8) == 2 && (entity.flags06 & 4) != 0)
        {
          entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        }
        if (FUN_002d9b78_drive_cast_ring(*context.environment, context.member, true) != 0)
        {
          FUN_00249128_accumulate_charge(party, context.member, context.environment->frameTicks);
        }
      }
      return 0;
    }

    // FUN_0024db10 (class 5, state 112): the kind > 0 release's voice and
    // count bookkeeping, then FUN_0024dbf0. Unlike Orphen's 112 it is not gated
    // on a timeline frame -- it runs every frame of the release.
    std::uint16_t stateReleaseSpellA112Class5(const StateContext &context, std::uint16_t charge)
    {
      auto &entity = *context.entity;
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEF);
      if (FUN_00249348_is_voiced_player(*context.party, entity))
      {
        if (FUN_00249270_charge(*context.party, context.member, 0x780) > 4)
        {
          context.party->FUN_0023f620_count(3, static_cast<std::int8_t>(entity.byte95));
        }
        speakReleaseLine(context);
      }
      return stateReleaseSpell109Class5(context, charge);
    }

    // FUN_0024dda8 (class 5, state 113): the kind < 0 hold. Two timeline
    // markers record a loop: +0xAA bit 0x100 stores the cursor (halved) in
    // party record +0x45 and is also the incantation's cue, bit 0x200 stores
    // it in +0x46. Once both are set the animation is wound back from +0x46's
    // frame to the one before +0x45's for as long as the button is held.
    // Until +0x45 is set the landing spot tracks the target and nothing
    // charges.
    std::uint16_t stateChargeSpellB113Class5(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      auto &tables = party.tables();
      if (tableEntity(context, kDAT_0031daac_shieldEntity) == nullptr)
      {
        return abandonToIdle(context);
      }
      const bool voiced = FUN_00249348_is_voiced_player(party, entity);
      const std::uint32_t voiceSlot = party.selectedSlot(static_cast<std::int16_t>(entity.byte95));
      const std::uint32_t recordBase = BattleTables::partyRecord(context.member);
      const std::uint32_t loopStartAt = recordBase + record::kAimMarker45;
      const std::uint32_t loopEndAt = recordBase + record::kLoopEnd46;

      if ((entity.state60 & 0x4000) != 0)
      {
        respawnSlotEffect(*context.environment, context.member, kDAT_0031daac_shieldEntity,
                          context.entitySlot, false, false, false);
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        if (OriginalEntity *effect = tableEntity(context, kDAT_0031daac_shieldEntity))
        {
          FUN_00248ee0_set_animation(*effect, 1);
          effect->halfword08 = static_cast<std::uint16_t>(effect->halfword08 | 0x10);
          attachToRoleBone4(context, *effect);
        }
        party.FUN_00249108_clear_turn_flags(context.member);
        if (OriginalEntity *effect = tableEntity(context, kDAT_0031daac_shieldEntity))
        {
          effect->halfword08 = static_cast<std::uint16_t>(effect->halfword08 | 0x10);
        }
        tables.write<std::uint8_t>(recordBase + record::kCastMarker44, 0xFF);
        tables.write<std::uint8_t>(loopStartAt, 0xFF);
        tables.write<std::uint8_t>(loopEndAt, 0xFF);
        FUN_00248e98_set_animation_if_changed(entity, 0x3A);
        if (voiced)
        {
          tables.write<std::int16_t>(kDAT_0031da60_voiceState + voiceSlot * 2, 1);
        }
      }

      if (voiced)
      {
        FUN_0024c058_step_spell_voice(*context.environment, voiceSlot);
      }

      if (tables.read<std::uint8_t>(loopStartAt) != 0xFF)
      {
        FUN_00249128_accumulate_charge(party, context.member, context.environment->frameTicks);
      }
      else
      {
        // The original copies the target's position with no range check; with
        // no target that is a read off the front of the pool that nothing
        // looks at, so the port leaves the floats alone, as state 113 does.
        const std::int16_t target = tables.read<std::int16_t>(context.control + control::kTarget2c);
        if (target >= 0 && static_cast<std::size_t>(target) < orphen::ported::entity::kEntitySlotCount)
        {
          const auto &body = context.environment->pool->slot(static_cast<std::size_t>(target));
          tables.write<float>(recordBase + record::kTargetPos28 + 0, body.positionX20);
          tables.write<float>(recordBase + record::kTargetPos28 + 4, body.positionZ24);
          tables.write<float>(recordBase + record::kTargetPos28 + 8, body.positionY28);
        }
      }

      const auto halfCursor = [&] {
        return static_cast<std::uint8_t>(static_cast<std::int16_t>(entity.timelineCursorA8) / 2);
      };
      if ((entity.flagsAa & 0x100) != 0)
      {
        if (FUN_002d9b78_drive_cast_ring(*context.environment, context.member, true) != 0 && voiced)
        {
          speakChargeLine(context, voiceSlot);
        }
        tables.write<std::uint8_t>(loopStartAt, halfCursor());
      }
      if ((entity.flagsAa & 0x200) != 0)
      {
        tables.write<std::uint8_t>(loopEndAt, halfCursor());
      }
      const std::uint8_t loopEnd = tables.read<std::uint8_t>(loopEndAt);
      if (loopEnd != 0xFF && static_cast<std::int16_t>(entity.timelineCursorA8) == loopEnd * 2 &&
          (entity.flags06 & 4) != 0)
      {
        entity.timelineCursorA8 =
            static_cast<std::uint16_t>((tables.read<std::uint8_t>(loopStartAt) - 1) * 2);
      }
      return 0;
    }

    // FUN_0024e1a0 (class 5, state 114): the kind < 0 release. The marker is
    // +0xAA bit 0x400; a level of 5 or more is counted as the summon. It
    // returns 1 on every path but the no-effect one, the last frame included.
    std::uint16_t stateReleaseSpellB114Class5(const StateContext &context, std::uint16_t)
    {
      auto &entity = *context.entity;
      BattleParty &party = *context.party;
      OriginalEntity *effect = tableEntity(context, kDAT_0031daac_shieldEntity);
      if (effect == nullptr)
      {
        return abandonToIdle(context);
      }
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEF);
      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        orphen::ported::entity::FUN_00215e48_clear_hit_set(entity);
      }
      if (FUN_00249348_is_voiced_player(party, entity))
      {
        speakReleaseLine(context);
      }
      if ((entity.flagsAa & 0x400) != 0 && (entity.flags06 & 4) != 0)
      {
        stampHitParameters(context, *effect, 0);
        effect->state60 = 1;
        const std::int32_t level = FUN_00249270_charge(party, context.member, 0x780);
        effect->spawnParam94 = static_cast<std::uint8_t>(level);
        FUN_002d9b78_drive_cast_ring(*context.environment, context.member, false);
        if (level >= 5)
        {
          party.FUN_0023f620_count(2, static_cast<std::int8_t>(entity.byte95));
        }
      }
      if ((entity.flags06 & 1) != 0)
      {
        if (static_cast<std::int16_t>(effect->animationA0) != 2)
        {
          FUN_00248ee0_set_animation(*effect, 2);
          effect->halfword08 = static_cast<std::uint16_t>(effect->halfword08 | 0x10);
        }
        finishCast(context);
      }
      return 1;
    }

    // FUN_0024e428 (class 5, state 121) and FUN_0024f430 (class 4, state 121),
    // both a tail call into FUN_0024e448: one of
    // nine poses at random, held for a timer in +0x62, then back to the idle.
    // The table is nine {animation, ticks} halfword pairs copied from
    // 0x0034C8B0 onto the stack. The *duration* is indexed by entity +0x94, not
    // by the pose drawn -- every duration is 0x78, so it cannot matter.
    std::uint16_t statePose121Class5(const StateContext &context, std::uint16_t charge)
    {
      constexpr std::array<std::uint16_t, 9> kPoses = {0x46, 0x47, 0x48, 0x63, 0x64,
                                                       0x72, 0x7F, 0x13, 0x17};
      constexpr std::int16_t kPoseTicks = 0x78;
      auto &entity = *context.entity;
      if ((entity.state60 & 0x4000) != 0)
      {
        entity.state60 = static_cast<std::uint16_t>(entity.state60 & 0xBFFF);
        const std::uint32_t roll =
            context.environment->FUN_00216868_random ? context.environment->FUN_00216868_random() : 0;
        FUN_00248e98_set_animation_if_changed(entity, kPoses[(roll & 0xFFFFu) % 9u]);
        charge = static_cast<std::uint16_t>(FUN_00248e48_arm_timer(kPoseTicks));
      }
      charge = FUN_00248e58_step_timer(charge, context.environment->frameTicks);
      entity.fadeRamp62 = charge;
      if (static_cast<std::int16_t>(charge) == 0)
      {
        entity.state60 = 0x4078;
        setAction(context, kActionIdle06);
      }
      return charge;
    }

    // The class-1 table at 0x0031DD60, states 100..123. A null entry is a state
    // whose handler this slice does not port; --battle-report names any that a
    // run actually reached.
    constexpr std::array<StateHandler, 24> kClass1States = {
        nullptr,               // 100 -- the original's own null entry
        stateNothing,          // 101 LAB_0024a538
        stateDamage102,        // 102 FUN_0024a540, the damage/death handler
        stateNothing,          // 103 LAB_0024a868
        stateNothing,          // 104 LAB_0024a868
        stateFireAttack105,    // 105 FUN_0024ac88
        stateApproach106,      // 106 FUN_0024b410
        stateChargeAttack107,  // 107 FUN_0024b7d0
        stateWalkBack108,      // 108 FUN_0024a870
        stateReleaseSpell109,  // 109 FUN_0024bae0
        stateReleaseSpell109,  // 110 FUN_0024c4e0, which tail-calls it
        stateChargeSpellA111,  // 111 FUN_0024c058
        stateReleaseSpellA112, // 112 FUN_0024c3e0
        stateChargeSpellB113,  // 113 FUN_0024c538
        stateReleaseSpellB114, // 114 FUN_0024c910
        stateShieldHold115,    // 115 FUN_0024bd30, the shield hold
        stateEndAction116,     // 116 LAB_0024bd08
        stateGuard117,         // 117 FUN_0024cba0
        stateEndAction118,     // 118 LAB_0024cef8
        stateNothing,          // 119 LAB_0024cf18
        stateIdle120,          // 120 FUN_0024cf20
        stateIdle120,          // 121 FUN_0024d128, which tail-calls it
        stateIdle120,          // 122 FUN_0024cf20
        nullptr,               // 123 -- the original's own null entry
    };

    // The class-5 table at 0x0031DDC0, dumped from the executable. Fifteen
    // entries are class 1's own addresses; the nine marked are Sephy's.
    constexpr std::array<StateHandler, 24> kClass5States = {
        nullptr,                     // 100
        stateNothing,                // 101 LAB_0024a538
        stateDamage102,              // 102 FUN_0024a540
        stateNothing,                // 103 LAB_0024a868
        stateNothing,                // 104 LAB_0024a868
        stateComboAttack105Class5,   // 105 FUN_0024d670  *
        stateApproach106,            // 106 FUN_0024b410
        stateChargeAttack107Class5,  // 107 FUN_0024d4d8  *
        stateWalkBack108,            // 108 FUN_0024a870
        stateReleaseSpell109Class5,  // 109 FUN_0024dbf0  *
        stateNothing,                // 110 LAB_0024dda0  * `jr ra; move v0, zero`
        stateChargeSpellA111Class5,  // 111 FUN_0024d148  *
        stateReleaseSpellA112Class5, // 112 FUN_0024db10  *
        stateChargeSpellB113Class5,  // 113 FUN_0024dda8  *
        stateReleaseSpellB114Class5, // 114 FUN_0024e1a0  *
        stateShieldHold115,          // 115 FUN_0024bd30
        stateEndAction116,           // 116 LAB_0024bd08
        stateGuard117,               // 117 FUN_0024cba0
        stateEndAction118,           // 118 LAB_0024cef8
        stateNothing,                // 119 LAB_0024cf18
        stateIdle120,                // 120 FUN_0024cf20
        statePose121Class5,          // 121 FUN_0024e428  *
        stateIdle120,                // 122 FUN_0024cf20
        nullptr,                     // 123
    };

    // The class-4 table at 0x0031DE80 -- Magnus. Twenty-three of its entries
    // are class 1's own addresses; only 121 differs, FUN_0024f430, which
    // tail-calls FUN_0024e448 exactly as class 5's FUN_0024e428 does. What
    // makes him play differently is his loadout, not his states.
    constexpr std::array<StateHandler, 24> kClass4States = {
        nullptr,               // 100
        stateNothing,          // 101 LAB_0024a538
        stateDamage102,        // 102 FUN_0024a540
        stateNothing,          // 103 LAB_0024a868
        stateNothing,          // 104 LAB_0024a868
        stateFireAttack105,    // 105 FUN_0024ac88
        stateApproach106,      // 106 FUN_0024b410
        stateChargeAttack107,  // 107 FUN_0024b7d0
        stateWalkBack108,      // 108 FUN_0024a870
        stateReleaseSpell109,  // 109 FUN_0024bae0
        stateReleaseSpell109,  // 110 FUN_0024c4e0
        stateChargeSpellA111,  // 111 FUN_0024c058
        stateReleaseSpellA112, // 112 FUN_0024c3e0
        stateChargeSpellB113,  // 113 FUN_0024c538
        stateReleaseSpellB114, // 114 FUN_0024c910
        stateShieldHold115,    // 115 FUN_0024bd30
        stateEndAction116,     // 116 LAB_0024bd08
        stateGuard117,         // 117 FUN_0024cba0
        stateEndAction118,     // 118 LAB_0024cef8
        stateNothing,          // 119 LAB_0024cf18
        stateIdle120,          // 120 FUN_0024cf20
        statePose121Class5,    // 121 FUN_0024f430 -> FUN_0024e448  *
        stateIdle120,          // 122 FUN_0024cf20
        nullptr,               // 123
    };

    // Classes 3, 6 and 7, the tables at 0x0031DE20, 0x0031DEE0 and 0x0031DF40:
    // Cleo, Zeus and Mar. What they share with the classes above is here, which
    // is enough to stand, take a hit, guard, walk home and so end a fight. A null
    // names a handler of their own that is not ported: a member sent into one
    // stays there until a hit or the end of the battle takes it out.
    constexpr std::array<StateHandler, 24> kClass3States = {
        nullptr,            // 100
        stateNothing,       // 101 LAB_0024a538
        stateDamage102,     // 102 FUN_0024a540
        stateNothing,       // 103 LAB_0024a538
        stateNothing,       // 104 LAB_0024a538
        nullptr,            // 105 FUN_0024e6a0, orders to the creature at DAT_0031DACC
        nullptr,            // 106 FUN_0024e6a0
        nullptr,            // 107 FUN_0024e550, the same, aiming it
        stateWalkBack108,   // 108 FUN_0024a870
        stateNothing,       // 109 LAB_0024a538
        stateNothing,       // 110 LAB_0024a538
        nullptr,            // 111 FUN_0024e550
        nullptr,            // 112 FUN_0024e6a0
        nullptr,            // 113 FUN_0024e550
        nullptr,            // 114 FUN_0024e6a0
        nullptr,            // 115 FUN_0024e550
        nullptr,            // 116 FUN_0024e6a0
        nullptr,            // 117 FUN_0024e550
        nullptr,            // 118 FUN_0024e6a0
        stateNothing,       // 119 LAB_0024a538
        stateIdle120,       // 120 FUN_0024cf20
        statePose121Class5, // 121 FUN_0024e448
        stateIdle120,       // 122 FUN_0024cf20
        nullptr,            // 123
    };

    constexpr std::array<StateHandler, 24> kClass6States = {
        nullptr,                   // 100
        stateNothing,              // 101 LAB_0024a538
        stateDamage102,            // 102 FUN_0024a540
        stateNothing,              // 103 LAB_0024a868
        stateNothing,              // 104 LAB_0024a868
        nullptr,                   // 105 FUN_0024f628
        stateApproach106,          // 106 FUN_0024b410
        nullptr,                   // 107 FUN_0024f450
        stateWalkBack108,          // 108 FUN_0024a870
        stateReleaseSpell109Class5, // 109 FUN_0024dbf0
        stateNothing,              // 110 LAB_0024dda0
        nullptr,                   // 111 FUN_0024fc10
        nullptr,                   // 112 FUN_0024ff40
        nullptr,                   // 113 FUN_002500e0
        nullptr,                   // 114 FUN_00250448
        stateShieldHold115,        // 115 FUN_0024bd30
        stateEndAction116,         // 116 LAB_0024bd08
        stateGuard117,             // 117 FUN_0024cba0
        stateEndAction118,         // 118 LAB_0024cef8
        stateNothing,              // 119 LAB_0024cf18
        stateIdle120,              // 120 FUN_0024cf20
        statePose121Class5,        // 121 FUN_0024e428
        stateIdle120,              // 122 FUN_0024cf20
        nullptr,                   // 123
    };

    constexpr std::array<StateHandler, 24> kClass7States = {
        nullptr,                   // 100
        stateNothing,              // 101 LAB_0024a538
        stateDamage102,            // 102 FUN_0024a540
        stateNothing,              // 103 LAB_0024a868
        stateNothing,              // 104 LAB_0024a868
        nullptr,                   // 105 FUN_0024f628
        stateApproach106,          // 106 FUN_0024b410
        stateChargeSpellA111Class5, // 107 FUN_0024d148, its 0x6B branches
        stateWalkBack108,          // 108 FUN_0024a870
        stateReleaseSpell109Class5, // 109 FUN_0024dbf0
        stateNothing,              // 110 LAB_0024dda0
        nullptr,                   // 111 FUN_00250b38
        nullptr,                   // 112 FUN_00250ea8
        nullptr,                   // 113 FUN_00251348
        nullptr,                   // 114 FUN_00251750
        nullptr,                   // 115 FUN_00251038
        nullptr,                   // 116 FUN_00251010
        stateGuard117,             // 117 FUN_0024cba0
        stateEndAction118,         // 118 LAB_0024cef8
        stateNothing,              // 119 LAB_0024cf18
        stateIdle120,              // 120 FUN_0024cf20
        statePose121Class5,        // 121 FUN_0024e428
        stateIdle120,              // 122 FUN_0024cf20
        nullptr,                   // 123
    };

    // FUN_00249610:311-349 picks the table by party record +0x00. Anything it
    // does not know falls back to class 1's (LAB_0024A088).
    const std::array<StateHandler, 24> *stateTableForClass(std::int16_t characterClass)
    {
      switch (characterClass)
      {
      case 3:
        return &kClass3States;
      case 4:
        return &kClass4States;
      case 5:
        return &kClass5States;
      case 6:
        return &kClass6States;
      case 7:
        return &kClass7States;
      case 0x16:
        return nullptr;
      default:
        return &kClass1States;
      }
    }
  } // namespace

  // FUN_002493f0 (0x002493f0). Twenty lines, and the whole of "where does an
  // elemental spell go". See the header for the two branches.
  std::int32_t FUN_002493f0_spell_landing(const BattleParty &party,
                                          const orphen::ported::entity::OriginalEntity &caster,
                                          orphen::ported::psm2::Vec3 &out)
  {
    const std::int32_t member = static_cast<std::int32_t>(caster.byte95) - 1;
    if (member < 0 || static_cast<std::uint32_t>(member) >= kControlBlockCount)
    {
      out = orphen::ported::psm2::Vec3{caster.positionX20, caster.positionZ24, caster.positionY28};
      return -1;
    }
    const auto &tables = party.tables();
    const std::int32_t target = tables.read<std::int16_t>(
        BattleTables::controlBlock(static_cast<std::uint32_t>(member)) + control::kTarget2c);
    if (target < 2)
    {
      // FUN_00305130 is cosf and FUN_00305218 is sinf, not the other way round.
      out.x = 2.0f * std::cos(caster.facingRadians5c) + caster.positionX20;
      out.y = 2.0f * std::sin(caster.facingRadians5c) + caster.positionZ24;
      out.z = caster.positionY28;
    }
    else
    {
      const std::uint32_t at =
          BattleTables::partyRecord(static_cast<std::uint32_t>(member)) + record::kTargetPos28;
      out.x = tables.read<float>(at + 0);
      out.y = tables.read<float>(at + 4);
      out.z = tables.read<float>(at + 8);
    }
    return target;
  }

  bool classStateIsPorted(std::int16_t characterClass, std::uint16_t state)
  {
    const auto *table = stateTableForClass(characterClass);
    const std::uint32_t index = static_cast<std::uint32_t>(state & 0xBFFF) - 100u;
    return table != nullptr && index < table->size() && (*table)[index] != nullptr;
  }

  std::uint32_t FUN_0024a360_take_pending_action(const BattleUpdateEnvironment &environment,
                                                 std::size_t entitySlot)
  {
    BattleParty &party = *environment.party;
    BattleTables &tables = party.tables();
    auto &entity = environment.pool->slot(entitySlot);
    const std::uint32_t member = static_cast<std::uint32_t>(entity.byte95) - 1u;
    if (entity.byte95 == 0 || member >= kControlBlockCount)
    {
      return 0;
    }
    const std::uint32_t control = BattleTables::controlBlock(member);

    const auto pending = [&] { return tables.read<std::uint8_t>(control + control::kPendingAction0e); };
    const auto setPending = [&](std::uint8_t value) {
      tables.write<std::uint8_t>(control + control::kPendingAction0e, value);
    };
    const auto setAction = [&](std::uint8_t value) {
      tables.write<std::uint8_t>(control + control::kCurrentAction0f, value);
    };

    entity.freezeTimerBd = 0;

    // :15-19. A pending 6 while the character is not already in it means "the
    // battle module wants the idle back", which is state 120 with the restart
    // bit.
    if (pending() == kActionIdle06)
    {
      entity.state60 = 0x4078;
      setAction(kActionIdle06);
      setPending(0);
    }
    if (pending() == 0x82)
    {
      setPending(0);
    }
    // :23-28. Actions 10 and 11 pass straight through and re-select whatever
    // animation the entity already has.
    if (static_cast<std::uint8_t>(pending() - 10) < 2)
    {
      setAction(pending());
      setPending(0);
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEF);
      FUN_00248e98_set_animation_if_changed(entity, entity.animationA0);
    }
    if (pending() == 1)
    {
      setPending(0);
    }

    if (entity.pendingDamageBe == 0)
    {
      if (static_cast<std::int8_t>(tables.read<std::uint8_t>(control + control::kCurrentAction0f)) ==
          static_cast<std::int8_t>(kActionRecover87))
      {
        setPending(0);
        return 2;
      }
      if (tables.read<std::uint8_t>(control + control::kCurrentAction0f) == kActionStagger83)
      {
        setPending(0);
        return 3;
      }

      // :47-51. **The translation.** A pending byte in 0x84..0x92 becomes
      // `state = byte + 0x3FE5`, i.e. states 105..119 with the 0x4000 restart
      // bit set, and the byte moves from pending to current.
      const std::uint8_t request = pending();
      if (static_cast<std::uint8_t>(request + 0x7C) < 0x0F)
      {
        entity.state60 = static_cast<std::uint16_t>(request + 0x3FE5);
        setAction(request);
        setPending(0);
      }
      // :54-58. 0x94 is the summon, state 121.
      if (pending() == kActionSummon94)
      {
        entity.state60 = 0x4079;
        setAction(0x94);
        setPending(0);
      }
      return 0;
    }

    if (static_cast<std::int16_t>(entity.pendingDamageBe) < 1)
    {
      setPending(0);
    }
    else
    {
      // Taking a hit overrides everything: action 0x83, state 102.
      if ((entity.halfword04 & 8) != 0)
      {
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFF7);
      }
      setAction(kActionStagger83);
      entity.state60 = 0x4066;
    }
    return 1;
  }

  void FUN_00249610_battle_character_update(const BattleUpdateEnvironment &environment,
                                            std::size_t entitySlot)
  {
    if (environment.party == nullptr || environment.pool == nullptr)
    {
      return;
    }
    BattleParty &party = *environment.party;
    BattleTables &tables = party.tables();
    auto &entity = environment.pool->slot(entitySlot);

    if (entity.byte95 == 0 || entity.byte95 > kControlBlockCount)
    {
      return;
    }
    const std::uint32_t member = static_cast<std::uint32_t>(entity.byte95) - 1u;
    const std::uint32_t control = BattleTables::controlBlock(member);
    const std::uint32_t recordBase = BattleTables::partyRecord(member);
    const std::int16_t characterClass = tables.read<std::int16_t>(recordBase + record::kClass00);

    // :33-41. A class-0x16 member is not a fighter and skips the floor below;
    // everything else gets its state floored at 101, which is what stops a
    // freshly built member falling out of the table.
    if (characterClass != 0x16)
    {
      if (static_cast<std::int16_t>(entity.state60 & 0xBFFF) < 100)
      {
        entity.state60 = 0x65;
      }
    }

    // :42-44. Bit 0x4000 of +0x04 is "this entity is not participating".
    if ((entity.halfword04 & 0x4000) != 0)
    {
      return;
    }

    // :45-48. DAT_00354FC2 bit 8 lets go of anyone held.
    if ((party.DAT_00354fc2() & 8u) != 0)
    {
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
      entity.battleFlags96 = static_cast<std::uint8_t>(entity.battleFlags96 & 0xFBu);
    }

    // :50-82. **Held.** +0x96 bit 4 is raised by whatever has the character in
    // its grip -- the 0x7D's bite in s14_e005, the Maneater clone's grab -- and
    // for as long as it stays up the member does nothing else: current action
    // 0x83, pose 0x1D written straight into +0xA0 every frame, the guard arc
    // dropped, its walk cancelled, and the bones the rest of this function
    // drives let go. The grabber clears the bit when it is done; until then
    // FUN_0023C340 sees action 0x83 with the bit up and turns the battle camera
    // onto the victim.
    if ((entity.battleFlags96 & 4u) != 0)
    {
      entity.guardArc124 = 0.0f;
      tables.write<std::uint8_t>(control + control::kCurrentAction0f, kActionStagger83);
      entity.animationA0 = 0x1D;
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEFu);
      if (entity.byte95 == 1)
      {
        // FUN_00206A90 then FUN_00206CE0: a spell line still speaking is cut.
        if (environment.FUN_00206a90_voice_busy && environment.FUN_00206a90_voice_busy() &&
            environment.FUN_00206ce0_cut_voice)
        {
          environment.FUN_00206ce0_cut_voice();
        }
        // :63-65. FUN_0023BBD8(0, 0xC) on +0x06 bit 0: the pad motor. No
        // motor here.
      }
      if (environment.paths != nullptr)
      {
        environment.paths->FUN_002445c8_release(entitySlot);
      }
      if (entitySlot < environment.boneOverrides.size())
      {
        auto &held = environment.boneOverrides[entitySlot];
        if (characterClass == 1)
        {
          orphen::ported::model::FUN_0020d9c8_clear_bone_override(held, kBoneArm10);
          orphen::ported::model::FUN_0020d9c8_clear_bone_override(held, kBoneSpine20);
          orphen::ported::model::FUN_0020d9c8_clear_bone_override(held, kBoneArm09);
        }
        if (characterClass == 6)
        {
          orphen::ported::model::FUN_0020d9c8_clear_bone_override(held, 2);
        }
      }
      return;
    }

    // :84-101. Death, and the lead's own end-of-battle path. Both halfwords are
    // signed `lh` loads, and **a negative +0xBE skips the test for the lead**:
    // that is a blocked hit waiting for state 117 to spend it. Reading +0xBE
    // unsigned turned a blocked 5 into 65531, took this return every frame, and
    // so never reached the state that clears it -- the shield softlock.
    const auto hitPointsNow = static_cast<std::int16_t>(entity.staggerTimer12a);
    const auto damageNow = static_cast<std::int16_t>(entity.pendingDamageBe);
    const bool lethal = static_cast<std::int32_t>(hitPointsNow) - static_cast<std::int32_t>(damageNow) < 1;
    // :84-86. Any member: the "fell in battle" counter.
    if (lethal)
    {
      party.FUN_0023f620_count(0x0B, 1);
    }
    // :92-101. **The lead's lethal hit ends the battle on the spot.** Gravity
    // back on (+0x04 bit 3 off) with a nudge of DAT_00352740 so the body
    // falls, its walk cancelled, then FUN_00243d18's full teardown and the
    // camera released. The hit itself is left in +0xBE for the field
    // controller to spend, which is what plays the death. The port used to
    // stop at the first statement and return every frame, which froze the lead
    // in its battle state with the damage never taken.
    if (entitySlot == 0 && damageNow >= 0 && lethal)
    {
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFF7);
      if (entity.verticalVelocity44 == 0.0f)
      {
        entity.verticalVelocity44 = kDAT_00352740_deathNudge;
      }
      if (environment.paths != nullptr)
      {
        environment.paths->FUN_002445c8_release(0);
      }
      if (environment.FUN_00243d18_teardown)
      {
        environment.FUN_00243d18_teardown();
      }
      // FUN_00217e18(0) again; the teardown already released the camera, so
      // the original's second call finds its flag clear and does nothing.
      return;
    }

    // :103-118. Two zeroed seven-float poses, the per-frame freeze reset, and
    // for class 1 the three bones the block below drives, released before
    // anything else can look at them. The spine's read-back is the pose every
    // write further down is layered onto -- caller order is rotation xyz,
    // translation xyz, scale.
    std::array<float, orphen::ported::model::kPoseFieldCount> spinePose{};
    std::array<float, orphen::ported::model::kPoseFieldCount> armPose{};
    orphen::ported::model::EntityBoneOverrides *overrides =
        entitySlot < environment.boneOverrides.size() ? &environment.boneOverrides[entitySlot]
                                                      : nullptr;
    const orphen::ported::model::EntityPoseFilter *poseFilter =
        entitySlot < environment.poseFilters.size() ? &environment.poseFilters[entitySlot] : nullptr;

    entity.freezeTimerBd = 0;
    if (characterClass == 1 && overrides != nullptr)
    {
      orphen::ported::model::FUN_0020d9c8_clear_bone_override(*overrides, kBoneArm10);
      orphen::ported::model::FUN_0020d9c8_clear_bone_override(*overrides, kBoneSpine20);
      orphen::ported::model::FUN_0020d9c8_clear_bone_override(*overrides, kBoneArm09);
      if (poseFilter != nullptr)
      {
        spinePose = orphen::ported::model::FUN_0020d9d8_read_bone_pose(*poseFilter, kBoneSpine20);
      }
    }

    // :120-126. **The park is on the pending byte, not the current one.** A
    // pending 0x0B with the current byte already 0x0B is a no-op; otherwise it
    // latches and nothing else runs this frame, state handler included.
    if (tables.read<std::uint8_t>(control + control::kPendingAction0e) == 0x0B)
    {
      if (tables.read<std::uint8_t>(control + control::kCurrentAction0f) != 0x0B)
      {
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEF);
        tables.write<std::uint8_t>(control + control::kCurrentAction0f, 0x0B);
        entity.guardArc124 = 0.0f;
      }
      return;
    }
    tables.write<std::uint32_t>(control + control::kFlags38,
                                tables.read<std::uint32_t>(control + control::kFlags38) & 0xFFFFFFFEu);
    FUN_0024a360_take_pending_action(environment, entitySlot);
    // :129. The guard arc is cleared here, *before* the dispatch, so state 117
    // re-arms it every frame it runs and it lapses the frame the guard drops.
    entity.guardArc124 = 0.0f;

    // :139-144. Two gates on running the state at all: a state of zero, and
    // DAT_00354fc2 bits 0/1, which the battle setup raises.
    if ((entity.state60 & 0xBFFF) == 0)
    {
      return;
    }
    if ((party.DAT_00354fc2() & 3) == 0)
    {
      return;
    }

    // :146-164. **The target is re-validated every frame, before the dispatch**,
    // and an invalid one is written back to the control block as -1. Two tests:
    // the candidate's +0x12A must be at least 1 (it is alive) and its +0x95 --
    // the party-slot byte -- must be at least 9. The player is 1 and allies are
    // 2..6, so only an enemy survives, and with no enemy table nothing does.
    //
    // The port used to skip the write-back, which left FUN_0024cf20's "if the
    // target is zero make it 1" parked in +0x2C for the rest of the scene. State
    // 106 then measured a distance to whatever happened to be in pool slot 1.
    std::int32_t target = tables.read<std::int16_t>(control + control::kTarget2c);
    if (target > 0)
    {
      bool valid = static_cast<std::size_t>(target) < orphen::ported::entity::kEntitySlotCount;
      if (valid)
      {
        const auto &candidate = environment.pool->slot(static_cast<std::size_t>(target));
        valid = static_cast<std::int16_t>(candidate.staggerTimer12a) >= 1;
      }
      if (valid)
      {
        // :153-163. Two ways to ask "is this still worth aiming at", and the
        // marker table decides which. A field encounter asks the entity: a
        // +0x95 below 9 is a party member or a prop rather than an enemy. A
        // boss scene asks the table instead, because the things it puts cursors
        // on -- the hundred type 0x7E swarm crabs, say -- have neither an actor
        // record nor a party slot of their own.
        if (party.DAT_00354ec0_markerTable() == 0)
        {
          valid = static_cast<std::int8_t>(
                      environment.pool->slot(static_cast<std::size_t>(target)).byte95) >= 9;
        }
        else
        {
          valid = party.markers().FUN_002481f0_cycle(*environment.pool, target, 0, false) == target;
        }
      }
      if (!valid)
      {
        target = -1;
        tables.write<std::int16_t>(control + control::kTarget2c, -1);
      }
    }
    // :166-310. **Face the target.** See the header for the five things that
    // switch it off. FUN_002494E0 is the fifth: zero while the state's restart
    // bit is up, otherwise the charge timer at party record +0x3C, and a
    // non-zero charge pins the facing where the cast began.
    const std::int32_t chargeLock =
        ((entity.state60 & 0x4000) != 0)
            ? 0
            : static_cast<std::int32_t>(
                  tables.read<std::uint16_t>(recordBase + record::kChargeTimer3c));
    const std::uint8_t currentAction = tables.read<std::uint8_t>(control + control::kCurrentAction0f);
    const bool standing =
        currentAction == kActionIdle06 || currentAction == kActionOpenerHold96;
    if (currentAction != kActionSpellC8e && target >= 3 && party.DAT_00354ecc() == 0 &&
        (tables.read<std::uint32_t>(kDAT_0031da6c_memberFlags + member * 4u) & 0x400u) == 0)
    {
      party.recordTargetFacingReached();
      const auto &body = environment.pool->slot(static_cast<std::size_t>(target));
      const float dx = body.positionX20 - entity.positionX20;
      const float dz = body.positionZ24 - entity.positionZ24;
      const float horizontal = std::sqrt(dx * dx + dz * dz);
      tables.write<float>(recordBase + record::kTargetDistance34, horizontal);

      const float wanted = std::atan2(dz, dx);
      const std::uint32_t turnFlagsAt = recordBase + record::kTurnFlags38;
      const auto clearTurning = [&] {
        tables.write<std::uint16_t>(
            turnFlagsAt,
            static_cast<std::uint16_t>(tables.read<std::uint16_t>(turnFlagsAt) & 0xFFFEu));
      };
      const auto stepFacing = [&](float rate) {
        const float step = orphen::ported::entity::FUN_0023a320_approach_angle(
            entity.facingRadians5c, wanted, rate);
        // A zero step means FUN_0023a320's own half-degree dead zone swallowed
        // the difference, and the original finishes the turn exactly rather
        // than leaving the remainder.
        entity.facingRadians5c = (step == 0.0f) ? wanted : entity.facingRadians5c + step;
      };

      if (entity.facingRadians5c == wanted || chargeLock != 0)
      {
        clearTurning();
      }
      else
      {
        const float delta =
            orphen::ported::model::FUN_002166e8_angle_delta(entity.facingRadians5c, wanted);
        if (delta > kDAT_00352744_snapLow && delta < kDAT_00352748_snapHigh)
        {
          // Inside five degrees the turn closes whatever the character is
          // doing -- this is the only branch a mid-action character reaches.
          clearTurning();
          stepFacing(static_cast<float>(environment.frameTicks) * kDAT_0035275c_snapTurnRate);
        }
        else if (standing)
        {
          if ((tables.read<std::uint16_t>(turnFlagsAt) & 1u) == 0)
          {
            tables.write<std::uint16_t>(
                turnFlagsAt,
                static_cast<std::uint16_t>(tables.read<std::uint16_t>(turnFlagsAt) | 1u));
            // The frame a turn starts swaps the idle animation: 2 and 7 are the
            // two standing loops, and class 1 goes one way, everything else the
            // other.
            if (entity.animationA0 == 2)
            {
              if (characterClass == 1)
              {
                FUN_00248e98_set_animation_if_changed(entity, 7);
              }
            }
            else if (entity.animationA0 == 7)
            {
              FUN_00248e98_set_animation_if_changed(entity, 2);
            }
          }
          // Outside forty-five degrees the fast rate, inside it the slow one --
          // the turn eases in as it closes.
          stepFacing(static_cast<float>(environment.frameTicks) *
                     ((delta <= kDAT_0035274c_wideLow || delta >= kDAT_00352750_wideHigh)
                          ? kDAT_00352754_fastTurnRate
                          : kDAT_00352758_slowTurnRate));
        }
      }

      // :246-310. The upper body, class 1 only and never while staggered.
      if (characterClass == 1 && currentAction != kActionStagger83 && overrides != nullptr)
      {
        const float remaining =
            orphen::ported::model::FUN_002166e8_angle_delta(entity.facingRadians5c, wanted);
        // Compared against the spine's *current* rotation Z: if the twist the
        // legs have not caught up on is already in the bone there is nothing to
        // write.
        if (remaining != spinePose[2] && standing)
        {
          spinePose[2] =
              std::clamp(remaining, kDAT_00352760_spineTwistMin, kDAT_00352764_spineTwistMax);
          orphen::ported::model::FUN_0020d8c0_set_bone_override(*overrides, kBoneSpine20, spinePose,
                                                                4);
        }
        // Animation 0x14 is the cast and timeline cursor 4 is the beat the arms
        // come up. The target's elevation is split three ways.
        if (entity.animationA0 == 0x14 && entity.timelineCursorA8 == 4 && poseFilter != nullptr)
        {
          const float pitch = std::atan2(body.positionY28 - entity.positionY28, horizontal);

          armPose = orphen::ported::model::FUN_0020d9d8_read_bone_pose(*poseFilter, kBoneArm10);
          armPose[1] = pitch * 0.5f + kDAT_00352768_arm10PitchBias;
          orphen::ported::model::FUN_0020d8c0_set_bone_override(*overrides, kBoneArm10, armPose,
                                                                0x10);

          armPose = orphen::ported::model::FUN_0020d9d8_read_bone_pose(*poseFilter, kBoneArm09);
          armPose[2] = kDAT_00352770_arm09Roll;
          armPose[0] = pitch * -0.5f + kDAT_0035276c_arm09PitchBias;
          orphen::ported::model::FUN_0020d8c0_set_bone_override(*overrides, kBoneArm09, armPose,
                                                                0x0E);

          // Only an upward aim lifts the spine; a downward one leaves it alone.
          const float lift = pitch < 0.0f ? 0.0f : pitch;
          spinePose[0] = std::max(-lift, kDAT_00352774_spineLiftFloor);
          spinePose[1] = -(spinePose[0] * 0.5f);
          orphen::ported::model::FUN_0020d8c0_set_bone_override(*overrides, kBoneSpine20, spinePose,
                                                                8);
        }
      }
    }

    // :311-349. The dispatch, through the member's class table.
    if (characterClass == 6 && overrides != nullptr)
    {
      orphen::ported::model::FUN_0020d9c8_clear_bone_override(*overrides, 2);
    }
    const std::uint16_t state = entity.state60;
    const std::uint32_t index = static_cast<std::uint32_t>(state & 0xBFFF) - 100u;
    const auto *states = stateTableForClass(characterClass);
    if (states == nullptr || index >= states->size() || (*states)[index] == nullptr)
    {
      if (environment.trace != nullptr)
      {
        environment.trace->recordState(state, false);
      }
      return;
    }
    if (environment.trace != nullptr)
    {
      environment.trace->recordState(state, true);
    }

    const StateContext context{&environment, &party, &entity, entitySlot, member, control};
    // The handler takes +0x62 and its return goes straight back there. That
    // round trip is the charge value travelling between frames.
    entity.fadeRamp62 = (*states)[index](context, entity.fadeRamp62);

    // :351-357. A state that has just asked for the walk home is put straight
    // back in the idle while DAT_0031DA0C bit 0 is up, before the charge below
    // can lock the pad. The scene module raises the bit; see
    // PortRuntime::FUN_0032536c_scene_module.
    if (tables.read<std::uint8_t>(control + control::kCurrentAction0f) == kActionRecover87 &&
        (tables.read<std::uint32_t>(kDAT_0031da0c_memberFlags2 + member * 4u) & 1u) != 0)
    {
      entity.state60 = 0x4078;
      tables.write<std::uint8_t>(control + control::kCurrentAction0f, kActionIdle06);
    }

    // :362-364. A non-zero +0x62 raises bit 0 of the control block's flag word,
    // which is what FUN_002462c8 tests before it will accept a new press.
    if (entity.fadeRamp62 != 0)
    {
      tables.write<std::uint32_t>(control + control::kFlags38,
                                  tables.read<std::uint32_t>(control + control::kFlags38) | 1u);
    }

    // :366-373. While DAT_00354ecc is set an idle member is
    // forced into state 122, which is the battle opener holding it still.
    if (party.DAT_00354ecc() != 0 &&
        tables.read<std::uint8_t>(control + control::kCurrentAction0f) == kActionIdle06)
    {
      entity.state60 = ((entity.state60 & 0x4000) != 0) ? 0x407A : 0x7A;
      tables.write<std::uint8_t>(control + control::kCurrentAction0f, 0x96);
    }
  }

} // namespace orphen::ported::battle
