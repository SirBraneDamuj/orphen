#include "ported/entity/original_field_walker.h"

#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/original_enemy_attack.h"
#include "ported/entity/original_hit_test.h"
#include "ported/script/object_registers.h"

#include <cmath>
#include <cstdint>

namespace orphen::ported::entity
{
  namespace
  {
    using orphen::ported::script::FUN_00216690_wrapAngle;

    // SLUS_200.11 0x00354708..0x00354754, in order.
    inline constexpr float kPi = 3.141592025756836f;            // 0x354708, 2C, 40, 54
    inline constexpr float kTwoPi = 6.283184051513672f;         // 0x354718, 3C
    inline constexpr float kQuarterTurn = 1.570796012878418f;   // 0x354738, 44, 48
    inline constexpr float kDAT_0035470c_hardKnock = 0.001f;    // per tick
    inline constexpr float kDAT_00354710_lightKnock = 0.0005f;
    inline constexpr float kDAT_00354714_levelGap = 0.8f;
    inline constexpr float kDAT_0035471c_walkSpeed = 0.001f;
    inline constexpr float kDAT_00354724_attackCone = 1.0471973419189453f; // 60 degrees
    inline constexpr float kDAT_00354728_hopBackRange = 0.8f;
    inline constexpr float kDAT_00354730_shortAttackRange = 1.2f;
    inline constexpr float kDAT_00354734_walkTurnRate = 0.0028f;
    inline constexpr float kDAT_0035474c_attackTurnRate = 0.003f;
    inline constexpr float kDAT_00354750_hopSpeed = 0.0025f;
    // FUN_002d5cc0's literals.
    inline constexpr float kNoticeRange = 1.75f;
    inline constexpr float kNoticeHeight = 0.5f;
    // FUN_0023a0a8's: two probes ahead, and the highest step it accepts.
    inline constexpr float kDAT_003525e0_nearProbe = 0.3f;
    inline constexpr float kDAT_003525e4_farProbe = 0.8f;
    inline constexpr float kDAT_003525e8_maxStep = 0.28f;

    inline constexpr std::uint16_t kHurtCue = 0x21;       // FUN_002d6510
    inline constexpr std::uint16_t kDeathCue = 0x23;      // FUN_002d6500
    inline constexpr std::uint16_t kWalkCue = 0x198;      // FUN_002d6550
    inline constexpr std::uint16_t kHopCue = 0x199;       // FUN_002d6540
    inline constexpr std::uint16_t kAttackCue = 0x19A;    // FUN_002d6530
    inline constexpr std::uint16_t kIdleCue = 0x19B;      // FUN_002d6520

    // 0x00355E10, the one attack record, shared by every walker. State 0 fills
    // it once (iGpffffb5c0).
    orphen::ported::resource::HitParameters &DAT_00355e10_attack()
    {
      static orphen::ported::resource::HitParameters record{};
      return record;
    }

    struct Context
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;

      const OriginalEntity &lead() const { return environment.entityPool->slot(0); }
      float ticks() const { return static_cast<float>(environment.frameTicks); }
      std::uint32_t FUN_00216868_random() const
      {
        return environment.random ? environment.random() : 0u;
      }
      void sound(std::uint16_t cue) const
      {
        if (environment.FUN_00267d38_playSound)
        {
          environment.FUN_00267d38_playSound(cue, entity);
        }
      }
      // The clip's own cue mark, on the frame it is reached.
      void soundOnMark(std::uint16_t cue) const
      {
        if ((entity.flags06 & 8u) != 0 && (entity.flagsAa & 0x100u) != 0)
        {
          sound(cue);
        }
      }
      // FUN_0023a418 and FUN_0023a480.
      float leadDistance() const
      {
        const float dx = lead().positionX20 - entity.positionX20;
        const float dz = lead().positionZ24 - entity.positionZ24;
        return std::sqrt(dx * dx + dz * dz);
      }
      float leadBearing() const
      {
        return std::atan2(lead().positionZ24 - entity.positionZ24,
                          lead().positionX20 - entity.positionX20);
      }
      void drive(float heading, float distance) const
      {
        entity.desiredDeltaX30 += distance * std::cos(heading);
        entity.desiredDeltaZ34 += distance * std::sin(heading);
      }
    };

    // FUN_002d5c30: start a fresh walk, up to 45 degrees off the current facing.
    void FUN_002d5c30_walk(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      const auto degrees = static_cast<std::int32_t>(context.FUN_00216868_random() % 90u) - 45;
      entity.walkerHeading1a0 =
          FUN_00216690_wrapAngle(entity.facingRadians5c + (static_cast<float>(degrees) * kTwoPi) / 360.0f);
      entity.walkerSpeed19c = kDAT_0035471c_walkSpeed;
      entity.fadeRamp62 = 0xB40;
      FUN_00225bf0_set_state_and_animation(entity, 3, 1);
    }

    // FUN_0023a0a8: can it walk that way? Both probes need floor no more than a
    // step up, carrying the terrain it is required to stand on.
    bool FUN_0023a0a8_way_clear(const Context &context, float heading)
    {
      const OriginalEntity &entity = context.entity;
      const ActorEnvironment &environment = context.environment;
      if (!environment.FUN_00227798_probe)
      {
        return false;
      }
      std::uint32_t terrain = 0xFFFFFFFFu;
      bool floorMissing = false;
      const auto rise = [&](float distance) {
        const NavGroundProbe probe = environment.FUN_00227798_probe(
            entity.positionX20 + distance * std::cos(heading),
            entity.positionZ24 + distance * std::sin(heading), entity.positionY28);
        const auto primitive = environment.mapPrimitive
                                   ? environment.mapPrimitive(probe.DAT_00354d4e_packedPrimitive)
                                   : std::nullopt;
        floorMissing = floorMissing || !primitive.has_value();
        terrain &= primitive.has_value() ? primitive->terrainFlags : 0u;
        return probe.height - entity.positionY28;
      };
      const float nearRise = rise(kDAT_003525e0_nearProbe);
      // The original leaves the far height unset when the near probe finds no
      // floor and then compares it anyway. The near one is 128 there, so it
      // fails either way.
      const float farRise = floorMissing ? nearRise : rise(kDAT_003525e4_farProbe);
      if (entity.requiredTerrainMask78 != 0 && (terrain & entity.requiredTerrainMask78) == 0)
      {
        return false;
      }
      return nearRise <= kDAT_003525e8_maxStep && farRise <= kDAT_003525e8_maxStep;
    }

    // FUN_002d5cc0: react to the player. 1 = attacking or hopping back,
    // -1 = turning to face them, 0 = nothing to react to.
    std::int32_t FUN_002d5cc0_notice(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      const OriginalEntity &lead = context.lead();
      if (entity.walkerCooldown1a6 >= 1 || context.environment.cGpffffb6d0_deathLatch ||
          (lead.halfword04 & 0x10u) != 0 ||
          !(std::fabs(entity.groundHeight4c - lead.groundHeight4c) < kNoticeHeight))
      {
        return 0;
      }
      const float distance = context.leadDistance();
      if (!(distance < kNoticeRange))
      {
        return 0;
      }
      entity.walkerHeading1a0 = context.leadBearing();
      const float offset = FUN_00216690_wrapAngle(entity.walkerHeading1a0 - entity.facingRadians5c);
      if (offset <= -kDAT_00354724_attackCone || kDAT_00354724_attackCone <= offset)
      {
        entity.walkerTurning1a8 = 1;
        return -1;
      }
      if (distance < kDAT_00354728_hopBackRange && entity.state60 != 5 &&
          FUN_0023a0a8_way_clear(context, entity.facingRadians5c + kPi))
      {
        entity.walkerHeading1a0 = entity.facingRadians5c + kPi;
        FUN_00225bf0_set_state_and_animation(entity, 5, 2);
        return 1;
      }
      FUN_00225bf0_set_state_and_animation(
          entity, 4, distance < kDAT_00354730_shortAttackRange ? 0x0E : 0);
      return 1;
    }

    // FUN_002d5e48, state 0.
    void FUN_002d5e48_init(const Context &context)
    {
      const auto *table = context.environment.DAT_00354d6c_hitParameters;
      if (table != nullptr)
      {
        const auto record =
            table->FUN_00216078_record(static_cast<std::int16_t>(context.entity.typeId00), 0);
        if (record.has_value())
        {
          DAT_00355e10_attack() = *record;
        }
      }
      FUN_002d5c30_walk(context);
    }

    // 0x002D5E90, state 1.
    void LAB_002d5e90_lured(const Context &context)
    {
      if (context.entity.walkerLure1a4 == 1)
      {
        return;
      }
      context.entity.flags06 = static_cast<std::uint16_t>(context.entity.flags06 & 0xFFEFu);
      FUN_002d5c30_walk(context);
    }

    // FUN_002d5ec0, state 2.
    void FUN_002d5ec0_idle(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if ((entity.flags06 & 1u) != 0)
      {
        if (entity.animationA0 == 3)
        {
          FUN_00225bc8_set_animation(entity, 4);
        }
        else
        {
          FUN_002d5c30_walk(context);
        }
      }
      if (entity.animationA0 == 4)
      {
        context.soundOnMark(kIdleCue);
      }
    }

    // 0x002D5F58, state 3.
    void LAB_002d5f58_walking(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      const float turn =
          FUN_0023a320_approach_angle(entity.facingRadians5c, entity.walkerHeading1a0,
                                      context.ticks() * kDAT_00354734_walkTurnRate);
      if (turn == 0.0f)
      {
        entity.walkerTurning1a8 = 0;
      }
      else
      {
        entity.facingRadians5c += turn;
        // Turning on the spot: nothing else until it is round.
        if (entity.walkerTurning1a8 != 0)
        {
          return;
        }
      }

      if (entity.walkerLure1a4 == 1)
      {
        entity.state60 = 1;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
        return;
      }

      // Stopped by terrain: try a quarter turn either way, then back.
      if ((entity.collisionFlags0c & 0x202u) != 0)
      {
        const auto degrees = static_cast<std::int32_t>(context.FUN_00216868_random() % 30u) - 15;
        const float jitter = (static_cast<float>(degrees) * kTwoPi) / 360.0f;
        for (const float quarter : {kQuarterTurn, -kQuarterTurn, kPi})
        {
          entity.walkerHeading1a0 =
              FUN_00216690_wrapAngle(entity.facingRadians5c + quarter + jitter);
          if (FUN_0023a0a8_way_clear(context, entity.walkerHeading1a0))
          {
            entity.walkerTurning1a8 = 1;
            return;
          }
        }
        FUN_00225bf0_set_state_and_animation(entity, 2, 5);
        return;
      }

      // Stopped by a body: turn a quarter away from it.
      if ((entity.collisionFlags0c & 0x60u) != 0)
      {
        float offset = 0.0f;
        if (entity.blockedBy64 >= 0 &&
            static_cast<std::size_t>(entity.blockedBy64) < context.environment.entityPool->slotCount())
        {
          const OriginalEntity &blocker =
              context.environment.entityPool->slot(static_cast<std::size_t>(entity.blockedBy64));
          const float bearing = std::atan2(blocker.positionZ24 - entity.positionZ24,
                                           blocker.positionX20 - entity.positionX20);
          offset = FUN_00216690_wrapAngle(bearing - entity.facingRadians5c);
        }
        entity.walkerHeading1a0 = FUN_00216690_wrapAngle(
            offset < 0.0f ? entity.facingRadians5c + kQuarterTurn
                          : entity.facingRadians5c - kQuarterTurn);
        entity.walkerTurning1a8 = 1;
        return;
      }

      if (FUN_002d5cc0_notice(context) != 0)
      {
        return;
      }

      entity.fadeRamp62 =
          static_cast<std::uint16_t>(entity.fadeRamp62 - context.environment.frameTicks);
      if (static_cast<std::int16_t>(entity.fadeRamp62) > 0)
      {
        context.drive(entity.facingRadians5c, entity.walkerSpeed19c * context.ticks());
        context.soundOnMark(kWalkCue);
        return;
      }
      FUN_00225bf0_set_state_and_animation(
          entity, 2, context.FUN_00216868_random() % 1000u > 499u ? 3 : 5);
    }

    // FUN_002d6220, state 4.
    void FUN_002d6220_attack(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if (entity.timelineCursorA8 == 0)
      {
        // Still on the clip's first key: keep aiming.
        entity.facingRadians5c +=
            FUN_0023a320_approach_angle(entity.facingRadians5c, context.leadBearing(),
                                        context.ticks() * kDAT_0035474c_attackTurnRate);
      }
      else if ((entity.flags06 & 1u) != 0)
      {
        entity.walkerCooldown1a6 = 0x3C0;
        FUN_00215e48_clear_hit_set(entity);
        FUN_002d5c30_walk(context);
      }
      else if (entity.walkerCooldown1a6 <= 0 && context.environment.hitTest != nullptr &&
               FUN_002148a8_swept_hit_test(entity, context.slot, DAT_00355e10_attack(),
                                           *context.environment.hitTest) != 0)
      {
        entity.walkerCooldown1a6 = 0x1E0;
        FUN_00215e48_clear_hit_set(entity);
      }
      context.soundOnMark(kAttackCue);
    }

    // FUN_002d6308, state 5.
    void FUN_002d6308_hop_back(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if ((entity.flags06 & 1u) != 0)
      {
        FUN_002d5c30_walk(context);
      }
      else if ((entity.flagsAa & 0x200u) != 0)
      {
        if ((entity.collisionFlags0c & 0x262u) != 0)
        {
          if (FUN_002d5cc0_notice(context) < 1)
          {
            FUN_002d5c30_walk(context);
          }
          return;
        }
        context.drive(entity.walkerHeading1a0, context.ticks() * kDAT_00354750_hopSpeed);
      }
      context.soundOnMark(kHopCue);
    }

    // FUN_002d63f8, states 6 and 7: pushed backwards until the clip ends.
    void FUN_002d63f8_knocked_back(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if ((entity.flags06 & 0x11u) == 0)
      {
        context.drive(entity.facingRadians5c + kPi, entity.walkerSpeed19c * context.ticks());
        return;
      }
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEFu);
      FUN_002d5c30_walk(context);
    }

    // FUN_002d64a8, state 8. +0x04 bit 0x800 hands the slot to FUN_0023A568.
    void FUN_002d64a8_death(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if ((entity.flags06 & 1u) == 0)
      {
        return;
      }
      FUN_00225bc8_set_animation(entity, static_cast<std::uint16_t>(entity.animationA0 + 2));
      context.sound(kDeathCue);
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x800u);
    }

    // 0x002D5A70..0x002D5B4C: spend the damage FUN_00216140 left in +0xBE.
    void take_damage(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if ((entity.flags06 & 0x10u) == 0)
      {
        entity.facingRadians5c = FUN_00216690_wrapAngle(entity.hitDirectionC4 + kPi);
      }
      entity.staggerTimer12a =
          static_cast<std::uint16_t>(entity.staggerTimer12a - entity.pendingDamageBe);
      if (static_cast<std::int16_t>(entity.staggerTimer12a) <= 0)
      {
        entity.staggerTimer12a = 0;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEFu);
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x11u);
        FUN_00225bf0_set_state_and_animation(
            entity, 8, static_cast<std::uint16_t>((context.FUN_00216868_random() & 1u) | 0x0Au));
      }
      else
      {
        context.sound(kHurtCue);
        const bool hard = entity.hitReactionBc == 0x12;
        entity.walkerSpeed19c = hard ? kDAT_0035470c_hardKnock : kDAT_00354710_lightKnock;
        FUN_00225bf0_set_state_and_animation(entity, hard ? 6 : 7, hard ? 8 : 9);
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
      }
      entity.hitFlagsC2 = 0;
      entity.pendingDamageBe = 0;
    }
  } // namespace

  void LAB_002d5a50_walker63(OriginalEntity &entity,
                             std::size_t slot,
                             const ActorEnvironment &environment,
                             ActorTrace &trace)
  {
    if (FUN_0023a068_freeze_gate(entity, environment.frameTicks))
    {
      return;
    }
    const Context context{entity, slot, environment};
    if (entity.pendingDamageBe != 0)
    {
      take_damage(context);
    }

    // FUN_002cdc58: no lure can be registered; see the header.
    entity.walkerLure1a4 = 0;
    if (entity.walkerCooldown1a6 > 0)
    {
      entity.walkerCooldown1a6 =
          static_cast<std::int16_t>(entity.walkerCooldown1a6 - environment.frameTicks);
    }

    // +0x04 bit 0x2000 lets the player pass through it. It goes up while the
    // player stands on it, and comes down once they are clear.
    const OriginalEntity &lead = context.lead();
    if ((entity.halfword04 & 0x2000u) != 0 &&
        (entity.radius54 + lead.radius54 < context.leadDistance() ||
         kDAT_00354714_levelGap <= std::fabs(entity.groundHeight4c - lead.groundHeight4c)))
    {
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xDFFFu);
    }
    if (lead.interactTarget68 == static_cast<std::int32_t>(slot))
    {
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x2000u);
    }

    const std::uint16_t state = entity.state60;
    trace.recordStateDispatch(entity.typeId00, state,
                              environment.dispatchTable->stateHandler(
                                  kPTR_FUN_00326a48_walker63States, kWalker63StateCount, state),
                              state < kWalker63StateCount);
    switch (state)
    {
    case 0: FUN_002d5e48_init(context); break;
    case 1: LAB_002d5e90_lured(context); break;
    case 2: FUN_002d5ec0_idle(context); break;
    case 3: LAB_002d5f58_walking(context); break;
    case 4: FUN_002d6220_attack(context); break;
    case 5: FUN_002d6308_hop_back(context); break;
    case 6:
    case 7: FUN_002d63f8_knocked_back(context); break;
    case 8: FUN_002d64a8_death(context); break;
    default: break;
    }
  }

} // namespace orphen::ported::entity
