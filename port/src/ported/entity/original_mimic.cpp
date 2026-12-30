#include "ported/entity/original_mimic.h"

#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/original_enemy_attack.h"
#include "ported/entity/original_hit_test.h"
#include "ported/script/object_registers.h"

#include <cmath>
#include <cstdint>

namespace orphen::ported::entity
{
  namespace
  {
    using battle_enemy::roll;
    using battle_enemy::sound;
    using orphen::ported::script::FUN_00216690_wrapAngle;

    // SLUS_200.11 0x003532A0..0x003532F4, in order.
    inline constexpr float kDAT_003532a0_turnRate = 0.17453289031982422f;  // per 32 ticks
    inline constexpr float kDAT_003532a4_wallTurn = 0.5235986709594727f;
    inline constexpr float kDAT_003532a8_bodyTurn = 1.570796012878418f;    // and 0x3532AC
    inline constexpr float kDAT_003532b0_speedScale = 200000.0f;
    inline constexpr float kDAT_003532b4_level = 0.3f;                     // and BC, C0, C4, CC, E4
    inline constexpr float kDAT_003532b8_chaseStep = 0.07999999821186066f; // per frame
    inline constexpr float kDAT_003532c8_biteReach = 0.4000000059604645f;  // and 0x3532E0
    inline constexpr float kDAT_003532d0_leapRise = 0.029999999329447746f;
    inline constexpr float kDAT_003532d4_leapStep = 0.019999999552965164f; // and 0x3532F4
    inline constexpr float kPi = 3.141592025756836f;                       // 0x3532D8, E8
    inline constexpr float kDAT_003532dc_leapOffRise = 0.05000000074505806f;
    inline constexpr float kDAT_003532ec_lungeOffRise = 0.03999999910593033f;
    inline constexpr float kDAT_003532f0_lungeStep = 0.004999999888241291f;
    inline constexpr float kDAT_00352cf8_depthScale = 0.07999999821186066f;
    inline constexpr float kNear = 1.0f;
    inline constexpr float kLostRange = 3.0f;

    inline constexpr std::uint16_t kOpenCue = 0x1A0;
    inline constexpr std::uint16_t kBiteCue = 0x1A1;
    inline constexpr std::uint16_t kStepCue = 0x1A2;
    inline constexpr std::uint16_t kHurtCue = 0x1A3;
    inline constexpr std::uint16_t kDeathCue = 0x1A4;

    inline constexpr std::uint32_t kGrounded = 1u; // +0x0C

    // +0x1B4.
    inline constexpr std::uint32_t kHolding = 0x01;
    inline constexpr std::uint32_t kLeapt = 0x02;
    inline constexpr std::uint32_t kShakenOff = 0x04;
    inline constexpr std::uint32_t kOpenCued = 0x08;
    inline constexpr std::uint32_t kBiteCued = 0x10;
    inline constexpr std::uint32_t kStepCued = 0x20;

    void setBits04(OriginalEntity &entity, std::uint16_t clear, std::uint16_t set)
    {
      entity.halfword04 = static_cast<std::uint16_t>((entity.halfword04 & ~clear) | set);
    }

    struct Context
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;

      OriginalEntity &lead() const { return environment.entityPool->slot(0); }

      // FUN_00216608 on the two offsets, and FUN_0023a480.
      float leadDistance() const { return battle_enemy::FUN_0023a4e8_distance(entity, lead()); }
      float leadBearing() const { return battle_enemy::FUN_0023a4b8_bearing(entity, lead()); }
      bool leadLevel() const
      {
        return std::fabs(entity.positionY28 - lead().positionY28) < kDAT_003532b4_level;
      }
      // FUN_0030c130, the C library's rand(). Only the mimics draw from it.
      bool coin() const
      {
        return environment.FUN_0030c130_rand && (environment.FUN_0030c130_rand() & 1u) != 0;
      }
      void enter(std::uint16_t state, std::uint16_t animation) const
      {
        FUN_00225bf0_set_state_and_animation(entity, state, animation);
      }
      // Assigned, not added: only state 1 adds to the request.
      void drive(float heading, float distance) const
      {
        entity.desiredDeltaX30 = std::cos(heading) * distance;
        entity.desiredDeltaZ34 = std::sin(heading) * distance;
      }
      // Leap on or lunge, on a coin toss.
      void attack() const
      {
        if (coin())
        {
          enter(6, 3);
        }
        else
        {
          enter(5, 2);
        }
      }
      // FUN_00216128(0x355D78, self, slot 0).
      void bite() const
      {
        const auto *table = environment.DAT_00354d6c_hitParameters;
        if (table == nullptr)
        {
          return;
        }
        // The original keeps one copy at 0x355D78, filled by the first state 0.
        const auto record =
            table->FUN_00216078_record(static_cast<std::int16_t>(entity.typeId00), 0);
        if (record.has_value())
        {
          FUN_00216128_direct_hit(entity, slot, lead(), *record, environment);
        }
      }
      void hold() const
      {
        entity.mimicOffsetX1a8 = entity.positionX20 - lead().positionX20;
        entity.mimicOffsetZ1ac = entity.positionZ24 - lead().positionZ24;
        entity.mimicFlags1b4 |= kHolding;
      }
      // Where the player is about to be, plus the offset it took hold at.
      void ride() const
      {
        entity.desiredDeltaX30 = (lead().positionX20 + lead().desiredDeltaX30 +
                                  entity.mimicOffsetX1a8) - entity.positionX20;
        entity.desiredDeltaZ34 = (lead().positionZ24 + lead().desiredDeltaZ34 +
                                  entity.mimicOffsetZ1ac) - entity.positionZ24;
      }
      // The second bite, and the hop away. The heading is pi minus the bearing,
      // not the bearing plus pi: that is what 0x283110 and 0x28346C negate.
      void biteAndHopOff(float bearing, float rise) const
      {
        bite();
        entity.mimicHopHeading1a4 = FUN_00216690_wrapAngle(-bearing + kPi);
        entity.verticalVelocity44 = rise;
        entity.mimicCounter1b8 = 0;
        enter(10, 0);
      }
    };

    // FUN_002826f8, state 0.
    void FUN_002826f8_init(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      context.enter(3, 0);
      battle_enemy::applyStats(entity, context.environment);
      // FUN_002662f8's last field, which applyStats leaves out.
      if (context.environment.uGpffffadf8_stats != nullptr)
      {
        const auto record = context.environment.uGpffffadf8_stats->FUN_00229688_record(
            0, static_cast<std::int32_t>(entity.typeId00) - 0x7C);
        if (record.has_value())
        {
          entity.depthBias133 = static_cast<std::int8_t>(
              static_cast<std::int32_t>(record->float14 / kDAT_00352cf8_depthScale));
        }
      }
      setBits04(entity, 0, 0x40);
      entity.mimicSpeed1a0 = 60.0f;
      entity.mimicHeading19c = context.leadBearing();
      entity.mimicInvulnerable1bc = 0;
      entity.mimicFlags1b4 = 0;
      entity.mimicHopHeading1a4 = 0.0f;
      entity.mimicOffsetX1a8 = 0.0f;
      entity.mimicOffsetZ1ac = 0.0f;
      entity.mimicOffsetY1b0 = 0.0f;
      entity.mimicCounter1b8 = 0;
    }

    // 0x002827A0, state 1.
    void LAB_002827a0_wander(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      const float ticks = static_cast<float>(context.environment.frameTicks);
      const float turn = FUN_0023a320_approach_angle(
          entity.facingRadians5c, entity.mimicHeading19c, ticks * kDAT_003532a0_turnRate * 0.03125f);
      if (turn != 0.0f)
      {
        entity.facingRadians5c += turn;
        return;
      }
      if ((entity.collisionFlags0c & 0x202u) != 0)
      {
        entity.mimicHeading19c = entity.facingRadians5c + kDAT_003532a4_wallTurn;
        return;
      }
      if ((entity.collisionFlags0c & 0x60u) != 0)
      {
        float offset = 0.0f;
        if (entity.blockedBy64 >= 0 &&
            static_cast<std::size_t>(entity.blockedBy64) < context.environment.entityPool->slotCount())
        {
          const OriginalEntity &blocker =
              context.environment.entityPool->slot(static_cast<std::size_t>(entity.blockedBy64));
          offset = FUN_00216690_wrapAngle(
              battle_enemy::FUN_0023a4b8_bearing(entity, blocker) - entity.facingRadians5c);
        }
        entity.mimicHeading19c = entity.facingRadians5c +
                                 (offset < 0.0f ? kDAT_003532a8_bodyTurn : -kDAT_003532a8_bodyTurn);
        return;
      }

      battle_enemy::moveForward(entity, (entity.mimicSpeed1a0 * ticks) / kDAT_003532b0_speedScale);

      const float distance = context.leadDistance();
      if (kLostRange <= distance && roll(context.environment) % 100u < 10u)
      {
        context.enter(3, 0);
        return;
      }
      if (context.leadLevel() && distance <= kNear && roll(context.environment) % 100u < 10u)
      {
        entity.facingRadians5c = context.leadBearing();
        context.attack();
        return;
      }

      // One footstep a loop, on the clip's first key.
      const bool firstKey = entity.timelineCursorA8 == 0;
      if ((entity.mimicFlags1b4 & kStepCued) == 0)
      {
        if (firstKey)
        {
          sound(context.environment, kStepCue, entity);
          entity.mimicFlags1b4 |= kStepCued;
        }
      }
      else if (!firstKey)
      {
        entity.mimicFlags1b4 &= ~kStepCued;
      }
    }

    // FUN_00282ab0, state 2.
    void FUN_00282ab0_chase(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      const float bearing = context.leadBearing();
      entity.facingRadians5c = bearing;
      context.drive(bearing, kDAT_003532b8_chaseStep);
      if ((entity.collisionFlags0c & 0x262u) != 0)
      {
        if ((roll(context.environment) & 1u) == 0)
        {
          context.enter(4, 1);
        }
        else
        {
          context.enter(3, 0);
        }
      }
      // Reaching the player overrides having been blocked.
      if (kNear <= context.leadDistance())
      {
        return;
      }
      if (context.coin() || !context.leadLevel())
      {
        context.enter(6, 3);
        return;
      }
      context.enter(5, 2);
    }

    // FUN_00282c30 and FUN_00282d48, states 3 and 4: the same wait, at
    // different odds. Below `attackBelow` it strikes, below `actBelow` it chases.
    void FUN_00282c30_wait(const Context &context, std::uint32_t actBelow, std::uint32_t attackBelow)
    {
      if (!context.leadLevel() || !(context.leadDistance() <= kNear))
      {
        return;
      }
      const std::uint32_t draw = roll(context.environment) % 100u;
      if (draw >= actBelow)
      {
        return;
      }
      if (draw >= attackBelow)
      {
        context.enter(2, 7);
        return;
      }
      context.entity.facingRadians5c = context.leadBearing();
      context.attack();
    }

    // The mouth opening, on the clip's fourth key.
    void openCue(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if ((entity.mimicFlags1b4 & kOpenCued) == 0 && entity.timelineCursorA8 > 2)
      {
        sound(context.environment, kOpenCue, entity);
        entity.mimicFlags1b4 |= kOpenCued;
      }
    }

    // FUN_00282e60, state 5.
    void FUN_00282e60_leap_on(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      const OriginalEntity &lead = context.lead();
      if ((entity.mimicFlags1b4 & (kHolding | kShakenOff)) == 0 &&
          context.leadDistance() <= kDAT_003532c8_biteReach && context.leadLevel() &&
          entity.timelineCursorA8 >= 3 && (lead.collisionFlags0c & kGrounded) != 0)
      {
        context.bite();
        context.hold();
        // Added to the player's height again below, so it rides twice as far
        // above height 0 as they stand. Every mimic lives on a floor at 0.
        entity.mimicOffsetY1b0 = lead.positionY28 + kDAT_003532c8_biteReach;
        setBits04(entity, 0, 9);
      }
      if ((entity.mimicFlags1b4 & kLeapt) == 0 && entity.timelineCursorA8 >= 3)
      {
        entity.mimicFlags1b4 |= kLeapt;
        entity.verticalVelocity44 = kDAT_003532d0_leapRise;
      }
      if ((entity.mimicFlags1b4 & (kHolding | kLeapt)) == 0)
      {
        context.drive(context.leadBearing(), kDAT_003532d4_leapStep);
      }

      if ((entity.mimicFlags1b4 & kHolding) == 0)
      {
        if ((entity.mimicCounter1b8 & 1u) == 0 && entity.timelineCursorA8 >= 8)
        {
          sound(context.environment, kBiteCue, entity);
          entity.mimicCounter1b8 |= 1u;
        }
        if ((entity.flags06 & 1u) != 0)
        {
          entity.mimicCounter1b8 = 0;
          entity.mimicFlags1b4 &= ~(kHolding | kLeapt | kShakenOff | kOpenCued);
          setBits04(entity, 9, 0);
          context.enter(3, 0);
          return;
        }
      }
      else
      {
        context.ride();
        entity.desiredDeltaY38 = (lead.positionY28 + lead.desiredDeltaY38 +
                                  entity.mimicOffsetY1b0) - entity.positionY28;
        // The player leaving the ground shakes it off.
        if ((lead.collisionFlags0c & kGrounded) == 0)
        {
          setBits04(entity, 9, 0);
          entity.mimicFlags1b4 = (entity.mimicFlags1b4 & ~(kHolding | kOpenCued)) | kShakenOff;
          entity.mimicCounter1b8 = 0;
          return;
        }
        if (entity.timelineCursorA8 >= 10)
        {
          entity.timelineCursorA8 = 4;
        }
        ++entity.mimicCounter1b8;
        if (entity.mimicCounter1b8 == 20 || entity.mimicCounter1b8 == 50)
        {
          sound(context.environment, kBiteCue, entity);
        }
        if (entity.mimicCounter1b8 > 59 || (entity.collisionFlags0c & 0x202u) != 0)
        {
          entity.mimicFlags1b4 &= ~(kHolding | kLeapt | kShakenOff | kOpenCued);
          setBits04(entity, 8, 1);
          context.biteAndHopOff(context.leadBearing(), kDAT_003532dc_leapOffRise);
          return;
        }
      }
      openCue(context);
    }

    // FUN_002832b8, state 6.
    void FUN_002832b8_lunge(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      const OriginalEntity &lead = context.lead();
      const float bearing = context.leadBearing();
      if ((entity.mimicFlags1b4 & (kHolding | kShakenOff)) == 0 &&
          context.leadDistance() <= kDAT_003532c8_biteReach && context.leadLevel() &&
          entity.timelineCursorA8 >= 3 && (lead.collisionFlags0c & kGrounded) != 0)
      {
        // Takes hold without biting; the bite is at the end.
        context.hold();
        setBits04(entity, 0, 1);
      }

      if ((entity.mimicFlags1b4 & kHolding) == 0)
      {
        if (entity.timelineCursorA8 < 4)
        {
          context.drive(bearing, kDAT_003532f0_lungeStep);
        }
        if ((entity.flags06 & 1u) != 0)
        {
          setBits04(entity, 1, 0);
          entity.mimicFlags1b4 &= ~(kHolding | kShakenOff | kOpenCued | kBiteCued);
          entity.mimicCounter1b8 = 0;
          context.enter(4, 1);
        }
      }
      else
      {
        context.ride();
        if ((lead.collisionFlags0c & kGrounded) == 0)
        {
          entity.mimicCounter1b8 = 0;
          setBits04(entity, 1, 0);
          entity.mimicFlags1b4 =
              (entity.mimicFlags1b4 & ~(kHolding | kOpenCued | kBiteCued)) | kShakenOff;
          return;
        }
        if ((entity.flags06 & 1u) != 0 || (entity.collisionFlags0c & 0x202u) != 0)
        {
          entity.mimicFlags1b4 &= ~(kHolding | kOpenCued | kBiteCued);
          setBits04(entity, 0, 1);
          context.biteAndHopOff(bearing, kDAT_003532ec_lungeOffRise);
        }
      }

      openCue(context);
      if ((entity.mimicFlags1b4 & kBiteCued) == 0 && entity.timelineCursorA8 >= 7)
      {
        sound(context.environment, kBiteCue, entity);
        entity.mimicFlags1b4 |= kBiteCued;
      }
    }

    // FUN_00283608, state 7.
    void FUN_00283608_hurt(const Context &context)
    {
      if ((context.entity.flags06 & 1u) == 0)
      {
        return;
      }
      const std::uint32_t draw = roll(context.environment) % 100u;
      if (draw >= 31u)
      {
        context.enter(2, 7);
      }
      else if (draw >= 15u)
      {
        context.enter(6, 3);
      }
      else
      {
        context.enter(5, 2);
      }
    }

    // 0x002836B0, state 8.
    void LAB_002836b0_dying(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if (entity.timelineCursorA8 < 3)
      {
        return;
      }
      entity.fadeLevel134 = 0x7F;
      entity.timelineCursorA8 = 3;
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
      setBits04(entity, 0, 1);
      entity.state60 = 9;
      entity.descriptorFlags02 = 0;
    }

    // 0x00283700, state 9.
    void LAB_00283700_fading(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if (entity.fadeLevel134 < 4)
      {
        entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 1u);
        FUN_00265ec0_destroy_entity(context.slot, context.environment);
        return;
      }
      --entity.fadeLevel134;
    }

    // FUN_00283730, state 10.
    void FUN_00283730_hop_off(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      context.drive(entity.mimicHopHeading1a4, kDAT_003532d4_leapStep);
      if ((entity.collisionFlags0c & kGrounded) == 0)
      {
        return;
      }
      sound(context.environment, kStepCue, entity);
      setBits04(entity, 1, 0);
      if ((roll(context.environment) & 1u) != 0)
      {
        context.enter(1, 6);
      }
      else
      {
        context.enter(3, 0);
      }
    }

    // FUN_002837e8, state 11.
    void FUN_002837e8_lured(const Context &context)
    {
      if (context.entity.mimicLure1be != 1)
      {
        context.enter(3, 0);
        context.entity.flags06 = static_cast<std::uint16_t>(context.entity.flags06 & 0xFFEFu);
      }
    }

    // 0x002825D0..0x0028266C: spend the damage FUN_00216140 left in +0xBE.
    void take_damage(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEFu);
      setBits04(entity, 8, 0);
      entity.staggerTimer12a =
          static_cast<std::uint16_t>(entity.staggerTimer12a - entity.pendingDamageBe);
      entity.mimicFlags1b4 = 0;
      entity.mimicCounter1b8 = 0;
      // Below zero, not at it: a mimic on exactly 0 lives.
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 0)
      {
        sound(context.environment, kDeathCue, entity);
        entity.staggerTimer12a = 0;
        entity.descriptorFlags02 = 0;
        setBits04(entity, 0, 0x11);
        context.enter(8, 5);
      }
      else
      {
        sound(context.environment, kHurtCue, entity);
        context.enter(7, 4);
      }
      entity.fadeColor138 = 0xC0;
      entity.mimicInvulnerable1bc = 0x1E0;
      entity.hitFlagsC2 = 0;
      entity.pendingDamageBe = 0;
    }
  } // namespace

  void FUN_00282588_mimic82(OriginalEntity &entity,
                            std::size_t slot,
                            const ActorEnvironment &environment,
                            ActorTrace &trace)
  {
    // No FUN_0023a068 freeze gate here, unlike most enemies.
    const Context context{entity, slot, environment};
    if (entity.mimicInvulnerable1bc != 0)
    {
      entity.mimicInvulnerable1bc =
          static_cast<std::int16_t>(entity.mimicInvulnerable1bc - environment.frameTicks);
      if (entity.mimicInvulnerable1bc <= 0)
      {
        entity.mimicInvulnerable1bc = 0;
        entity.fadeColor138 = 0;
      }
    }
    else if (entity.pendingDamageBe != 0)
    {
      take_damage(context);
    }

    // FUN_002cdc58: no lure can be registered; see the header.
    entity.mimicLure1be = 0;

    const std::uint16_t state = entity.state60;
    trace.recordStateDispatch(entity.typeId00, state,
                              environment.dispatchTable->stateHandler(
                                  kPTR_FUN_003259e8_mimic82States, kMimic82StateCount, state),
                              state < kMimic82StateCount);
    switch (state)
    {
    case 0: FUN_002826f8_init(context); break;
    case 1: LAB_002827a0_wander(context); break;
    case 2: FUN_00282ab0_chase(context); break;
    case 3: FUN_00282c30_wait(context, 10, 7); break;
    case 4: FUN_00282c30_wait(context, 5, 2); break;
    case 5: FUN_00282e60_leap_on(context); break;
    case 6: FUN_002832b8_lunge(context); break;
    case 7: FUN_00283608_hurt(context); break;
    case 8: LAB_002836b0_dying(context); break;
    case 9: LAB_00283700_fading(context); break;
    case 10: FUN_00283730_hop_off(context); break;
    case 11: FUN_002837e8_lured(context); break;
    default: break;
    }
  }

} // namespace orphen::ported::entity
