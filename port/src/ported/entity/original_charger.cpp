#include "ported/entity/original_charger.h"

#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/original_enemy_attack.h"
#include "ported/entity/original_hit_test.h"
#include "ported/model/psc3_skeleton.h"

#include <array>
#include <cmath>
#include <cstdint>

namespace orphen::ported::entity
{
  namespace
  {
    using namespace battle_enemy;

    // Read out of SLUS_200.11. The turn rates are one word per state, all ten
    // degrees a frame.
    inline constexpr float kTau = 6.283184051513672f; // fGpffffa554/a558/a580, DAT_00354B20
    inline constexpr float kTenDegrees = 0.17453289031982422f;
    inline constexpr float kDAT_003544d4_sidestep = 0.785398006439209f;
    inline constexpr float kFGpffffa57c_behind = 3.141592025756836f;
    inline constexpr float kFGpffffa584_dustRadius = 0.10000000149011612f;
    inline constexpr float kDAT_00354b18_innerSplay = 0.5235986709594727f;
    inline constexpr float kDAT_00354b1c_outerSplay = 2.0943946838378906f;
    inline constexpr float kFGpffffaba0_shotPulse = 0.10000000149011612f;
    inline constexpr float kFGpffffaba4_shotPulseRate = 0.17453289031982422f;

    inline constexpr std::int32_t kShotTypeId = 0x116;
    inline constexpr std::int32_t kDustTypeId = 0x121;

    inline constexpr std::uint16_t kRunCue = 0x1D3;
    inline constexpr std::uint16_t kHoldCue = 0x1D4;
    inline constexpr std::uint16_t kDeathCue = 0x1D6;
    inline constexpr std::uint16_t kStepCue = 0x1D7;
    inline constexpr std::uint16_t kWindUpCue = 0x1D8;
    inline constexpr std::uint16_t kThrowCue = 0x1D9;

    // 0x0058B6F0/F4/F8, the type's three attack records.
    EnemyAttackRecords &DAT_0058b6f0_chargerAttacks()
    {
      static EnemyAttackRecords records;
      return records;
    }

    struct Charger
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;
      EntityPool &pool;

      Record own() const { return Record{environment, entity.battleActorRecord198}; }
      float step() const
      {
        return ((entity.chargerSpeed1a0 + own().reach()) *
                static_cast<float>(environment.frameTicks)) /
               32000.0f;
      }
    };

    // FUN_002E9AB8.
    void FUN_002e9ab8_spawn_dust(float scale,
                                 float heading,
                                 const OriginalEntity &from,
                                 float x,
                                 float z,
                                 float y,
                                 std::int8_t kind,
                                 const ActorEnvironment &environment)
    {
      const std::size_t piece = allocate(kDustTypeId, environment);
      if (piece >= kEntitySlotCount)
      {
        return;
      }
      OriginalEntity &dust = environment.entityPool->slot(piece);
      dust.animationA0 = 0;
      dust.groundHeight4c = from.groundHeight4c;
      dust.facingRadians5c = heading;
      dust.previousGroundHeight50 = from.previousGroundHeight50;
      dust.scaleZ150 = scale;
      dust.scale14c = scale;
      dust.positionX20 = x;
      dust.positionZ24 = z;
      dust.positionY28 = y;
      if (kind == 0)
      {
        dust.fadeRamp62 = static_cast<std::uint16_t>(((roll(environment) % 0x14u) + 0x50u) * 0x20u);
        dust.flags06 = static_cast<std::uint16_t>(dust.flags06 | 0x10u);
      }
      else if (kind == 1)
      {
        dust.fadeRamp62 = 0xA00;
        dust.flags06 = static_cast<std::uint16_t>(dust.flags06 | 0x10u);
      }
      else if (kind == 2)
      {
        dust.fadeRamp62 = 0;
      }
      dust.chargerDustKind19a = kind;
      dust.chargerDustLife198 = static_cast<std::int16_t>(dust.fadeRamp62);
    }

    // FUN_002CCC70: one puff behind it every five frames of the charge.
    void FUN_002ccc70_trail_dust(Charger &c)
    {
      OriginalEntity &entity = c.entity;
      entity.chargerDustTimer1a8 = countdown(entity.chargerDustTimer1a8, c.environment);
      if (entity.chargerDustTimer1a8 == 0)
      {
        entity.chargerDustTimer1a8 = 0xA0;
        FUN_002e9ab8_spawn_dust(1.0f, entity.facingRadians5c + kFGpffffa57c_behind, entity,
                                entity.positionX20, entity.positionZ24, entity.positionY28, 2,
                                c.environment);
      }
    }

    // FUN_002CCCE0: a ring of `count` puffs every `interval` frames.
    void FUN_002ccce0_ring_dust(Charger &c, std::int32_t interval, std::int32_t count)
    {
      OriginalEntity &entity = c.entity;
      entity.chargerDustTimer1a8 = countdown(entity.chargerDustTimer1a8, c.environment);
      if (entity.chargerDustTimer1a8 != 0)
      {
        return;
      }
      entity.chargerDustTimer1a8 = static_cast<std::uint16_t>(interval << 5);
      float heading =
          (static_cast<float>((roll(c.environment) % 0x24u) * 10u) * kTau) / 360.0f;
      const float step = static_cast<float>(0x168 / count) * kTau;
      for (; count > 0; --count)
      {
        const float x = entity.positionX20 + kFGpffffa584_dustRadius * std::cos(heading);
        const float z = entity.positionZ24 + kFGpffffa584_dustRadius * std::sin(heading);
        const float y =
            entity.positionY28 + static_cast<float>((roll(c.environment) % 3u) * 10u) / 100.0f;
        FUN_002e9ab8_spawn_dust(0.5f, heading, entity, x, z, y, 1, c.environment);
        heading += step / 360.0f;
      }
    }

    // FUN_002CCBF8: a box one unit across and one high, attack record 0.
    std::int8_t FUN_002ccbf8_charge_hit_test(Charger &c)
    {
      if (c.environment.hitTest == nullptr)
      {
        return 0;
      }
      const OriginalEntity &entity = c.entity;
      const std::array<float, 6> box{entity.positionX20 - 0.5f, entity.positionX20 + 0.5f,
                                     entity.positionZ24 - 0.5f, entity.positionZ24 + 0.5f,
                                     entity.positionY28,        entity.positionY28 + 1.0f};
      return FUN_00215ac8_box_hit_test(c.entity, c.slot, box,
                                       DAT_0058b6f0_chargerAttacks().record[0],
                                       *c.environment.hitTest);
    }

    // FUN_002EF1F0: the four shots, two ahead and two behind.
    void FUN_002ef1f0_throw_shots(const OriginalEntity &from,
                                  const OriginalEntity &target,
                                  const orphen::ported::resource::HitParameters &parameters,
                                  const ActorEnvironment &environment)
    {
      const std::array<float, 4> splay{kDAT_00354b18_innerSplay, kDAT_00354b1c_outerSplay,
                                       -kDAT_00354b18_innerSplay, -kDAT_00354b1c_outerSplay};
      for (std::size_t index = 0; index < splay.size(); ++index)
      {
        const std::size_t piece = allocate(kShotTypeId, environment);
        if (piece >= kEntitySlotCount)
        {
          return;
        }
        OriginalEntity &shot = environment.entityPool->slot(piece);
        shot.fadeRamp62 = 0x3C0;
        shot.groundHeight4c = from.groundHeight4c;
        shot.animationA0 = 0;
        shot.previousGroundHeight50 = from.previousGroundHeight50;
        shot.scaleZ150 = 0.5f;
        shot.scale14c = 0.5f;
        shot.chargerShotPhase1cc = 0;
        shot.chargerShotTicks1c0 = 0.0f;
        shot.chargerShotPulse1c8 = 0.0f;
        shot.hitParameters198 = parameters.packed();
        shot.positionX20 = from.positionX20;
        shot.positionZ24 = from.positionZ24;
        shot.positionY28 = from.positionY28 + static_cast<float>(index * 10u) / 100.0f;
        const float heading = from.facingRadians5c + splay[index];
        const float bow = static_cast<float>((roll(environment) & 1u) + 1u);
        shot.chargerShotX19c = {shot.positionX20, shot.positionX20 + bow * std::cos(heading),
                                target.positionX20};
        shot.chargerShotZ1a8 = {shot.positionZ24, shot.positionZ24 + bow * std::sin(heading),
                                target.positionZ24};
        shot.chargerShotY1b4 = {
            shot.positionY28,
            shot.positionY28 + static_cast<float>((roll(environment) & 1u) + 1u),
            target.positionY28 + target.height58 * 0.5f};
        const float tilt =
            (static_cast<float>((roll(environment) % 3u) * 10u + 10u) * kTau) / 360.0f;
        shot.chargerShotTilt1c4 = splay[index] < 0.0f ? tilt : -tilt;
      }
    }

    // FUN_002CCB50.
    void FUN_002ccb50_go_home(Charger &c)
    {
      OriginalEntity &entity = c.entity;
      const Record record = c.own();
      record.setCurrent(8);
      entity.chargerSpeed1a0 = 50.0f;
      const float bearing = std::atan2(record.homeZ() - entity.positionZ24,
                                       record.homeX() - entity.positionX20);
      entity.facingRadians5c = bearing;
      entity.battleDesiredFacing19c = bearing;
      FUN_00225bf0_set_state_and_animation(entity, 5, 1);
    }

    // FUN_002CBC40, and action 6, which is the same code.
    void FUN_002cbc40_idle(Charger &c)
    {
      OriginalEntity &entity = c.entity;
      entity.battleDesiredFacing19c = FUN_0023a4b8_bearing(entity, c.pool.slot(0));
      entity.fadeRamp62 =
          static_cast<std::uint16_t>(((roll(c.environment) % 100u) + 100u) * 0x20u);
      FUN_00225bf0_set_state_and_animation(entity, 1, (roll(c.environment) & 1u) == 0 ? 1 : 0);
      c.own().setCurrent(6);
    }

    // FUN_002CBC48.
    void FUN_002cbc48_action(Charger &c, std::uint8_t action)
    {
      OriginalEntity &entity = c.entity;
      const ActorEnvironment &environment = c.environment;
      if (action == 5)
      {
        action = (roll(environment) & 1u) == 0 ? 2 : 3;
      }
      switch (action)
      {
      case 1:
        FUN_00225bf0_set_state_and_animation(entity, 0, 0);
        break;
      case 2:
      {
        entity.chargerSpeed1a0 = 40.0f;
        const OriginalEntity &target = c.pool.slot(FUN_0023a958_target(entity, environment));
        entity.battleDesiredFacing19c = FUN_0023a4b8_bearing(entity, target);
        const float speed = (entity.chargerSpeed1a0 + c.own().reach()) / 1000.0f;
        entity.fadeRamp62 = static_cast<std::uint16_t>(static_cast<std::int32_t>(
            ((FUN_0023a4e8_distance(entity, target) + 2.0f) / speed) * 32.0f));
        FUN_00215e48_clear_hit_set(entity);
        FUN_00225bf0_set_state_and_animation(entity, 2, 3);
        break;
      }
      case 3:
      {
        entity.chargerSpeed1a0 = 40.0f;
        const std::size_t target = FUN_0023a958_target(entity, environment);
        entity.chargerTarget1a4 = static_cast<std::int32_t>(target);
        entity.battleDesiredFacing19c = FUN_0023a4b8_bearing(entity, c.pool.slot(target));
        FUN_00225bf0_set_state_and_animation(entity, 3, 0);
        break;
      }
      case 6:
        FUN_002cbc40_idle(c);
        return;
      case 7:
        entity.chargerSpeed1a0 = 20.0f;
        if (entity.velocityX3c == 0.0f && entity.velocityZ40 == 0.0f)
        {
          const bool left = (roll(environment) & 1u) == 0;
          const float bearing = FUN_0023a4b8_bearing(entity, c.pool.slot(0));
          const float offset = (static_cast<float>(roll(environment) % 0x2Du) * kTau) / 360.0f;
          entity.battleDesiredFacing19c = left ? bearing - offset : bearing + offset;
          entity.fadeRamp62 =
              static_cast<std::uint16_t>(((roll(environment) % 100u) + 100u) * 0x20u);
        }
        else
        {
          entity.battleDesiredFacing19c = std::atan2(entity.velocityZ40 - entity.positionZ24,
                                                     entity.velocityX3c - entity.positionX20);
        }
        FUN_00225bf0_set_state_and_animation(entity, 4, 5);
        break;
      case 8:
        FUN_002ccb50_go_home(c);
        return;
      default:
        return;
      }
      c.own().setCurrent(action);
    }

    // FUN_002CBB30. True is the original's 1: skip the damage this frame.
    bool FUN_002cbb30_action_check(Charger &c)
    {
      OriginalEntity &entity = c.entity;
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        return true;
      }
      const Record record = c.own();
      if (!record.valid())
      {
        return false;
      }
      const View view = record.read();
      if (view.pendingAction0e != 0)
      {
        record.busy(true);
        switch (view.pendingAction0e)
        {
        case 1:
        case 2:
        case 3:
        case 5:
        case 6:
        case 7:
        case 8:
          FUN_002cbc48_action(c, view.pendingAction0e);
          break;
        case 0x0A:
          FUN_00225bf0_set_state_and_animation(entity, 1, 0);
          record.setCurrent(0x0A);
          return true;
        case 0x0B:
          record.setCurrent(0x0B);
          return false;
        default:
          // FUN_002681C0's "kind(%d) NOT SCR-COMMAND(%d)".
          break;
        }
        record.setPending(0);
        return false;
      }
      if ((view.flags38 & 1u) == 0)
      {
        FUN_002cbc40_idle(c);
      }
      return false;
    }

    // State 0, FUN_002CBFD8.
    void FUN_002cbfd8_init(Charger &c)
    {
      OriginalEntity &entity = c.entity;
      entity.scale14c = 0.5f;
      entity.scaleZ150 = 0.5f;
      entity.rejectTerrainMask74 |= 0x08000000u;
      applyStats(entity, c.environment);
      entity.battleDesiredFacing19c = entity.facingRadians5c;
      entity.battleFlags96 = static_cast<std::uint8_t>(entity.battleFlags96 | 1u);
      FUN_00225bf0_set_state_and_animation(entity, 1, 0);
      FUN_00216078_fill_attack_records(entity.typeId00, DAT_0058b6f0_chargerAttacks(),
                                       c.environment);
      if (c.environment.FUN_0023f8b8_bind_battle_actor)
      {
        entity.battleActorRecord198 = c.environment.FUN_0023f8b8_bind_battle_actor(c.slot);
      }
    }

    // State 1, FUN_002CC0F8.
    void FUN_002cc0f8_hold(Charger &c)
    {
      OriginalEntity &entity = c.entity;
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFFEu);
      c.own().busy(true);
      entity.fadeRamp62 = countdown(entity.fadeRamp62, c.environment);
      if (entity.fadeRamp62 == 0 && (entity.flags06 & 1u) != 0)
      {
        c.own().busy(false);
        return;
      }
      turn(entity, kTenDegrees, c.environment); // DAT_003544CC
    }

    // State 2, FUN_002CC1C0.
    void FUN_002cc1c0_charge(Charger &c)
    {
      OriginalEntity &entity = c.entity;
      c.own().busy(true);
      if (!turn(entity, kTenDegrees, c.environment)) // DAT_003544D0
      {
        return;
      }
      entity.fadeRamp62 = countdown(entity.fadeRamp62, c.environment);
      if (entity.fadeRamp62 == 0 && (entity.flags06 & 1u) != 0)
      {
        FUN_002ccb50_go_home(c);
        return;
      }
      if (FUN_002ccbf8_charge_hit_test(c) != 0)
      {
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 1u);
        entity.battleDesiredFacing19c = (roll(c.environment) & 1u) == 0
                                            ? entity.facingRadians5c - kDAT_003544d4_sidestep
                                            : entity.facingRadians5c + kDAT_003544d4_sidestep;
      }
      FUN_002ccc70_trail_dust(c);
      moveForward(entity, c.step());
    }

    // State 3, FUN_002CC330.
    void FUN_002cc330_spell(Charger &c)
    {
      OriginalEntity &entity = c.entity;
      const ActorEnvironment &environment = c.environment;
      c.own().busy(true);
      switch (entity.animationA0)
      {
      case 0:
        if (turn(entity, kTenDegrees, environment)) // DAT_003544DC
        {
          entity.fadeRamp62 = static_cast<std::uint16_t>(static_cast<std::int32_t>(
              (2.0f / (entity.chargerSpeed1a0 / 1000.0f)) * 32.0f));
          FUN_00225bc8_set_animation(entity, 3);
        }
        return;
      case 3:
        entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
        if (entity.fadeRamp62 == 0 && (entity.flags06 & 1u) != 0)
        {
          FUN_00225bc8_set_animation(entity, 0x11);
          return;
        }
        moveForward(entity, c.step());
        return;
      case 0x11:
        if ((entity.flags06 & 4u) != 0)
        {
          sound(environment, kWindUpCue, entity);
        }
        if ((entity.flags06 & 1u) != 0)
        {
          FUN_00225bc8_set_animation(entity, 0x12);
        }
        FUN_002ccce0_ring_dust(c, 0x14, 5);
        return;
      case 0x12:
        if ((entity.flags06 & 4u) != 0)
        {
          sound(environment, kThrowCue, entity);
        }
        if ((entity.flags06 & 1u) != 0)
        {
          const std::int32_t target = entity.chargerTarget1a4;
          if (target >= 0 && static_cast<std::size_t>(target) < kEntitySlotCount)
          {
            FUN_002ef1f0_throw_shots(entity, c.pool.slot(static_cast<std::size_t>(target)),
                                     DAT_0058b6f0_chargerAttacks().record[1], environment);
          }
          sound(environment, kThrowCue, entity);
          entity.fadeRamp62 = 0xC80;
          FUN_00225bc8_set_animation(entity, 0x13);
        }
        FUN_002ccce0_ring_dust(c, 10, 7);
        return;
      case 0x13:
        if (signedRoll(environment, 5) == 1 && (entity.flags06 & 1u) != 0)
        {
          sound(environment, kHoldCue, entity);
        }
        entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
        if (entity.fadeRamp62 == 0 && (entity.flags06 & 1u) != 0)
        {
          FUN_002ccb50_go_home(c);
        }
        FUN_002ccce0_ring_dust(c, 0x14, 3);
        return;
      default:
        return;
      }
    }

    // State 4, FUN_002CC620.
    void FUN_002cc620_wander(Charger &c)
    {
      OriginalEntity &entity = c.entity;
      const ActorEnvironment &environment = c.environment;
      float step = c.step();
      c.own().busy(true);
      if (entity.velocityX3c == 0.0f && entity.velocityZ40 == 0.0f)
      {
        entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
        if (entity.fadeRamp62 == 0)
        {
          FUN_002ccb50_go_home(c);
          return;
        }
      }
      else
      {
        const float distance =
            FUN_0023a6a0_distance_to(entity, entity.velocityX3c, entity.velocityZ40);
        if (distance <= entity.radius54)
        {
          entity.velocityX3c = 0.0f;
          entity.velocityZ40 = 0.0f;
          c.own().busy(false);
          return;
        }
        if (distance < step)
        {
          step = distance;
        }
      }
      if ((entity.collisionFlags0c & 0x62u) != 0)
      {
        entity.battleDesiredFacing19c = entity.facingRadians5c + kTenDegrees; // DAT_003544E0
      }
      turn(entity, kTenDegrees, environment); // DAT_003544E4
      // Two alternating hops, 5 and 6, each moving for only part of its clip.
      if (entity.animationA0 == 5)
      {
        if ((entity.flags06 & 1u) != 0)
        {
          FUN_00225bc8_set_animation(entity, 6);
          return;
        }
        if (static_cast<std::int16_t>(entity.timelineCursorA8) < 5)
        {
          return;
        }
      }
      else
      {
        if ((entity.flags06 & 1u) != 0)
        {
          FUN_00225bc8_set_animation(entity, 5);
          return;
        }
        if (3 < static_cast<std::int16_t>(entity.timelineCursorA8))
        {
          return;
        }
      }
      moveForward(entity, step);
    }

    // State 5, FUN_002CC868.
    void FUN_002cc868_return(Charger &c)
    {
      OriginalEntity &entity = c.entity;
      const Record record = c.own();
      record.busy(true);
      turn(entity, kTenDegrees, c.environment); // fGpffffa578
      const float homeX = record.homeX();
      const float homeZ = record.homeZ();
      const float distance = FUN_0023a6a0_distance_to(entity, homeX, homeZ);
      if (distance <= entity.radius54)
      {
        entity.positionX20 = homeX;
        entity.positionZ24 = homeZ;
        record.busy(false);
        return;
      }
      const float bearing = std::atan2(homeZ - entity.positionZ24, homeX - entity.positionX20);
      if ((entity.collisionFlags0c & 0x62u) == 0)
      {
        entity.battleDesiredFacing19c = bearing;
      }
      else
      {
        // Blocked: steer away from the side home is on.
        const float side =
            orphen::ported::model::FUN_002166e8_angle_delta(entity.facingRadians5c, bearing);
        entity.battleDesiredFacing19c =
            0.0f <= side ? entity.facingRadians5c - kTenDegrees : entity.facingRadians5c + kTenDegrees;
      }
      if (4 < static_cast<std::int16_t>(entity.timelineCursorA8))
      {
        float step = c.step();
        if (distance < step)
        {
          step = distance;
        }
        moveForward(entity, step);
      }
    }

    // State 6, FUN_002CCA70.
    void FUN_002cca70_death(Charger &c)
    {
      OriginalEntity &entity = c.entity;
      c.own().busy(true);
      if (entity.timelineCursorA8 == 4 && (entity.flags06 & 4u) != 0)
      {
        sound(c.environment, kDeathCue, entity);
      }
      if ((entity.flags06 & 1u) != 0 && (entity.flags06 & 0x10u) == 0)
      {
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x801u);
      }
    }

    // State 7, FUN_002CCAF8.
    void FUN_002ccaf8_stagger(Charger &c)
    {
      c.own().busy(true);
      c.entity.fadeRamp62 = countdown(c.entity.fadeRamp62, c.environment);
      if (c.entity.fadeRamp62 == 0)
      {
        FUN_002ccb50_go_home(c);
      }
    }
  } // namespace

  void FUN_002cb9a8_charger_a5(OriginalEntity &entity,
                               std::size_t slot,
                               const ActorEnvironment &environment,
                               ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr)
    {
      return;
    }
    Charger c{entity, slot, environment, *environment.entityPool};
    entity.rejectTerrainMask74 |= 0x08000000u;
    if (!FUN_002cbb30_action_check(c))
    {
      if (FUN_0023a068_freeze_gate(entity, environment.frameTicks))
      {
        return;
      }
      if (entity.pendingDamageBe != 0)
      {
        entity.staggerTimer12a =
            static_cast<std::uint16_t>(entity.staggerTimer12a - entity.pendingDamageBe);
        if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
        {
          entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
          FUN_00225bf0_set_state_and_animation(entity, 6, (roll(environment) & 1u) == 0 ? 10 : 9);
        }
        else
        {
          entity.fadeRamp62 = 0x3C0;
          FUN_00225bf0_set_state_and_animation(entity, 7, (roll(environment) & 1u) == 0 ? 8 : 7);
        }
        entity.hitFlagsC2 = 0;
        entity.pendingDamageBe = 0;
      }
    }

    if (entity.animationA0 == 3 && (entity.flags06 & 4u) != 0)
    {
      sound(environment, kRunCue, entity);
    }
    if ((entity.animationA0 == 5 || entity.animationA0 == 1) && (entity.flags06 & 1u) != 0)
    {
      sound(environment, kStepCue, entity);
    }

    const std::uint16_t state = entity.state60;
    trace.recordStateDispatch(entity.typeId00, state,
                              environment.dispatchTable->stateHandler(
                                  kPTR_FUN_00326620_chargerA5States, kChargerA5StateCount, state),
                              state < kChargerA5StateCount);
    switch (state)
    {
    case 0: FUN_002cbfd8_init(c); break;
    case 1: FUN_002cc0f8_hold(c); break;
    case 2: FUN_002cc1c0_charge(c); break;
    case 3: FUN_002cc330_spell(c); break;
    case 4: FUN_002cc620_wander(c); break;
    case 5: FUN_002cc868_return(c); break;
    case 6: FUN_002cca70_death(c); break;
    case 7: FUN_002ccaf8_stagger(c); break;
    default: break;
    }
  }

  void FUN_002eefc0_charger_shot(OriginalEntity &entity,
                                 std::size_t slot,
                                 const ActorEnvironment &environment)
  {
    if ((entity.collisionFlags0c & 0x4066u) != 0)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }
    const auto parameters =
        orphen::ported::resource::HitParameters::unpack(entity.hitParameters198);
    if (FUN_002ef510_effect_hit_test(entity, slot, parameters, environment) != 0)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }
    const float ticks = static_cast<float>(environment.frameTicks);
    if (entity.chargerShotPhase1cc == 0)
    {
      entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
      if (entity.fadeRamp62 != 0)
      {
        entity.desiredDeltaY38 += (ticks * 20.0f) / 32000.0f;
        return;
      }
      entity.chargerShotX19c[0] = entity.positionX20;
      entity.chargerShotZ1a8[0] = entity.positionZ24;
      entity.chargerShotY1b4[0] = entity.positionY28;
      entity.rotationY158 = entity.chargerShotTilt1c4;
      entity.fadeRamp62 = static_cast<std::uint16_t>(((roll(environment) % 0x32u) + 100u) * 0x20u);
      entity.chargerShotPhase1cc = static_cast<std::uint8_t>(entity.chargerShotPhase1cc + 1u);
      return;
    }
    const float t = entity.chargerShotTicks1c0 /
                    static_cast<float>(static_cast<std::int16_t>(entity.fadeRamp62));
    entity.scale14c = std::sin(entity.chargerShotPulse1c8) * kFGpffffaba0_shotPulse + 0.5f;
    if (1.0f <= t)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }
    entity.desiredDeltaX30 += FUN_0023a990_bezier(t, entity.chargerShotX19c) - entity.positionX20;
    entity.desiredDeltaZ34 += FUN_0023a990_bezier(t, entity.chargerShotZ1a8) - entity.positionZ24;
    entity.desiredDeltaY38 += FUN_0023a990_bezier(t, entity.chargerShotY1b4) - entity.positionY28;
    entity.chargerShotTicks1c0 += ticks;
    entity.chargerShotPulse1c8 += ticks * kFGpffffaba4_shotPulseRate * 0.03125f;
  }

  void FUN_002e9898_charger_dust(OriginalEntity &entity,
                                 std::size_t slot,
                                 const ActorEnvironment &environment)
  {
    const float left = static_cast<float>(static_cast<std::int16_t>(entity.fadeRamp62)) /
                       static_cast<float>(entity.chargerDustLife198);
    float speed = 0.0f;
    switch (entity.chargerDustKind19a)
    {
    case 0:
      entity.poseColumnAc =
          static_cast<std::uint16_t>(static_cast<std::int32_t>(9.0f - left * 9.0f) + 1);
      entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
      if (entity.fadeRamp62 == 0)
      {
        FUN_00265ec0_destroy_entity(slot, environment);
        return;
      }
      entity.desiredDeltaY38 += perTick(5.0f, environment);
      return;
    case 1:
      entity.scaleZ150 = 2.0f - left;
      entity.scale14c = 2.0f - left;
      entity.poseColumnAc =
          static_cast<std::uint16_t>(static_cast<std::int32_t>(9.0f - left * 9.0f) + 1);
      entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
      if (entity.fadeRamp62 == 0)
      {
        FUN_00265ec0_destroy_entity(slot, environment);
        return;
      }
      speed = 10.0f;
      break;
    case 2:
      if ((entity.flags06 & 1u) != 0)
      {
        FUN_00265ec0_destroy_entity(slot, environment);
        return;
      }
      speed = 15.0f;
      break;
    default:
      return;
    }
    const float step = perTick(speed, environment);
    moveForward(entity, step);
    entity.desiredDeltaY38 += step;
  }
} // namespace orphen::ported::entity
