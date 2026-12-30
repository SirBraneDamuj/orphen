#include "ported/entity/original_leaper.h"

#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/original_battle_enemy.h"
#include "ported/entity/original_dust_pool.h"
#include "ported/entity/original_enemy_attack.h"
#include "ported/entity/original_hit_test.h"
#include "ported/entity/original_plume_pool.h"
#include "ported/model/psc3_skeleton.h"
#include "ported/render/original_light_table.h"

#include <array>
#include <cmath>
#include <cstdint>

namespace orphen::ported::entity
{
  namespace
  {
    using namespace battle_enemy;
    using orphen::ported::psm2::Vec3;

    // Read out of SLUS_200.11. Rates are per tick.
    inline constexpr float kPi = 3.141592025756836f; // DAT_003533B0/B4
    inline constexpr float kDAT_003533b8_biteRange = 1.399999976158142f;
    inline constexpr float kDAT_003533bc = 0.029999999329447746f;
    inline constexpr float kDAT_003533c0_homeStep = 0.30000001192092896f;
    inline constexpr float kDAT_003533c4_gravity = 0.00044999999227002263f;
    inline constexpr float kTurnRate = 0.005454152822494507f; // one word per state
    inline constexpr float kDAT_003533d0_leapRise = 0.03500000014901161f;
    inline constexpr float kDAT_003533d8_leapRate = 0.0015625000232830644f;
    inline constexpr float kDAT_003533dc_reaim = 0.5235986709594727f;
    inline constexpr float kDAT_003533e4_arrived = 0.029999999329447746f;
    inline constexpr float kDAT_003533e8_passed = 1.570796012878418f;
    inline constexpr float kDAT_003533ec_walkRate = 0.0009374999790452421f;
    inline constexpr float kDAT_003533f4_shotRate = 0.0037499999161809683f;
    inline constexpr float kDAT_003533fc_guardArc = 0.785398006439209f;
    inline constexpr float kDAT_00353400_knockbackRate = 0.0015625000232830644f;
    inline constexpr float kDAT_00353410_burstGrowth = 0.0031250000465661287f;
    // Where the shot leaves the bone with role 1.
    inline constexpr Vec3 kDAT_00325a48_muzzle{-0.003999948501586914f, 0.0009999945759773254f,
                                               -0.3579999804496765f};

    inline constexpr std::uint16_t kGuardCue = 0x1A5;
    inline constexpr std::uint16_t kShotCue = 0x1A6;
    inline constexpr std::uint16_t kShotBreakCue = 0x1A7;
    inline constexpr std::uint16_t kBiteCue = 0x1A8;
    inline constexpr std::uint16_t kLeapCue = 0x1A9;
    inline constexpr std::uint16_t kLandCue = 0x1AA;
    inline constexpr std::uint16_t kFallCue = 0x1AB;
    inline constexpr std::uint16_t kHurtCue = 0x1AC;

    // 0x005739D0/D4/D8, the type's three attack records.
    EnemyAttackRecords &DAT_005739d0_leaperAttacks()
    {
      static EnemyAttackRecords records;
      return records;
    }

    struct Leaper
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;
      EntityPool &pool;

      Record own() const { return Record{environment, entity.battleActorRecord198}; }
      float ticks() const { return static_cast<float>(environment.frameTicks); }
      bool clipEnded() const { return (entity.flags06 & 1u) != 0; }
      bool marker() const { return (entity.flagsAa & 0x100u) != 0; }
      OriginalEntity *target() const
      {
        const std::int32_t at = entity.leaperTarget19c;
        return at < 0 || static_cast<std::size_t>(at) >= kEntitySlotCount
                   ? nullptr
                   : &pool.slot(static_cast<std::size_t>(at));
      }
      void release() const
      {
        if (const OriginalEntity *held = target())
        {
          FUN_002495a0_release(slot, *held, environment);
        }
      }
      // FUN_0023A320 toward +0x1A0: what is left to add this frame.
      float turnStep() const
      {
        return FUN_0023a320_approach_angle(entity.facingRadians5c, entity.leaperAim1a0,
                                           ticks() * kTurnRate);
      }
      void push(float angle, float rate) const
      {
        entity.desiredDeltaX30 += ticks() * rate * std::cos(angle);
        entity.desiredDeltaZ34 += ticks() * rate * std::sin(angle);
      }
    };

    void shake(const ActorEnvironment &environment)
    {
      if (environment.FUN_0022dcf0_shake_camera)
      {
        environment.FUN_0022dcf0_shake_camera(0.5f, 300);
      }
    }

    // FUN_002853E0: leap there, or walk when it is within 2.
    void FUN_002853e0_go_to(Leaper &l, float x, float z)
    {
      OriginalEntity &entity = l.entity;
      entity.leaperGoalX1b0 = x;
      entity.leaperGoalZ1b4 = z;
      const float dx = x - entity.positionX20;
      const float dz = z - entity.positionZ24;
      entity.leaperAim1a0 = std::atan2(dz, dx);
      if (std::sqrt(dx * dx + dz * dz) <= 2.0f)
      {
        FUN_00225bf0_set_state_and_animation(entity, 4, 0x10);
      }
      else
      {
        FUN_00225bf0_set_state_and_animation(entity, 3, 3);
      }
    }

    // FUN_00285490.
    void FUN_00285490_choose(Leaper &l, std::int16_t action)
    {
      OriginalEntity &entity = l.entity;
      const std::size_t targetSlot = FUN_0023a958_target(entity, l.environment);
      entity.leaperTarget19c = static_cast<std::int32_t>(targetSlot);
      const OriginalEntity &target = l.pool.slot(targetSlot);
      entity.leaperAim1a0 = FUN_0023a4b8_bearing(entity, target);
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEEu);

      if (target.staggerTimer12a == 0)
      {
        if (entity.leaperClosing1ba != 0)
        {
          FUN_002853e0_go_to(l, entity.leaperHomeX1a8, entity.leaperHomeZ1ac);
          l.own().setCurrent(6);
          entity.leaperClosing1ba = 0;
          return;
        }
      }
      else if (2 <= action && action <= 4)
      {
        if (entity.leaperClosing1ba != 0)
        {
          FUN_00225bf0_set_state_and_animation(entity, 7, 10);
          return;
        }
        if (entity.state60 == 4)
        {
          l.own().busy(false);
        }
        else if (FUN_00249520_claim(l.slot, target, l.environment) == 0)
        {
          const std::int32_t enemies = l.environment.FUN_0023eff8_enemy_count
                                           ? l.environment.FUN_0023eff8_enemy_count()
                                           : 0;
          if (enemies == 1)
          {
            // The near side of the target.
            const float back = entity.leaperAim1a0 + kPi;
            FUN_002853e0_go_to(l, target.positionX20 + std::cos(back) * kDAT_003533b8_biteRange,
                               target.positionZ24 + std::sin(back) * kDAT_003533b8_biteRange);
            entity.leaperClosing1ba = 1;
            l.own().setCurrent(2);
          }
          else
          {
            FUN_00225bf0_set_state_and_animation(entity, 5, 7);
            l.own().setCurrent(3);
          }
          l.own().busy(true);
          return;
        }
      }
      FUN_00225bf0_set_state_and_animation(entity, 2, 0x10);
      entity.fadeRamp62 =
          static_cast<std::uint16_t>((roll(l.environment) % 0x3Cu + 0xB4u) * 0x20u);
      l.own().setCurrent(6);
      l.own().busy(false);
    }

    // FUN_002852F0. True is the original's 1: skip the damage this frame.
    bool FUN_002852f0_action_check(Leaper &l)
    {
      OriginalEntity &entity = l.entity;
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        return true;
      }
      const Record record = l.own();
      if (!record.valid())
      {
        return false;
      }
      const View view = record.read();
      if ((view.flags38 & 1u) != 0 || view.pendingAction0e == 0)
      {
        return false;
      }
      if (2 <= view.pendingAction0e && view.pendingAction0e <= 4)
      {
        FUN_00285490_choose(l, view.pendingAction0e);
        record.setPending(0);
        return false;
      }
      if (view.pendingAction0e == 0x0A)
      {
        FUN_00225bf0_set_state_and_animation(entity, 2, 0x10);
        record.setCurrent(0x0A);
        record.setPending(0);
        record.busy(true);
        return true;
      }
      entity.state60 = 1;
      entity.animationA0 = 0x10;
      record.setCurrent(0x0B);
      record.setPending(0);
      return false;
    }

    // State 0, FUN_002856D8. Home is 0.3 toward the player, along whichever
    // axis is the longer.
    void FUN_002856d8_init(Leaper &l)
    {
      OriginalEntity &entity = l.entity;
      const OriginalEntity &player = l.pool.slot(0);
      entity.descriptorFlags02 = 0x40;
      entity.leaperWord1a4 = kDAT_003533bc;
      entity.facingRadians5c = FUN_0023a4b8_bearing(entity, player);
      entity.leaperAim1a0 = entity.facingRadians5c;
      entity.verticalAcceleration48 = kDAT_003533c4_gravity;
      applyStats(entity, l.environment);
      FUN_00216078_fill_attack_records(entity.typeId00, DAT_005739d0_leaperAttacks(),
                                       l.environment);
      if (l.environment.FUN_0023f8b8_bind_battle_actor)
      {
        entity.battleActorRecord198 = l.environment.FUN_0023f8b8_bind_battle_actor(l.slot);
      }
      float dx = player.positionX20 - entity.positionX20;
      float dz = player.positionZ24 - entity.positionZ24;
      (std::fabs(dz) < std::fabs(dx) ? dz : dx) = 0.0f;
      const float toward = std::atan2(dz, dx);
      entity.leaperHomeX1a8 = entity.positionX20 + kDAT_003533c0_homeStep * std::cos(toward);
      entity.leaperHomeZ1ac = entity.positionZ24 + kDAT_003533c0_homeStep * std::sin(toward);
      FUN_00225bf0_set_state_and_animation(entity, 1, 0x10);
    }

    // State 2, 0x00285830: watch the target, and guard against a sword or a
    // kind-12 release. The record's +0x25 is the chance of *not* guarding:
    // 0x002858B8 is `slt s0, chance, roll`, the other way round from type 0x8B.
    void LAB_00285830_hold(Leaper &l)
    {
      OriginalEntity &entity = l.entity;
      const ActorEnvironment &environment = l.environment;
      entity.facingRadians5c += l.turnStep();
      const std::uint32_t threat =
          environment.FUN_0023ece8_threat ? environment.FUN_0023ece8_threat(l.slot) : 0u;
      if (threat - 1u < 2u)
      {
        const std::int32_t chance = environment.FUN_0023ecb8_guard_chance
                                        ? environment.FUN_0023ecb8_guard_chance(entity.byte95)
                                        : 0;
        if (static_cast<std::int16_t>(chance * 10) <
            static_cast<std::int32_t>(roll(environment) % 1000u))
        {
          if (const OriginalEntity *target = l.target())
          {
            entity.leaperAim1a0 = FUN_0023a4b8_bearing(entity, *target);
          }
          const std::int32_t ticks = environment.FUN_0023ec80_guard_ticks
                                         ? environment.FUN_0023ec80_guard_ticks(entity.byte95)
                                         : 0;
          entity.leaperGuardTicks1b8 = static_cast<std::int16_t>(ticks << 5);
          FUN_00225bf0_set_state_and_animation(entity, 8, 0x0C);
          return;
        }
      }
      entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
      if (entity.fadeRamp62 == 0)
      {
        l.own().busy(false);
      }
    }

    // State 3, 0x00285948: the leap.
    void LAB_00285948_leap(Leaper &l)
    {
      OriginalEntity &entity = l.entity;
      const ActorEnvironment &environment = l.environment;
      const float step = l.turnStep();
      if (step != 0.0f)
      {
        entity.facingRadians5c += step;
        return;
      }
      switch (entity.animationA0)
      {
      case 3:
        if (l.clipEnded())
        {
          FUN_00225bc8_set_animation(entity, 4);
          entity.verticalVelocity44 = kDAT_003533d0_leapRise;
          sound(environment, kLeapCue, entity);
        }
        return;
      case 4:
        if ((entity.collisionFlags0c & 1u) == 0)
        {
          l.push(entity.facingRadians5c, kDAT_003533d8_leapRate);
          return;
        }
        FUN_00225bc8_set_animation(entity, 6);
        if (environment.DAT_00355a9c_dust != nullptr)
        {
          environment.DAT_00355a9c_dust->FUN_00219af0_spawn_impact(
              entity.positionX20, entity.positionZ24, entity.positionY28, 0.6000000238418579f,
              0.5f, 0.25f, entity.radius54, 0x28, 5, 0x0F, 0, false, environment.random);
        }
        shake(environment);
        sound(environment, kLandCue, entity);
        // FUN_00257AE0, the pad rumble: not ported.
        return;
      case 6:
        if (l.clipEnded())
        {
          FUN_00225bf0_set_state_and_animation(entity, 4, 2);
        }
        return;
      default:
        return;
      }
    }

    // State 4, FUN_00285B08: the walk over the last stretch.
    void FUN_00285b08_walk(Leaper &l)
    {
      OriginalEntity &entity = l.entity;
      const float dx = entity.leaperGoalX1b0 - entity.positionX20;
      const float dz = entity.leaperGoalZ1b4 - entity.positionZ24;
      const float bearing = std::atan2(dz, dx);
      using orphen::ported::model::FUN_002166e8_angle_delta;
      if (std::fabs(FUN_002166e8_angle_delta(bearing, entity.leaperAim1a0)) < kDAT_003533dc_reaim)
      {
        entity.leaperAim1a0 = bearing;
      }
      const float step = l.turnStep();
      if (step != 0.0f)
      {
        entity.facingRadians5c += step;
        return;
      }
      if (std::sqrt(dx * dx + dz * dz) < kDAT_003533e4_arrived ||
          kDAT_003533e8_passed < std::fabs(FUN_002166e8_angle_delta(entity.facingRadians5c, bearing)))
      {
        FUN_00285490_choose(l, l.own().read().currentAction0f);
        return;
      }
      if (entity.animationA0 != 2)
      {
        FUN_00225bc8_set_animation(entity, 2);
        return;
      }
      if (l.marker())
      {
        l.push(entity.facingRadians5c, kDAT_003533ec_walkRate);
      }
    }

    // State 5, 0x00285CB0: the wind-up.
    void LAB_00285cb0_wind_up(Leaper &l)
    {
      l.entity.facingRadians5c += l.turnStep();
      if (l.clipEnded())
      {
        FUN_00225bf0_set_state_and_animation(l.entity, 6, 9);
      }
    }

    // State 6, FUN_00285D20: the shot, on the clip's own marker.
    void FUN_00285d20_shoot(Leaper &l)
    {
      OriginalEntity &entity = l.entity;
      const ActorEnvironment &environment = l.environment;
      if (l.clipEnded())
      {
        l.release();
        l.own().busy(false);
        FUN_00285490_choose(l, 6);
        return;
      }
      if (!l.marker() || (entity.flags06 & 8u) == 0)
      {
        return;
      }
      const std::size_t made = allocate(0x1B9, environment);
      if (made >= kEntitySlotCount)
      {
        return;
      }
      const auto bone = [&](std::uint8_t role, const Vec3 &offset) {
        if (!environment.FUN_0020dc88_bone_point || !environment.FUN_0020dd78_bone_for_role)
        {
          return Vec3{entity.positionX20, entity.positionZ24, entity.positionY28};
        }
        return environment.FUN_0020dc88_bone_point(
            l.slot, environment.FUN_0020dd78_bone_for_role(l.slot, role), offset);
      };
      const Vec3 muzzle = bone(1, kDAT_00325a48_muzzle);
      const Vec3 behind = bone(2, {});
      OriginalEntity &shot = environment.entityPool->slot(made);
      shot.positionX20 = muzzle.x;
      shot.positionZ24 = muzzle.y;
      shot.positionY28 = muzzle.z;
      shot.animationA0 = 1;
      shot.facingRadians5c = entity.facingRadians5c;
      shot.attackPower12c = entity.attackPower12c;
      shot.leaperShotSpeed19c = kDAT_003533f4_shotRate;
      // Up or down along the line through its two bones, over the distance to
      // the target.
      const OriginalEntity *target = l.target();
      shot.leaperShotPitch1a0 =
          std::atan2(shot.positionY28 - behind.z,
                     target != nullptr ? FUN_0023a4e8_distance(shot, *target) : 0.0f);
      sound(environment, kShotCue, shot);
    }

    // State 7, FUN_00285E48: the bite, then home.
    void FUN_00285e48_bite(Leaper &l)
    {
      OriginalEntity &entity = l.entity;
      if (l.clipEnded())
      {
        FUN_00215e48_clear_hit_set(entity);
        entity.leaperClosing1ba = 0;
        l.release();
        FUN_002853e0_go_to(l, entity.leaperHomeX1a8, entity.leaperHomeZ1ac);
        l.own().setCurrent(6);
        return;
      }
      if (l.environment.hitTest != nullptr)
      {
        FUN_002148a8_swept_hit_test(entity, l.slot, DAT_005739d0_leaperAttacks().record[0],
                                    *l.environment.hitTest);
      }
      if (l.marker() && (entity.flags06 & 4u) != 0)
      {
        sound(l.environment, kBiteCue, entity);
      }
    }

    // State 8, FUN_00285EF0: the guard (0x0C), and a blow landing on it (0x0E).
    void FUN_00285ef0_guard(Leaper &l)
    {
      OriginalEntity &entity = l.entity;
      if (entity.animationA0 == 0x0C)
      {
        entity.facingRadians5c += l.turnStep();
        if (entity.leaperGuardTicks1b8 < 1)
        {
          FUN_00285490_choose(l, 6);
          return;
        }
        entity.guardArc124 = kDAT_003533fc_guardArc;
      }
      else if (l.clipEnded())
      {
        FUN_00285490_choose(l, 6);
      }
    }

    // State 9, FUN_00285F98: knocked back.
    void FUN_00285f98_hurt(Leaper &l)
    {
      OriginalEntity &entity = l.entity;
      if (!l.clipEnded())
      {
        if (l.marker())
        {
          l.push(entity.hitDirectionC4, kDAT_00353400_knockbackRate);
        }
        return;
      }
      FUN_002853e0_go_to(l, entity.leaperHomeX1a8, entity.leaperHomeZ1ac);
      FUN_00285490_choose(l, 6);
    }

    // State 10, FUN_00286058.
    void FUN_00286058_die(Leaper &l)
    {
      OriginalEntity &entity = l.entity;
      const ActorEnvironment &environment = l.environment;
      if (l.clipEnded())
      {
        FUN_00265ec0_destroy_entity(l.slot, environment);
        return;
      }
      if ((entity.flags06 & 8u) == 0 || !l.marker())
      {
        return;
      }
      if (environment.DAT_00355a9c_dust != nullptr)
      {
        environment.DAT_00355a9c_dust->FUN_00219af0_spawn_impact(
            entity.positionX20, entity.positionZ24, entity.positionY28, 0.4000000059604645f,
            entity.radius54, 0.0f, entity.radius54, 0x14, 1, 5, 0, false, environment.random);
      }
      if (environment.DAT_00355b6c_plumes != nullptr)
      {
        PlumeEmitterSpawn plume{};
        plume.riseSpeed = 0.019999999552965164f;
        plume.size = 1.0f;
        plume.x = entity.positionX20;
        plume.y = entity.positionZ24;
        plume.z = entity.positionY28 - 0.30000001192092896f;
        plume.burstCount = 10;
        plume.lifeUnits = 0x78;
        plume.cycles = 1;
        plume.colour = 0x808080;
        environment.DAT_00355b6c_plumes->FUN_0021f6e8_open_emitter(plume);
      }
      sound(environment, kFallCue, entity);
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x800u);
      shake(environment);
      // FUN_00286538 twice, the pad rumble: not ported.
    }

    // FUN_002850B8:52-76.
    void spawn_ice_burst(Leaper &l)
    {
      const std::size_t made = allocate(0x1B8, l.environment);
      if (made >= kEntitySlotCount)
      {
        return;
      }
      const OriginalEntity &entity = l.entity;
      OriginalEntity &burst = l.environment.entityPool->slot(made);
      burst.positionX20 = entity.positionX20;
      burst.positionZ24 = entity.positionZ24;
      burst.positionY28 = entity.positionY28;
      burst.groundHeight4c = entity.positionY28;
      burst.descriptorFlags02 = 0x40;
      burst.fadeRamp62 = 0xFE0;
      burst.iceBurstReach198 = 0.0f;
      burst.facingRadians5c = entity.facingRadians5c;
      burst.attackPower12c = entity.attackPower12c;
      auto *lights = l.environment.DAT_00343888_lights;
      burst.lightSlot195 = static_cast<std::int8_t>(
          lights != nullptr ? lights->FUN_00266008_allocateFromThree() : -1);
      if (burst.lightSlot195 >= 0)
      {
        auto &light = lights->slot(static_cast<std::uint32_t>(burst.lightSlot195));
        light.x = burst.positionX20;
        light.y = burst.positionZ24;
        light.z = burst.positionY28;
        light.red = 0;
        light.green = 0;
        light.blue = 0;
        light.alpha = 0x80;
        light.radius = 2.0f;
      }
    }

    // `(value + 0x1F if negative) >> 5`, which is a division by 32.
    std::uint8_t level(std::int16_t value) { return static_cast<std::uint8_t>(value / 32); }
  } // namespace

  void FUN_002850b8_leaper_85(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment,
                              ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr)
    {
      return;
    }
    const std::uint16_t entryState = entity.state60;
    if (FUN_0023a068_freeze_gate(entity, environment.frameTicks))
    {
      return;
    }
    Leaper l{entity, slot, environment, *environment.entityPool};
    entity.guardArc124 = 0.0f;
    if (!FUN_002852f0_action_check(l))
    {
      const auto damage = static_cast<std::int16_t>(entity.pendingDamageBe);
      if (damage < 0)
      {
        FUN_00225bf0_set_state_and_animation(entity, 8, 0x0E);
        entity.pendingDamageBe = 0;
        sound(environment, kGuardCue, entity);
      }
      else if (damage > 0)
      {
        entity.staggerTimer12a = static_cast<std::uint16_t>(entity.staggerTimer12a - damage);
        entity.facingRadians5c =
            orphen::ported::model::FUN_00216690_wrap_angle(entity.hitDirectionC4 + kPi);
        if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
        {
          FUN_00225bf0_set_state_and_animation(entity, 10, 0x0F);
        }
        else
        {
          sound(environment, kHurtCue, entity);
          FUN_00225bf0_set_state_and_animation(entity, 9, 0x0B);
        }
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
        l.own().busy(true);
        entity.pendingDamageBe = 0;
        l.release();
        entity.leaperClosing1ba = 0;
        if ((entity.hitFlagsC2 & 0x10u) != 0)
        {
          spawn_ice_burst(l);
        }
      }
      if (entity.leaperGuardTicks1b8 > 0)
      {
        entity.leaperGuardTicks1b8 =
            static_cast<std::int16_t>(entity.leaperGuardTicks1b8 - environment.frameTicks);
        if (entity.leaperGuardTicks1b8 < 0)
        {
          entity.leaperGuardTicks1b8 = 0;
        }
      }
    }

    const std::uint16_t state = entity.state60;
    trace.recordStateDispatch(entity.typeId00, state,
                              environment.dispatchTable->stateHandler(
                                  kPTR_FUN_00325a68_leaper85States, kLeaper85StateCount, state),
                              state < kLeaper85StateCount);
    switch (state)
    {
    case 0: FUN_002856d8_init(l); break;
    case 1: break; // 0x00285828, a bare return
    case 2: LAB_00285830_hold(l); break;
    case 3: LAB_00285948_leap(l); break;
    case 4: FUN_00285b08_walk(l); break;
    case 5: LAB_00285cb0_wind_up(l); break;
    case 6: FUN_00285d20_shoot(l); break;
    case 7: FUN_00285e48_bite(l); break;
    case 8: FUN_00285ef0_guard(l); break;
    case 9: FUN_00285f98_hurt(l); break;
    case 10: FUN_00286058_die(l); return;
    default: break;
    }
    if (entity.state60 == 8 && entryState != 8)
    {
      FUN_002f1420_spawn_guard_marker(entity, slot, environment, 0.5f, 1.5f, 0.0f, 8);
    }
  }

  void FUN_00286158_ice_burst(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment)
  {
    FUN_0023a068_freeze_gate(entity, environment.frameTicks);
    const auto ticks = static_cast<std::int32_t>(environment.frameTicks);
    if (entity.lightSlot195 >= 0 && environment.DAT_00343888_lights != nullptr)
    {
      environment.DAT_00343888_lights->slot(static_cast<std::uint32_t>(entity.lightSlot195)).red =
          level(entity.iceBurstLight1a4);
    }
    if (entity.animationA0 == 1)
    {
      const auto left = static_cast<std::int16_t>(entity.fadeRamp62 - ticks * 2);
      entity.fadeRamp62 = static_cast<std::uint16_t>(left);
      if (left < 0x81)
      {
        FUN_00265ec0_destroy_entity(slot, environment);
        return;
      }
      entity.fadeLevel134 = level(left);
      entity.iceBurstLight1a4 = static_cast<std::int16_t>(entity.iceBurstLight1a4 - ticks * 4);
      if (entity.iceBurstLight1a4 < 0)
      {
        entity.iceBurstLight1a4 = 0;
      }
      return;
    }
    const float reach = entity.iceBurstReach198;
    if (environment.hitTest != nullptr)
    {
      const std::array<float, 6> box{entity.positionX20 - reach, entity.positionX20 + reach,
                                     entity.positionZ24 - reach, entity.positionZ24 + reach,
                                     entity.positionY28,         entity.positionY28 + 4.0f};
      FUN_00215ac8_box_hit_test(entity, slot, box, DAT_005739d0_leaperAttacks().record[2],
                                *environment.hitTest);
    }
    if (entity.iceBurstReach198 < 2.0f)
    {
      entity.iceBurstReach198 += static_cast<float>(ticks) * kDAT_00353410_burstGrowth;
    }
    if ((entity.flags06 & 1u) != 0)
    {
      FUN_00225bc8_set_animation(entity, 1);
    }
    entity.iceBurstLight1a4 = static_cast<std::int16_t>(entity.iceBurstLight1a4 + ticks);
    if (entity.iceBurstLight1a4 > 0x1FE0)
    {
      entity.iceBurstLight1a4 = 0x1FE0;
    }
  }

  void FUN_00286350_leaper_shot(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment)
  {
    FUN_0023a068_freeze_gate(entity, environment.frameTicks);
    const auto ticks = static_cast<std::int32_t>(environment.frameTicks);
    std::int16_t left = 0;
    if (entity.state60 == 0)
    {
      if (entity.animationA0 == 1)
      {
        const bool hit = environment.hitTest != nullptr &&
                         FUN_002148a8_swept_hit_test(entity, slot,
                                                     DAT_005739d0_leaperAttacks().record[1],
                                                     *environment.hitTest) != 0;
        if (hit || entity.pendingDamageBe != 0 || (entity.collisionFlags0c & 6u) != 0)
        {
          FUN_00225bc8_set_animation(entity, 2);
          entity.fadeRamp62 = 0xFE0;
          sound(environment, kShotBreakCue, entity);
        }
        // Set, not added: the shot is the only thing moving itself.
        const float step = entity.leaperShotSpeed19c * static_cast<float>(ticks);
        const float along = step * std::cos(entity.leaperShotPitch1a0);
        entity.desiredDeltaX30 = along * std::cos(entity.facingRadians5c);
        entity.desiredDeltaZ34 = along * std::sin(entity.facingRadians5c);
        entity.desiredDeltaY38 = step * std::sin(entity.leaperShotPitch1a0);
        entity.fadeRamp62 = static_cast<std::uint16_t>(entity.fadeRamp62 + 1u);
        if ((entity.fadeRamp62 & 1u) != 0)
        {
          return;
        }
        // Every second frame, one more of itself to fade where it was.
        const std::size_t made = allocate(entity.typeId00, environment);
        if (made >= kEntitySlotCount)
        {
          return;
        }
        OriginalEntity &trail = environment.entityPool->slot(made);
        trail.positionX20 = entity.positionX20;
        trail.positionZ24 = entity.positionZ24;
        trail.positionY28 = entity.positionY28;
        trail.groundHeight4c = entity.positionY28;
        trail.fadeRamp62 = 0xFE0;
        trail.animationA0 = 1;
        trail.state60 = 1;
        return;
      }
      if (entity.animationA0 != 2)
      {
        return;
      }
      left = static_cast<std::int16_t>(entity.fadeRamp62 - ticks);
    }
    else
    {
      left = static_cast<std::int16_t>(entity.fadeRamp62 - ticks * 0x10);
    }
    entity.fadeRamp62 = static_cast<std::uint16_t>(left);
    if (left < 0x81)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }
    entity.fadeLevel134 = level(left);
  }
} // namespace orphen::ported::entity
