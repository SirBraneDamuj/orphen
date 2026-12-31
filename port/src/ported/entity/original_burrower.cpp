#include "ported/entity/original_burrower.h"

#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/original_charger.h"
#include "ported/entity/original_enemy_attack.h"

#include <array>
#include <cmath>

namespace orphen::ported::entity
{
  namespace
  {
    using namespace battle_enemy;
    using Vec3 = orphen::ported::psm2::Vec3;

    // 0x003534D4..0x00353524 and 0x00354A7C..0x00354A88. Every state turns at the
    // same ten degrees a frame.
    inline constexpr float kTau = 6.283184051513672f;
    inline constexpr float kPi = 3.141592025756836f;
    inline constexpr float kHalfPi = 1.570796012878418f;
    inline constexpr float kTurnRate = 0.17453289031982422f;
    inline constexpr float kDAT_003534ec_weaveRate = 0.08726644515991211f;
    inline constexpr float kDAT_003534f0_headClear = 0.10000000149011612f;
    inline constexpr float kDAT_003534f4_leechReach = 0.699999988079071f;
    inline constexpr float kFGpffff9594_bumpTurn = 0.17453289031982422f;
    inline constexpr float kDAT_00353510_digDrift = 0.0010000000474974513f;
    inline constexpr float kDAT_00353524_puffSpacing = 2.0943946838378906f;
    inline constexpr float kDAT_00354a7c_spitTurn = 0.0027270764112472534f;
    inline constexpr Vec3 kDAT_00354a80_spitOffset{0.0f, -0.15000000596046448f, -0.10000000149011612f};
    inline constexpr float kDAT_00354a88_spitAim = 0.699999988079071f;

    inline constexpr std::size_t kMouthBone = 0x13;
    inline constexpr std::int32_t kSpitTypeId = 0x111;

    inline constexpr std::uint16_t kSwimCue = 0x1CC;
    inline constexpr std::uint16_t kComeUpCue = 0x1CD;
    inline constexpr std::uint16_t kDigCue = 0x1CE;
    inline constexpr std::uint16_t kLeechCue = 0x1CF;
    inline constexpr std::uint16_t kSpitCue = 0x1D0;
    inline constexpr std::uint16_t kHurtCue = 0x1D1;
    inline constexpr std::uint16_t kDeathCue = 0x1D2;

    // 0x0058B130/34/38, the type's three attack records.
    EnemyAttackRecords &DAT_0058b130_burrowerAttacks()
    {
      static EnemyAttackRecords records;
      return records;
    }

    struct Burrower
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;
      EntityPool &pool;

      Record own() const { return Record{environment, entity.battleActorRecord198}; }
      OriginalEntity &target() const
      {
        const std::int32_t index = entity.burrowerTarget19c;
        return pool.slot(index < 0 ? 0u : static_cast<std::size_t>(index));
      }
      // FUN_002495A0(this, +0x19C), which refuses a null one.
      void release() const
      {
        if (entity.burrowerTarget19c >= 0)
        {
          FUN_002495a0_release(slot, target(), environment);
        }
      }
      void aimAtTarget() const
      {
        entity.burrowerTarget19c = static_cast<std::int32_t>(FUN_0023a958_target(entity, environment));
        entity.burrowerAim1a0 = FUN_0023a4b8_bearing(entity, target());
      }
      // FUN_0023A320 toward +0x1A0, added to the facing. The step, 0 once there.
      float turn() const
      {
        const float step = FUN_0023a320_approach_angle(
            entity.facingRadians5c, entity.burrowerAim1a0,
            static_cast<float>(environment.frameTicks) * kTurnRate * 0.03125f);
        entity.facingRadians5c += step;
        return step;
      }
      float speed() const { return entity.burrowerSpeed1a4 + own().reach(); }
      // FUN_0023A6D0: how long the way to (x, z) takes at speed().
      std::int16_t travelTicks(float speedAndReach, float x, float z) const
      {
        const auto whole = static_cast<std::int32_t>(FUN_0023a6a0_distance_to(entity, x, z) /
                                                     (speedAndReach / 1000.0f));
        return static_cast<std::int16_t>((whole << 21) >> 16);
      }
      void hold(std::int16_t ticks) const
      {
        entity.burrowerTotal1d0 = ticks;
        entity.fadeRamp62 = static_cast<std::uint16_t>(ticks);
      }
      std::int16_t countHold() const
      {
        entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
        return static_cast<std::int16_t>(entity.fadeRamp62);
      }
      float progress() const
      {
        const auto left = static_cast<std::int32_t>(static_cast<std::int16_t>(entity.fadeRamp62));
        return static_cast<float>(entity.burrowerTotal1d0 - left) /
               static_cast<float>(entity.burrowerTotal1d0);
      }
      void followArc(float t) const
      {
        entity.desiredDeltaX30 += FUN_0023a990_bezier(t, entity.burrowerArcX1ac) - entity.positionX20;
        entity.desiredDeltaZ34 += FUN_0023a990_bezier(t, entity.burrowerArcZ1b8) - entity.positionZ24;
        entity.desiredDeltaY38 += FUN_0023a990_bezier(t, entity.burrowerArcY1c4) - entity.positionY28;
      }
      // The same, swinging half a unit to either side.
      void weaveArc(float t) const
      {
        const float side = entity.facingRadians5c + kHalfPi;
        const float swing = 0.5f * std::sin(entity.burrowerWeave1a8);
        followArc(t);
        entity.desiredDeltaX30 += std::cos(side) * swing;
        entity.desiredDeltaZ34 += std::sin(side) * swing;
        entity.burrowerWeave1a8 +=
            static_cast<float>(environment.frameTicks) * kDAT_003534ec_weaveRate * 0.03125f;
      }
      // The record's spawn point: where it lives.
      Vec3 home() const
      {
        const View view = own().read();
        return {static_cast<float>(view.spawnX14) / 10.0f, static_cast<float>(view.spawnZ16) / 10.0f,
                static_cast<float>(view.spawnY18) / 10.0f};
      }
      void standAtHome() const
      {
        own().busy(false);
        const Vec3 at = home();
        entity.positionX20 = at.x;
        entity.positionZ24 = at.y;
        entity.positionY28 = at.z;
        release();
      }
      void comeUp() const
      {
        FUN_00225bc8_set_animation(entity, 10);
        entity.fadeLevel134 = 4;
        entity.burrowerFade1d4 = 1;
        entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFFFEu);
      }
      void raise04(std::uint16_t bits) const
      {
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | bits);
      }
      void clear04(std::uint16_t bits) const
      {
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & ~bits);
      }
      float FUN_00227798_ground() const
      {
        return environment.FUN_00227798_probe
                   ? environment
                         .FUN_00227798_probe(entity.positionX20, entity.positionZ24, entity.positionY28)
                         .height
                   : entity.positionY28;
      }
      Vec3 mouth(const Vec3 &offset) const
      {
        return environment.FUN_0020dc88_bone_point
                   ? environment.FUN_0020dc88_bone_point(slot, kMouthBone, offset)
                   : Vec3{entity.positionX20, entity.positionZ24, entity.positionY28};
      }
    };

    // FUN_0028A700.
    void FUN_0028a700_swim_dust(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      entity.burrowerDust1d2 = countdown(entity.burrowerDust1d2, b.environment);
      if (entity.burrowerDust1d2 != 0)
      {
        return;
      }
      entity.burrowerDust1d2 = 0x40;
      const float ground = b.FUN_00227798_ground();
      const Vec3 at = b.mouth({});
      FUN_002e9ab8_spawn_dust(1.0f, entity.facingRadians5c + kPi, entity, at.x, at.y, ground, 0,
                              b.environment);
    }

    // FUN_0028A7B0.
    void FUN_0028a7b0_dig_dust(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      entity.burrowerDust1d2 = countdown(entity.burrowerDust1d2, b.environment);
      if (entity.burrowerDust1d2 != 0)
      {
        return;
      }
      entity.burrowerDust1d2 = 0x60;
      const float ground = b.FUN_00227798_ground();
      float heading = (static_cast<float>((roll(b.environment) % 0x24u) * 10u) * kTau) / 360.0f;
      for (int puff = 0; puff < 3; ++puff)
      {
        const float y = ground + static_cast<float>((roll(b.environment) % 3u) * 10u) / 100.0f;
        FUN_002e9ab8_spawn_dust(1.0f, heading, entity, entity.positionX20, entity.positionZ24, y, 1,
                                b.environment);
        heading += kDAT_00353524_puffSpacing;
      }
    }

    // FUN_002EC4E0(this, target, record 1).
    void FUN_002ec4e0_spit(const Burrower &b)
    {
      const std::size_t made = allocate(kSpitTypeId, b.environment);
      if (made >= kEntitySlotCount)
      {
        return;
      }
      const OriginalEntity &entity = b.entity;
      const OriginalEntity &target = b.target();
      OriginalEntity &spit = b.pool.slot(made);
      spit.groundHeight4c = entity.groundHeight4c;
      spit.previousGroundHeight50 = entity.previousGroundHeight50;
      spit.facingRadians5c = entity.facingRadians5c;
      spit.scale14c = 1.0f;
      spit.scaleZ150 = 1.0f;
      const Vec3 at = b.mouth(kDAT_00354a80_spitOffset);
      spit.animationA0 = 0;
      spit.positionX20 = at.x;
      spit.positionZ24 = at.y;
      spit.positionY28 = at.z;
      spit.attackPower12c = entity.attackPower12c;
      spit.fadeRamp62 = 0x1900;
      spit.shotSpeed1a0 = 70.0f;
      const float dx = target.positionX20 - spit.positionX20;
      const float dz = target.positionZ24 - spit.positionZ24;
      spit.spitHeading1a4 = std::atan2(dz, dx);
      spit.spitPitch19c =
          std::atan2((target.positionY28 + target.height58 * kDAT_00354a88_spitAim) - spit.positionY28,
                     std::sqrt(dx * dx + dz * dz));
      spit.hitParameters198 = DAT_0058b130_burrowerAttacks().record[1].packed();
      spit.spitTrail1a8 = 0;
    }

    // FUN_002EC6A0: a still copy that shrinks away over fifteen frames.
    void FUN_002ec6a0_spit_trail(const OriginalEntity &spit, const ActorEnvironment &environment)
    {
      const std::size_t made = allocate(kSpitTypeId, environment);
      if (made >= kEntitySlotCount)
      {
        return;
      }
      OriginalEntity &trail = environment.entityPool->slot(made);
      trail.groundHeight4c = spit.groundHeight4c;
      trail.previousGroundHeight50 = spit.previousGroundHeight50;
      trail.halfword04 = static_cast<std::uint16_t>(trail.halfword04 | 0x11u);
      trail.scale14c = 1.0f;
      trail.facingRadians5c = spit.facingRadians5c;
      trail.scaleZ150 = 1.0f;
      trail.animationA0 = 0;
      trail.fadeRamp62 = 0x1E0;
      trail.positionX20 = spit.positionX20;
      trail.positionZ24 = spit.positionZ24;
      trail.positionY28 = spit.positionY28;
      trail.fadeLevel134 = 0x7F;
      trail.spitTrail1a8 = 1;
      trail.shotSpeed1a0 = 10.0f;
      trail.spitTimer1aa = 0x1E0;
    }

    // FUN_0028A5D8: a hop back to where it lives.
    void FUN_0028a5d8_go_home(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      b.own().setCurrent(8);
      entity.burrowerSpeed1a4 = 40.0f;
      const Vec3 at = b.home();
      entity.burrowerAim1a0 = std::atan2(at.y - entity.positionZ24, at.x - entity.positionX20);
      entity.burrowerArcX1ac = {entity.positionX20, at.x, at.x};
      entity.burrowerArcZ1b8 = {entity.positionZ24, at.y, at.y};
      entity.burrowerArcY1c4 = {entity.positionY28, entity.positionY28, at.z};
      b.hold(b.travelTicks(b.speed(), at.x, at.y));
      FUN_00225bf0_set_state_and_animation(entity, 5, 0);
    }

    // FUN_00288FA8, and FUN_00288FA0 with action 6.
    void FUN_00288fa8_action(const Burrower &b, std::int16_t action)
    {
      OriginalEntity &entity = b.entity;
      const ActorEnvironment &environment = b.environment;
      const auto rollHold = [&]()
      { entity.fadeRamp62 = static_cast<std::uint16_t>((roll(environment) % 100u + 100u) * 0x20u); };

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
        b.aimAtTarget();
        entity.burrowerSpeed1a4 = 60.0f;
        FUN_00225bf0_set_state_and_animation(entity, 2, 9);
        break;
      case 3:
        b.aimAtTarget();
        entity.burrowerSpeed1a4 = 80.0f;
        FUN_00225bf0_set_state_and_animation(entity, 3, 0);
        break;
      case 6:
        b.aimAtTarget();
        rollHold();
        FUN_00225bf0_set_state_and_animation(entity, 1, (roll(environment) & 1u) == 0 ? 1 : 0);
        break;
      case 7:
        entity.burrowerSpeed1a4 = 30.0f;
        if (entity.velocityX3c == 0.0f && entity.velocityZ40 == 0.0f)
        {
          const bool left = (roll(environment) & 1u) == 0;
          // FUN_0023A480: the bearing to pool slot 0.
          const float bearing = FUN_0023a4b8_bearing(entity, b.pool.slot(0));
          const float aside = (static_cast<float>(roll(environment) % 0x2Du) * kTau) / 360.0f;
          entity.burrowerAim1a0 = left ? bearing - aside : bearing + aside;
          rollHold();
        }
        else
        {
          entity.burrowerAim1a0 = std::atan2(entity.velocityZ40 - entity.positionZ24,
                                             entity.velocityX3c - entity.positionX20);
        }
        FUN_00225bf0_set_state_and_animation(entity, 4, 0);
        break;
      case 8:
        FUN_0028a5d8_go_home(b);
        return;
      default:
        return;
      }
      b.own().setCurrent(static_cast<std::uint8_t>(action));
    }

    // FUN_00288E80. True to skip the freeze and the damage.
    bool FUN_00288e80_action_check(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        return true;
      }
      const Record own = b.own();
      if (!own.valid())
      {
        return false;
      }
      const View view = own.read();
      if (view.pendingAction0e == 0)
      {
        if ((view.flags38 & 1u) == 0)
        {
          FUN_00288fa8_action(b, 6);
        }
        return false;
      }
      if (entity.state60 == 8)
      {
        return false;
      }
      own.busy(true);
      switch (view.pendingAction0e)
      {
      case 10:
        FUN_00225bf0_set_state_and_animation(entity, 1, 0);
        own.setCurrent(10);
        return true;
      case 11:
        own.setCurrent(11);
        return false;
      case 1:
      case 2:
      case 3:
      case 5:
      case 6:
      case 7:
      case 8:
        FUN_00288fa8_action(b, view.pendingAction0e);
        break;
      default: // FUN_002681C0's debug print of the unknown order
        break;
      }
      own.setPending(0);
      return false;
    }

    // State 0.
    void FUN_002892d8_init(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      const ActorEnvironment &environment = b.environment;
      entity.scale14c = 1.0f;
      entity.scaleZ150 = 1.0f;
      applyStats(entity, environment);
      entity.burrowerAim1a0 = entity.facingRadians5c;
      entity.battleFlags96 = static_cast<std::uint8_t>(entity.battleFlags96 | 1u);
      FUN_00225bf0_set_state_and_animation(entity, 1, 0);
      entity.fadeLevel134 = 0x7F;
      entity.burrowerFade1d4 = -1;
      FUN_00216078_fill_attack_records(static_cast<std::int16_t>(entity.typeId00),
                                       DAT_0058b130_burrowerAttacks(), environment);
      if (environment.FUN_0023f8b8_bind_battle_actor)
      {
        entity.battleActorRecord198 = environment.FUN_0023f8b8_bind_battle_actor(b.slot);
      }
    }

    // State 1.
    void FUN_002893f8_wait(const Burrower &b)
    {
      b.own().busy(true);
      if (b.turn() == 0.0f && b.countHold() == 0)
      {
        b.own().busy(false);
      }
    }

    // State 2.
    void FUN_002894a0_leech(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      b.own().busy(true);
      if (b.turn() != 0.0f)
      {
        return;
      }
      OriginalEntity &target = b.target();
      switch (entity.animationA0)
      {
      case 9:
        if ((entity.flags06 & 1u) == 0)
        {
          break;
        }
        b.hold(b.travelTicks(b.speed(), target.positionX20, target.positionZ24));
        entity.burrowerArcX1ac = {entity.positionX20, entity.positionX20,
                                  target.positionX20 + 2.0f * std::cos(target.facingRadians5c)};
        entity.burrowerArcZ1b8 = {entity.positionZ24, entity.positionZ24,
                                  target.positionZ24 + 2.0f * std::sin(target.facingRadians5c)};
        entity.burrowerArcY1c4 = {entity.positionY28, target.positionY28, target.positionY28};
        FUN_00225bc8_set_animation(entity, 1);
        entity.burrowerWeave1a8 = 0.0f;
        entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 1u);
        return;
      case 1:
      {
        const float distance = FUN_0023a4e8_distance(entity, target);
        const std::int16_t left = b.countHold();
        if (!(left == 0 && (entity.flags06 & 1u) != 0) && entity.radius54 < distance)
        {
          b.weaveArc(b.progress());
          return;
        }
        entity.burrowerAim1a0 = target.facingRadians5c + kPi;
        entity.facingRadians5c = entity.burrowerAim1a0;
        b.comeUp();
        return;
      }
      case 10:
      {
        if ((entity.flags06 & 1u) == 0)
        {
          break;
        }
        const float top = target.positionY28 + target.height58 + kDAT_003534f0_headClear;
        entity.burrowerArcX1ac = {entity.positionX20,
                                  entity.positionX20 + std::cos(entity.facingRadians5c),
                                  target.positionX20};
        entity.burrowerArcZ1b8 = {entity.positionZ24,
                                  entity.positionZ24 + std::sin(entity.facingRadians5c),
                                  target.positionZ24};
        entity.burrowerArcY1c4 = {entity.positionY28, top + 1.0f, top};
        b.hold(0x280);
        FUN_00225bc8_set_animation(entity, 0);
        b.raise04(1);
        return;
      }
      case 0:
        if (b.countHold() != 0)
        {
          b.followArc(b.progress());
          return;
        }
        FUN_00225bc8_set_animation(entity, 2);
        return;
      case 2:
        if (entity.timelineCursorA8 != 0 || (entity.flags06 & 8u) == 0)
        {
          return;
        }
        if (kDAT_003534f4_leechReach < FUN_0023a4e8_distance(entity, target) ||
            target.parentSlot192 != -1 || (target.battleFlags96 & 4u) != 0)
        {
          FUN_0028a5d8_go_home(b);
          return;
        }
        target.battleFlags96 = static_cast<std::uint8_t>(target.battleFlags96 | 4u);
        entity.fadeRamp62 = 0xC80;
        b.raise04(0x10);
        FUN_00225bc8_set_animation(entity, 6);
        return;
      case 6:
      {
        entity.positionY28 = target.positionY28 + target.height58 + kDAT_003534f0_headClear;
        entity.positionX20 = target.positionX20;
        entity.positionZ24 = target.positionZ24;
        if (b.countHold() != 0)
        {
          return;
        }
        b.clear04(1);
        target.battleFlags96 = static_cast<std::uint8_t>(target.battleFlags96 & 0xFBu);
        b.raise04(0x10);
        FUN_00216128_direct_hit(entity, b.slot, target, DAT_0058b130_burrowerAttacks().record[0],
                                b.environment);
        const auto taken = static_cast<std::int16_t>(target.pendingDamageBe);
        if (taken > 0)
        {
          const auto healed =
              static_cast<std::int16_t>(static_cast<std::int16_t>(entity.staggerTimer12a) + taken);
          const auto most = static_cast<std::int16_t>(entity.maxHitPoints128);
          entity.staggerTimer12a = static_cast<std::uint16_t>(most < healed ? most : healed);
        }
        FUN_00225bf0_set_state_and_animation(entity, 6, 0);
        return;
      }
      default:
        return;
      }
      // Still digging in, or still coming up.
      if ((entity.flags06 & 4u) != 0)
      {
        FUN_0028a7b0_dig_dust(b);
      }
    }

    // State 3.
    void FUN_00289b40_spit(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      b.own().busy(true);
      b.turn();
      if (entity.animationA0 == 3)
      {
        if (entity.timelineCursorA8 == 2 && (entity.flags06 & 4u) != 0)
        {
          FUN_002ec4e0_spit(b);
          sound(b.environment, kSpitCue, entity);
        }
        if ((entity.flags06 & 1u) != 0)
        {
          FUN_00225bc8_set_animation(entity, 9);
        }
        return;
      }
      if ((entity.animationA0 != 0 && entity.animationA0 != 9 && entity.animationA0 != 10) ||
          (entity.flags06 & 1u) == 0)
      {
        return;
      }
      if (entity.animationA0 != 9)
      {
        FUN_00225bc8_set_animation(entity, 3);
        return;
      }
      b.release();
      b.own().busy(false);
    }

    // State 4.
    void FUN_00289c98_wander(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      b.own().busy(true);
      if (b.turn() != 0.0f)
      {
        return;
      }
      float step = perTick(b.speed(), b.environment);
      if (entity.velocityX3c == 0.0f && entity.velocityZ40 == 0.0f)
      {
        if (b.countHold() == 0)
        {
          FUN_0028a5d8_go_home(b);
          return;
        }
      }
      else
      {
        const float left = FUN_0023a6a0_distance_to(entity, entity.velocityX3c, entity.velocityZ40);
        if (left <= entity.radius54)
        {
          entity.velocityX3c = 0.0f;
          entity.velocityZ40 = 0.0f;
          b.own().busy(false);
          return;
        }
        step = left < step ? left : step;
      }
      if ((entity.collisionFlags0c & 0x62u) != 0)
      {
        entity.burrowerAim1a0 = entity.facingRadians5c + kFGpffff9594_bumpTurn;
      }
      moveForward(entity, step);
    }

    // State 5.
    void FUN_00289e50_hop_home(const Burrower &b)
    {
      b.own().busy(true);
      if (b.turn() != 0.0f)
      {
        return;
      }
      b.countHold();
      const float t = b.progress();
      if (t < 1.0f)
      {
        b.followArc(t);
        return;
      }
      b.standAtHome();
    }

    // State 6.
    void FUN_0028a008_swim_home(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      const ActorEnvironment &environment = b.environment;
      b.own().busy(true);
      if (b.turn() != 0.0f)
      {
        return;
      }
      switch (entity.animationA0)
      {
      case 0:
      {
        const float speed = b.speed();
        entity.burrowerSpeed1a4 = 40.0f;
        const Vec3 at = b.home();
        entity.burrowerAim1a0 = std::atan2(at.y - entity.positionZ24, at.x - entity.positionX20);
        b.hold(b.travelTicks(speed, at.x, at.y));
        entity.burrowerArcX1ac = {entity.positionX20, at.x, at.x};
        entity.burrowerArcZ1b8 = {entity.positionZ24, at.y, at.y};
        entity.burrowerArcY1c4 = {entity.positionY28, at.z, at.z};
        FUN_00225bc8_set_animation(entity, 9);
        return;
      }
      case 9:
      {
        const std::uint16_t flags06 = entity.flags06;
        if ((flags06 & 1u) != 0)
        {
          entity.burrowerArcX1ac[0] = entity.positionX20;
          entity.burrowerArcZ1b8[0] = entity.positionZ24;
          FUN_00225bc8_set_animation(entity, 1);
          entity.fadeLevel134 = 0x7F;
          entity.burrowerFade1d4 = -1;
          entity.burrowerWeave1a8 = 0.0f;
        }
        if ((entity.flags06 & 4u) != 0)
        {
          FUN_0028a7b0_dig_dust(b);
        }
        moveForward(entity, static_cast<float>(static_cast<std::int32_t>(environment.frameTicks) >> 2) *
                                kDAT_00353510_digDrift);
        return;
      }
      case 1:
        if (b.countHold() == 0)
        {
          b.comeUp();
          return;
        }
        b.weaveArc(b.progress());
        return;
      case 10:
        if ((entity.flags06 & 1u) != 0)
        {
          b.standAtHome();
        }
        else if ((entity.flags06 & 4u) != 0)
        {
          FUN_0028a7b0_dig_dust(b);
        }
        return;
      default:
        return;
      }
    }

    // State 7.
    void FUN_0028a470_dead(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      b.clear04(8);
      b.own().busy(true);
      if (entity.timelineCursorA8 == 4 && (entity.flags06 & 4u) != 0)
      {
        sound(b.environment, kDeathCue, entity);
      }
      if ((entity.flags06 & 0x11u) == 1u)
      {
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
        entity.fadeRamp62 = 0xC80;
      }
      if ((entity.flags06 & 0x10u) != 0 && b.countHold() == 0)
      {
        b.raise04(0x800);
        b.own().busy(false);
      }
    }

    // State 8.
    void FUN_0028a540_hurt(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      b.clear04(8);
      b.own().busy(true);
      if (entity.timelineCursorA8 == 4 && (entity.flags06 & 4u) != 0)
      {
        sound(b.environment, kHurtCue, entity);
      }
      if ((entity.flags06 & 1u) != 0)
      {
        b.clear04(0x10);
        b.raise04(8);
        FUN_00225bf0_set_state_and_animation(entity, 6, 0);
      }
    }

    // FUN_00288B58:26-68.
    void take_damage(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      if (entity.pendingDamageBe == 0)
      {
        return;
      }
      entity.staggerTimer12a =
          static_cast<std::uint16_t>(entity.staggerTimer12a - entity.pendingDamageBe);
      b.raise04(0x10);
      const bool even = (roll(b.environment) & 1u) == 0;
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        FUN_00225bf0_set_state_and_animation(entity, 7, even ? 8 : 7);
      }
      else
      {
        FUN_00225bf0_set_state_and_animation(entity, 8, even ? 5 : 4);
      }
      entity.hitFlagsC2 = 0;
      entity.pendingDamageBe = 0;
      entity.burrowerFade1d4 = 0;
      entity.fadeLevel134 = 0;
      b.release();
    }

    // FUN_00288B58:70-106: eight levels a frame, out to hidden or in to solid.
    void step_fade(const Burrower &b)
    {
      OriginalEntity &entity = b.entity;
      const auto step = static_cast<std::int32_t>(b.environment.frameTicks) / 4;
      auto level = static_cast<std::int32_t>(entity.fadeLevel134);
      const auto untargetable = [&](bool on)
      {
        if (b.environment.FUN_0023ee20_set_untargetable)
        {
          b.environment.FUN_0023ee20_set_untargetable(entity.byte95, on);
        }
      };
      if (entity.burrowerFade1d4 > 0)
      {
        level += step;
        if (level >= 0x7F)
        {
          level = 0;
          entity.burrowerFade1d4 = 0;
          b.clear04(0x11);
          untargetable(false);
        }
      }
      else if (entity.burrowerFade1d4 < 0)
      {
        level -= step;
        if (level < 8)
        {
          level = 4;
          entity.burrowerFade1d4 = 0;
          entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 1u);
          b.raise04(0x11);
          untargetable(true);
        }
      }
      entity.fadeLevel134 = static_cast<std::uint8_t>(level);
    }
  } // namespace

  void FUN_00288b58_burrower_89(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment,
                                ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr)
    {
      return;
    }
    const Burrower b{entity, slot, environment, *environment.entityPool};
    if (!FUN_00288e80_action_check(b))
    {
      if (FUN_0023a068_freeze_gate(entity, environment.frameTicks))
      {
        return;
      }
      take_damage(b);
    }
    step_fade(b);

    const std::uint16_t state = entity.state60;
    trace.recordStateDispatch(entity.typeId00, state,
                              environment.dispatchTable->stateHandler(
                                  kPTR_FUN_00325b18_burrower89States, kBurrower89StateCount, state),
                              state < kBurrower89StateCount);
    switch (state)
    {
    case 0: FUN_002892d8_init(b); break;
    case 1: FUN_002893f8_wait(b); break;
    case 2: FUN_002894a0_leech(b); break;
    case 3: FUN_00289b40_spit(b); break;
    case 4: FUN_00289c98_wander(b); break;
    case 5: FUN_00289e50_hop_home(b); break;
    case 6: FUN_0028a008_swim_home(b); break;
    case 7: FUN_0028a470_dead(b); break;
    case 8: FUN_0028a540_hurt(b); break;
    default: break;
    }

    if ((entity.halfword08 & 1u) != 0)
    {
      FUN_0028a700_swim_dust(b);
      if (roll(environment) % 10u == 1u &&
          (entity.desiredDeltaX30 != 0.0f || entity.desiredDeltaZ34 != 0.0f))
      {
        sound(environment, kSwimCue, entity);
      }
    }
    if ((entity.flags06 & 4u) == 0)
    {
      return;
    }
    if (entity.animationA0 == 10 && entity.timelineCursorA8 == 8)
    {
      sound(environment, kComeUpCue, entity);
    }
    if (entity.animationA0 == 9 && entity.timelineCursorA8 == 8)
    {
      sound(environment, kDigCue, entity);
    }
    if (entity.animationA0 == 6 && ((static_cast<std::int16_t>(entity.timelineCursorA8) / 2) & 1) != 0)
    {
      sound(environment, kLeechCue, entity);
    }
  }

  void FUN_002ec2d8_burrower_spit(OriginalEntity &entity,
                                  std::size_t slot,
                                  const ActorEnvironment &environment)
  {
    FUN_0023a068_freeze_gate(entity, environment.frameTicks);
    entity.fadeRamp62 = countdown(entity.fadeRamp62, environment);
    const auto left = static_cast<std::int16_t>(entity.fadeRamp62);
    if (left == 0)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }
    if (entity.spitTrail1a8 != 0)
    {
      const std::int32_t level = static_cast<std::int32_t>(entity.fadeLevel134) -
                                 static_cast<std::int32_t>(environment.frameTicks) / 16;
      if (level < 5)
      {
        FUN_00265ec0_destroy_entity(slot, environment);
        return;
      }
      const float size = static_cast<float>(left) / static_cast<float>(entity.spitTimer1aa);
      entity.scale14c = size;
      entity.scaleZ150 = size;
      entity.fadeLevel134 = static_cast<std::uint8_t>(level);
      return;
    }
    if (FUN_002ef510_effect_hit_test(
            entity, slot, orphen::ported::resource::HitParameters::unpack(entity.hitParameters198),
            environment) != 0 ||
        entity.pendingDamageBe != 0 || (entity.collisionFlags0c & 0x62u) != 0)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }
    // Set, not added: nothing else moves it.
    const float step = perTick(entity.shotSpeed1a0, environment);
    const float along = step * std::cos(entity.spitPitch19c);
    entity.facingRadians5c += FUN_0023a320_approach_angle(
        entity.facingRadians5c, entity.spitHeading1a4,
        static_cast<float>(environment.frameTicks) * kDAT_00354a7c_spitTurn);
    entity.desiredDeltaX30 = along * std::cos(entity.facingRadians5c);
    entity.desiredDeltaZ34 = along * std::sin(entity.facingRadians5c);
    entity.desiredDeltaY38 = step * std::sin(entity.spitPitch19c);
    entity.spitTimer1aa = FUN_0023a678_countdown(entity.spitTimer1aa, environment.frameTicks);
    if (entity.spitTimer1aa == 0)
    {
      FUN_002ec6a0_spit_trail(entity, environment);
      entity.spitTimer1aa = 3;
    }
  }
} // namespace orphen::ported::entity
