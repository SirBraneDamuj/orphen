#include "ported/entity/original_sand_worm.h"

#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/original_dust_pool.h"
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

    // SLUS_200.11 0x00354578..0x003545D0, in order.
    inline constexpr float kPi = 3.141592025756836f;                      // 0x354578, BC
    inline constexpr float kDAT_0035457c_airDrag = 0.0005000000237487257f;
    inline constexpr float kDAT_00354580_scale = 0.6000000238418579f;
    inline constexpr float kDAT_00354584_turnRate = 0.005400000140070915f; // and A0, AC
    inline constexpr float kDAT_00354588_crawlTurnRate = 0.00279999990016222f;
    inline constexpr float kThirtyDegrees = 0.5235986709594727f;          // 0x35458C, A4, A8
    inline constexpr float kDAT_00354594_sightCone = 0.785398006439209f;  // and 0x354590
    inline constexpr float kDAT_00354598_level = 0.800000011920929f;
    inline constexpr float kDAT_0035459c_speedScale = 200000.0f;          // and 0x3545C8
    inline constexpr float kDAT_003545b0_fall = 0.012000000104308128f;
    inline constexpr float kDAT_003545b4_letGoPitch = 1.570796012878418f;
    inline constexpr float kDAT_003545b8_letGoRise = 0.04500000178813934f;
    inline constexpr float kDAT_003545c0_tumbleSpin = 0.012400000356137753f;
    inline constexpr float kDAT_003545c4_tumbleLevel = 0.0020000000949949026f;
    inline constexpr float kDAT_003545cc_waitTurnRate = 0.005454152822494507f;
    inline constexpr float kDAT_003545d0_dustSpread = 0.30000001192092896f;
    inline constexpr float kDAT_00352cf8_depthScale = 0.07999999821186066f;
    inline constexpr float kSpeed = 200.0f;
    inline constexpr float kLeapRange = 5.0f;
    inline constexpr float kTooClose = 1.5f;

    inline constexpr std::uint16_t kCrawlCue = 0x19C;  // FUN_002cfdf8
    inline constexpr std::uint16_t kRiseCue = 0x19D;   // FUN_002cfde8
    inline constexpr std::uint16_t kDeathCue = 0x19E;  // FUN_002cfdd8
    inline constexpr std::uint16_t kSuckCue = 0x19F;   // FUN_002cfdc8

    inline constexpr std::uint32_t kGrounded = 1u;     // +0x0C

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
      float ticks() const { return static_cast<float>(environment.frameTicks); }
      // FUN_0023a418 and FUN_0023a480.
      float leadDistance() const { return battle_enemy::FUN_0023a4e8_distance(entity, lead()); }
      float leadBearing() const { return battle_enemy::FUN_0023a4b8_bearing(entity, lead()); }
      void enter(std::uint16_t state, std::uint16_t animation) const
      {
        FUN_00225bf0_set_state_and_animation(entity, state, animation);
      }
      bool hidden() const { return (entity.halfword08 & 1u) != 0; }
      void hide(bool on) const
      {
        entity.halfword08 = static_cast<std::uint16_t>(on ? (entity.halfword08 | 1u)
                                                          : (entity.halfword08 & 0xFFFEu));
      }
      // +0x62 = (rand % spread + base) * 32.
      void rollTimer(std::uint32_t spread, std::uint32_t base) const
      {
        entity.fadeRamp62 = static_cast<std::uint16_t>((roll(environment) % spread + base) * 0x20u);
      }
      // The timer after this frame, as the original compares it.
      std::int16_t runTimer() const
      {
        entity.fadeRamp62 = static_cast<std::uint16_t>(entity.fadeRamp62 - environment.frameTicks);
        return static_cast<std::int16_t>(entity.fadeRamp62);
      }
      // rand % 600 - 300, over 100: up to 3 radians either way.
      float headingJitter() const
      {
        return static_cast<float>(static_cast<std::int32_t>(roll(environment) % 600u) - 300) / 100.0f;
      }
      // Returns what was left to turn this frame.
      float turnToward(float heading, float rate) const
      {
        const float delta =
            FUN_0023a320_approach_angle(entity.facingRadians5c, heading, ticks() * rate);
        entity.facingRadians5c += delta;
        return delta;
      }
      void drive(float heading, float distance) const
      {
        entity.desiredDeltaX30 += distance * std::cos(heading);
        entity.desiredDeltaZ34 += distance * std::sin(heading);
      }
      // FUN_002cfd90(self, life, 5): sand thrown up at its feet.
      void FUN_002cfd90_sand(std::int16_t life) const
      {
        if (environment.DAT_00355a9c_dust != nullptr)
        {
          environment.DAT_00355a9c_dust->FUN_002198a0_spawn_script_ring(
              entity.positionX20, entity.positionZ24, entity.groundHeight4c, 0.5f, 0.5f,
              kDAT_003545d0_dustSpread, kDAT_003545d0_dustSpread, life, 5, 2, environment.random);
        }
      }
      // FUN_00216078(0x64, 0, 0x355E08). One copy in the original, filled by the
      // first state 0.
      std::optional<orphen::ported::resource::HitParameters> DAT_00355e08_attack() const
      {
        const auto *table = environment.DAT_00354d6c_hitParameters;
        return table != nullptr
                   ? table->FUN_00216078_record(static_cast<std::int16_t>(entity.typeId00), 0)
                   : std::nullopt;
      }
    };

    // FUN_002cee00, state 0.
    void FUN_002cee00_init(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      // FUN_0025bae8(2, type) and FUN_002662f8, which copies no attack or defence.
      if (context.environment.uGpffffadf8_stats != nullptr)
      {
        const auto record = context.environment.uGpffffadf8_stats->FUN_0025bae8_record(
            2, static_cast<std::int16_t>(entity.typeId00));
        if (record.has_value())
        {
          const auto hitPoints = static_cast<std::uint16_t>(
              static_cast<std::int16_t>(static_cast<std::int8_t>(record->byte06)));
          entity.staggerTimer12a = hitPoints;
          entity.maxHitPoints128 = hitPoints;
          entity.radius54 = record->radius0c;
          entity.hitVolumeRadius11c = record->radius0c;
          entity.height58 = record->height10;
          entity.hitVolumeHeight120 = record->height10;
          entity.depthBias133 = static_cast<std::int8_t>(
              static_cast<std::int32_t>(record->float14 / kDAT_00352cf8_depthScale));
        }
      }
      entity.state60 = 2;
      entity.wormHeading19c = entity.facingRadians5c;
      entity.wormSpeed1a0 = kSpeed;
      entity.wormDrag1bc = kDAT_0035457c_airDrag;
      FUN_00229ef0_set_scale(entity, kDAT_00354580_scale, context.environment.descriptors);
    }

    // 0x002CEE90, state 1.
    void LAB_002cee90_lured(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if (entity.wormLure1c0 == 1)
      {
        return;
      }
      entity.fadeRamp62 = 0;
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEFu);
      context.enter(2, 0);
    }

    // 0x002CEEC8, state 2.
    void LAB_002ceec8_idle(const Context &context)
    {
      if (context.turnToward(context.entity.wormHeading19c, kDAT_00354584_turnRate) != 0.0f)
      {
        return;
      }
      // Below zero, not at it.
      if (context.runTimer() >= 0)
      {
        return;
      }
      context.enter(3, static_cast<std::uint16_t>((roll(context.environment) & 1u) + 1u));
      context.rollTimer(30, 60);
      if (context.hidden())
      {
        context.hide(false);
        context.FUN_002cfd90_sand(15);
      }
    }

    // 0x002CF064..0x002CF1AC: would it go for the player from here?
    bool noticesPlayer(const Context &context)
    {
      const OriginalEntity &entity = context.entity;
      const OriginalEntity &lead = context.lead();
      if (entity.wormCooldown1c2 != 0 || context.environment.cGpffffb6d0_deathLatch ||
          (lead.halfword04 & 0x10u) != 0)
      {
        return false;
      }
      // Not while the player stands on ground the worm cannot enter.
      if (entity.rejectTerrainMask74 != 0 && (entity.rejectTerrainMask74 & lead.flagWord6c) != 0)
      {
        return false;
      }
      const float offset = FUN_00216690_wrapAngle(context.leadBearing() - entity.facingRadians5c);
      const bool inCone = -kDAT_00354594_sightCone < offset && offset < kDAT_00354594_sightCone;
      // Out of its cone it still notices three times in ten.
      if (!inCone && roll(context.environment) % 1000u >= 300u)
      {
        return false;
      }
      const float distance = context.leadDistance();
      return kTooClose < distance && distance < kLeapRange &&
             std::fabs(lead.positionY28 - entity.positionY28) < kDAT_00354598_level;
    }

    // 0x002CEFB8, state 3.
    void LAB_002cefb8_crawl(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      context.turnToward(entity.wormHeading19c, kDAT_00354588_crawlTurnRate);
      if ((entity.collisionFlags0c & 0x262u) != 0)
      {
        context.enter(2, 0);
        entity.wormHeading19c = FUN_00216690_wrapAngle(entity.facingRadians5c + kThirtyDegrees);
        entity.fadeRamp62 = 0;
        return;
      }
      if (entity.wormLure1c0 == 1)
      {
        entity.state60 = 1;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
        return;
      }
      if (noticesPlayer(context))
      {
        context.hide(false);
        entity.facingRadians5c = context.leadBearing();
        // +0x62 is left as it stands: what remains of the crawl is how long it
        // may take to aim.
        context.enter(4, 3);
        sound(context.environment, kRiseCue, entity);
        context.FUN_002cfd90_sand(15);
        return;
      }

      if (context.runTimer() > 0)
      {
        context.drive(entity.facingRadians5c,
                      (entity.wormSpeed1a0 * context.ticks()) / kDAT_0035459c_speedScale);
        if ((entity.flags06 & 1u) != 0)
        {
          sound(context.environment, kCrawlCue, entity);
        }
        return;
      }

      const std::uint32_t draw = roll(context.environment) % 1000u;
      if (draw < 700u)
      {
        // Carry on: two times in seven off its own facing, otherwise toward the
        // player, give or take 3 radians.
        const float jitter = context.headingJitter();
        entity.wormHeading19c = FUN_00216690_wrapAngle(
            (draw < 200u ? entity.facingRadians5c : context.leadBearing()) + jitter);
        context.rollTimer(30, 60);
        if (context.hidden())
        {
          context.hide(false);
          context.FUN_002cfd90_sand(5);
        }
        return;
      }
      if (draw >= 901u)
      {
        context.enter(2, 0);
      }
      // Go under.
      context.hide(true);
      context.rollTimer(30, 90);
      entity.wormHeading19c =
          FUN_00216690_wrapAngle(entity.facingRadians5c + context.headingJitter());
      context.FUN_002cfd90_sand(15);
    }

    // FUN_002cf448, state 4.
    void FUN_002cf448_aim(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      const float bearing = context.leadBearing();
      context.turnToward(bearing, kDAT_00354584_turnRate);
      if (context.runTimer() <= 0)
      {
        entity.wormCooldown1c2 = 0x2580;
        context.enter(3, 1);
        return;
      }
      const float offset = FUN_00216690_wrapAngle(bearing - entity.facingRadians5c);
      if (-kThirtyDegrees < offset && offset < kThirtyDegrees &&
          context.leadDistance() < kLeapRange)
      {
        if (entity.animationA0 == 3)
        {
          context.enter(5, 9);
        }
      }
      else
      {
        context.enter(2, 0);
        context.hide(true);
        context.rollTimer(30, 90);
      }
      context.FUN_002cfd90_sand(15);
    }

    // FUN_002cf5a8, state 5.
    void FUN_002cf5a8_rear_back(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if ((entity.flags06 & 1u) != 0)
      {
        const float distance = context.leadDistance();
        // Too far and the original sets state 2 here, then falls into the launch
        // below and overwrites it: it jumps on whatever speed it last had.
        if (!(kLeapRange < distance))
        {
          entity.wormSpeed1a0 = std::sqrt((distance + distance) * entity.wormDrag1bc);
          const float height = distance / 4.5f;
          entity.verticalVelocity44 = std::sqrt((height + height) * entity.verticalAcceleration48);
        }
        entity.collisionFlags0c &= ~kGrounded;
        setBits04(entity, 0, 1);
        context.enter(6, 10);
      }
      context.turnToward(context.leadBearing(), kDAT_00354584_turnRate);
    }

    // FUN_002cf6f8, state 6.
    void FUN_002cf6f8_leap(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      const ActorEnvironment &environment = context.environment;
      if ((entity.collisionFlags0c & 3u) != 0)
      {
        context.enter(2, 0);
        entity.rotationX154 = 0.0f;
        entity.fadeRamp62 = 0x3C0;
        setBits04(entity, 1, 0);
        entity.wormSpeed1a0 = kSpeed;
        entity.wormCooldown1c2 = 0x1680;
        context.FUN_002cfd90_sand(15);
        FUN_00215e48_clear_hit_set(entity);
        return;
      }

      const auto attack = context.DAT_00355e08_attack();
      if (attack.has_value() && environment.hitTest != nullptr &&
          FUN_002148a8_swept_hit_test(entity, context.slot, *attack, *environment.hitTest) != 0)
      {
        // It only takes hold of a player with their feet on the ground.
        if ((context.lead().collisionFlags0c & kGrounded) == 0)
        {
          return;
        }
        FUN_00215e48_clear_hit_set(entity);
        entity.wormHoldHeight1a8 = static_cast<float>(roll(environment) % 30u) / 100.0f + 0.5f;
        entity.wormHoldAngle1ac = context.leadBearing();
        setBits04(entity, 0, 9);
        context.rollTimer(60, 120);
        entity.rotationX154 = 0.0f;
        context.enter(7, 11);
        return;
      }

      const float speed = entity.wormSpeed1a0;
      if (0.0f < speed)
      {
        const float time = context.ticks() * 0.125f;
        const float drag = entity.wormDrag1bc * time;
        entity.wormSpeed1a0 = speed - drag;
        const float step = speed * time - drag * time * 0.5f;
        context.drive(entity.facingRadians5c, step);
        entity.rotationX154 = std::atan2(-(entity.verticalVelocity44 - kDAT_003545b0_fall), step);
      }
    }

    // FUN_002cf900, state 7. The player controller has already run this frame and
    // FUN_002261E0 has not, so what it halves is the move about to be made.
    void FUN_002cf900_cling(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      OriginalEntity &lead = context.lead();
      if (entity.wormLure1c0 == 1)
      {
        entity.state60 = 1;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10u);
        setBits04(entity, 8, 0);
        return;
      }
      if (context.runTimer() <= 0 || context.environment.cGpffffb6d0_deathLatch)
      {
        // Lets go. The animation stays on 11.
        entity.rotationX154 = kDAT_003545b4_letGoPitch;
        entity.state60 = 8;
        entity.verticalVelocity44 = kDAT_003545b8_letGoRise;
        setBits04(entity, 8, 0);
        entity.collisionFlags0c &= ~kGrounded;
        const float bearing = context.leadBearing();
        lead.hitDirectionC4 = bearing;
        entity.wormHeading19c = FUN_00216690_wrapAngle(bearing + kPi);
        entity.wormSpeed1a0 = kSpeed;
        const auto attack = context.DAT_00355e08_attack();
        if (attack.has_value())
        {
          FUN_00216128_direct_hit(entity, context.slot, lead, *attack, context.environment);
        }
        return;
      }
      if ((entity.collisionFlags0c & 0x202u) != 0)
      {
        // Scraped off against a wall, for no damage.
        entity.rotationX154 = 0.0f;
        setBits04(entity, 9, 0);
        context.enter(2, 1);
        return;
      }

      const float around = FUN_00216690_wrapAngle(lead.facingRadians5c + entity.wormHoldAngle1ac);
      const float reach = lead.radius54 * 3.0f;
      lead.desiredDeltaX30 *= 0.5f;
      lead.desiredDeltaZ34 *= 0.5f;
      lead.desiredDeltaY38 *= 0.5f;
      lead.verticalVelocity44 *= 0.5f;
      // Assigned, not added.
      entity.desiredDeltaX30 = (lead.positionX20 + lead.desiredDeltaX30 + reach * std::cos(around)) -
                               entity.positionX20;
      entity.desiredDeltaZ34 = (lead.positionZ24 + lead.desiredDeltaZ34 + reach * std::sin(around)) -
                               entity.positionZ24;
      entity.desiredDeltaY38 = (lead.positionY28 + lead.desiredDeltaY38 + entity.wormHoldHeight1a8) -
                               entity.positionY28;
      entity.verticalVelocity44 = lead.verticalVelocity44;
      entity.facingRadians5c = context.leadBearing();
      if ((entity.flags06 & 1u) != 0)
      {
        sound(context.environment, kSuckCue, entity);
      }
      // It ends by clearing DAT_00355024, which nothing in the ELF reads.
    }

    // 0x002CFB50, state 8.
    void LAB_002cfb50_tumble(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      entity.facingRadians5c = FUN_00216690_wrapAngle(
          entity.facingRadians5c + context.ticks() * kDAT_003545c0_tumbleSpin);
      entity.rotationX154 += FUN_0023a320_approach_angle(
          entity.rotationX154, 0.0f, context.ticks() * kDAT_003545c4_tumbleLevel);
      if ((entity.collisionFlags0c & kGrounded) == 0)
      {
        context.drive(entity.wormHeading19c,
                      (entity.wormSpeed1a0 * context.ticks()) / kDAT_0035459c_speedScale);
        return;
      }
      entity.rotationX154 = 0.0f;
      setBits04(entity, 9, 0);
      context.enter(2, 1);
      entity.wormCooldown1c2 = 0x2580;
    }

    // FUN_002cfc60, state 9.
    void FUN_002cfc60_hurt(const Context &context)
    {
      if ((context.entity.flags06 & 0x11u) != 0)
      {
        context.enter(2, 0);
        setBits04(context.entity, 0x11, 0);
      }
    }

    // 0x002CFCA8, state 10.
    void LAB_002cfca8_dying(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if ((entity.flags06 & 1u) != 0)
      {
        entity.flags06 = 0x10; // the whole halfword
        entity.fadeLevel134 = 0x7C;
        entity.state60 = 11;
      }
    }

    // 0x002CFCD8, state 11.
    void LAB_002cfcd8_fading(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      if (entity.fadeLevel134 < 8)
      {
        FUN_00265ec0_destroy_entity(context.slot, context.environment);
        return;
      }
      entity.fadeLevel134 =
          static_cast<std::uint8_t>(entity.fadeLevel134 - (context.environment.frameTicks >> 3));
    }

    // FUN_002cfd18, state 12. +0x0C bit 0x800 is the player's touchdown.
    void FUN_002cfd18_wait_for_landing(const Context &context)
    {
      context.turnToward(context.leadBearing(), kDAT_003545cc_waitTurnRate);
      if ((context.lead().collisionFlags0c & 0x800u) != 0)
      {
        context.enter(5, 9);
      }
    }

    // 0x002CEC74..0x002CED54: spend the damage FUN_00216140 left in +0xBE.
    void take_damage(const Context &context)
    {
      OriginalEntity &entity = context.entity;
      const bool other = (entity.hitFlagsC2 & 1u) != 0;
      setBits04(entity, 8, 0);
      entity.rotationX154 = 0.0f;
      if ((entity.flags06 & 0x10u) == 0)
      {
        entity.facingRadians5c = entity.hitDirectionC4 + kPi;
      }
      entity.staggerTimer12a =
          static_cast<std::uint16_t>(entity.staggerTimer12a - entity.pendingDamageBe);
      if (static_cast<std::int16_t>(entity.staggerTimer12a) <= 0)
      {
        entity.staggerTimer12a = 0;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEFu);
        context.enter(10, other ? 7 : 8);
        setBits04(entity, 0, 0x11);
        sound(context.environment, kDeathCue, entity);
      }
      else
      {
        context.enter(9, other ? 5 : 6);
        setBits04(entity, 0, 0x10);
      }
      entity.hitFlagsC2 = 0;
      entity.pendingDamageBe = 0;
    }
  } // namespace

  void FUN_002cec58_sandWorm64(OriginalEntity &entity,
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

    if (static_cast<std::int16_t>(entity.state60) == -1)
    {
      if (environment.FUN_0023ae60_on_camera_axis &&
          !environment.FUN_0023ae60_on_camera_axis(entity.positionX20, entity.positionZ24))
      {
        entity.state60 = 0;
        context.hide(false);
        setBits04(entity, 0x18, 0);
      }
      return;
    }

    // FUN_002cdc58: no lure can be registered; see the header.
    entity.wormLure1c0 = 0;
    if (entity.wormCooldown1c2 != 0)
    {
      entity.wormCooldown1c2 =
          static_cast<std::int16_t>(entity.wormCooldown1c2 - environment.frameTicks);
      if (entity.wormCooldown1c2 < 0)
      {
        entity.wormCooldown1c2 = 0;
      }
    }

    const std::uint16_t state = entity.state60;
    trace.recordStateDispatch(entity.typeId00, state,
                              environment.dispatchTable->stateHandler(
                                  kPTR_FUN_00326698_sandWorm64States, kSandWorm64StateCount, state),
                              state < kSandWorm64StateCount);
    switch (state)
    {
    case 0: FUN_002cee00_init(context); break;
    case 1: LAB_002cee90_lured(context); break;
    case 2: LAB_002ceec8_idle(context); break;
    case 3: LAB_002cefb8_crawl(context); break;
    case 4: FUN_002cf448_aim(context); break;
    case 5: FUN_002cf5a8_rear_back(context); break;
    case 6: FUN_002cf6f8_leap(context); break;
    case 7: FUN_002cf900_cling(context); break;
    case 8: LAB_002cfb50_tumble(context); break;
    case 9: FUN_002cfc60_hurt(context); break;
    case 10: LAB_002cfca8_dying(context); break;
    case 11: LAB_002cfcd8_fading(context); break;
    case 12: FUN_002cfd18_wait_for_landing(context); break;
    default: break;
    }
  }

} // namespace orphen::ported::entity
