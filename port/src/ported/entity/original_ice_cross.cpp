#include "ported/entity/original_ice_cross.h"

#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/original_enemy_attack.h"
#include "ported/entity/original_hit_test.h"
#include "ported/model/psc3_skeleton.h"

#include <cmath>
#include <cstdint>

namespace orphen::ported::entity
{
  namespace
  {
    using View = ActorEnvironment::BattleActorView;
    using orphen::ported::model::FUN_002166e8_angle_delta;
    using orphen::ported::model::FUN_00216690_wrap_angle;

    // The tuning, read out of SLUS_200.11 at 0x003532F8..0x00353388 (the gp
    // spellings are gp - 0x6C78 onward, gp = 0x00359F70).
    inline constexpr float kFGpffff9388_pi = 3.141592025756836f;
    inline constexpr float kUGpffff938c_knockSpeed = 0.022360000759363174f;
    inline constexpr float kFGpffff9390_bobRate = 0.001090830541215837f;
    inline constexpr float kFGpffff9394_bobHeight = 0.0003124999930150807f;
    inline constexpr float kFGpffff9398_spinSettle = 0.005454152822494507f;
    inline constexpr float kFGpffff939c_runUpOffset = 2.792526245117188f; // 160 degrees
    inline constexpr float kUGpffff93a0_appearSpin = 0.016362458467483521f;
    inline constexpr float kUGpffff93a4_gravity = 0.00025000001187436283f;
    inline constexpr float kFGpffff93a8_idleSpin = 0.001090830541215837f;
    inline constexpr float kFGpffff93ac_aimTurn = 0.005454152822494507f;
    inline constexpr float kFGpffff93b0_runUpTurn = 0.0027270764112472534f;
    inline constexpr float kFGpffff93b4_runUpSpeed = 0.0009374999790452421f;
    inline constexpr float kFGpffff93b8_runUpSpin = 0.001090830541215837f;
    inline constexpr float kDAT_0035332c_diveTurn = 0.0027270764112472534f;
    inline constexpr float kDAT_00353330_diveCone = 1.570796012878418f;
    inline constexpr float kDAT_00353334_diveBox = 0.6000000238418579f;
    inline constexpr float kDAT_00353338_homeTurn = 0.005454152822494507f;
    inline constexpr float kDAT_0035333c_homeSpeed = 0.0009374999790452421f;
    inline constexpr float kDAT_00353340_shardSpeed = 0.0043750000186264515f;
    inline constexpr float kDAT_00353344_volleySpinMax = 0.010908305644989014f;
    inline constexpr float kDAT_00353348_volleySpinUp = 0.0005454152706079185f;
    inline constexpr float kDAT_0035334c_volleySpinDown = 0.0005454152706079185f;
    inline constexpr float kDAT_00353350_knockEnd = -0.022360000759363174f;
    inline constexpr float kDAT_00353354_homeArcPad = 0.05000000074505806f;
    inline constexpr float kFGpffff93e8_arcTurn = 0.005454152822494507f;
    inline constexpr float kFGpffff93ec_tipRate = 0.0027270764112472534f;
    inline constexpr float kUGpffff93f0_tipAngle = 1.570796012878418f;
    inline constexpr float kFGpffff93f4_rollSettle = 0.005454152822494507f;
    inline constexpr float kFGpffff93f8_burstDrop = 0.20000000298023224f;
    inline constexpr float kUGpffff93fc_burstRise = 0.019999999552965164f;
    inline constexpr float kUGpffff9400_burstFall = 0.009999999776482582f;
    inline constexpr float kUGpffff9404_burstDrift = 0.029999999329447746f;
    inline constexpr float kUGpffff9408_burstSpeed = 0.6000000238418579f;
    inline constexpr float kUGpffff940c_burstSize = 0.05000000074505806f;
    inline constexpr float kFGpffff9410_appearSpinFloor = 0.001090830541215837f;
    inline constexpr float kFGpffff9414_appearSpinStep = 0.0005454152706079185f;
    // FUN_00284ca0's.
    inline constexpr float kFGpffff9418_trailShrink = 0.0012499999720603228f;
    inline constexpr float kUGpffff9420_shatterRise = 0.019999999552965164f;
    inline constexpr float kUGpffff941c_shatterFall = 0.009999999776482582f;
    inline constexpr float kUGpffff9424_shatterDrift = 0.029999999329447746f;
    inline constexpr float kUGpffff9428_shatterSpeed = 0.6000000238418579f;
    inline constexpr float kShatterJitter = 0.5f;

    inline constexpr std::uint32_t kIceColour = 0x00FFC000;

    inline constexpr std::int16_t kShardTypeId = 0xDC;

    // FUN_00284e80 .. FUN_00284ec0, five one-line cue wrappers.
    inline constexpr std::uint16_t kLandCue = 0x1C4;    // FUN_00284e80
    inline constexpr std::uint16_t kHitCue = 0x1C3;     // FUN_00284e90
    inline constexpr std::uint16_t kShatterCue = 0x1C2; // FUN_00284ea0
    inline constexpr std::uint16_t kSpinCue = 0x1C1;    // FUN_00284eb0
    inline constexpr std::uint16_t kFireCue = 0x1C0;    // FUN_00284ec0

    // DAT_00355D80 / DAT_00355D84: the dive's record and the shard's.
    struct CrossAttackRecords
    {
      orphen::ported::resource::HitParameters dive{};
      orphen::ported::resource::HitParameters shard{};
    };
    CrossAttackRecords &DAT_00355d80_enemy83Attacks()
    {
      static CrossAttackRecords records;
      return records;
    }

    float hypot2(float x, float z) { return std::sqrt(x * x + z * z); }

    // FUN_00283d20(acceleration, &speed): one tick-scaled step of a constant
    // acceleration. Returns the distance covered and leaves the new speed.
    float FUN_00283d20_ballistic_step(float acceleration, float &speed, std::uint32_t frameTicks)
    {
      const float speedBefore = speed;
      const float dt = static_cast<float>(static_cast<std::int32_t>(frameTicks)) * 0.125f;
      speed = speedBefore - acceleration * dt;
      return speedBefore * dt - acceleration * dt * dt * 0.5f;
    }

    struct Context
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;
      View &view;
      bool haveRecord;

      float ticks() const { return static_cast<float>(static_cast<std::int32_t>(environment.frameTicks)); }

      void sound(std::uint16_t cue) const
      {
        if (environment.FUN_00267d38_playSound)
        {
          environment.FUN_00267d38_playSound(cue, entity);
        }
      }

      OriginalEntity &slotEntity(std::int32_t index) const
      {
        EntityPool &pool = *environment.entityPool;
        if (index < 0 || static_cast<std::size_t>(index) >= pool.slotCount())
        {
          return pool.slot(0);
        }
        return pool.slot(static_cast<std::size_t>(index));
      }

      // FUN_0023a958: the record's target, or pool slot 0.
      std::int32_t FUN_0023a958_target() const
      {
        if (!haveRecord || view.target2c < 0 ||
            static_cast<std::size_t>(view.target2c) >= environment.entityPool->slotCount())
        {
          return 0;
        }
        return view.target2c;
      }

      // FUN_0023a4b8 / FUN_0023a4e8 against an entity.
      float bearingTo(const OriginalEntity &to) const
      {
        return std::atan2(to.positionZ24 - entity.positionZ24, to.positionX20 - entity.positionX20);
      }
      float distanceTo(const OriginalEntity &to) const
      {
        return hypot2(to.positionZ24 - entity.positionZ24, to.positionX20 - entity.positionX20);
      }

      // FUN_0023f268: DAT_0031DA6C's member flags for the target's +0x95.
      std::uint32_t FUN_0023f268_member_flags(const OriginalEntity &target) const
      {
        if (!environment.DAT_0031d3c8_battleTableWord)
        {
          return 0;
        }
        const std::int32_t member = static_cast<std::int8_t>(target.byte95) - 1;
        return environment.DAT_0031d3c8_battleTableWord(
            static_cast<std::uint32_t>(0x0031DA6C + member * 4));
      }

      void setBusy(bool busy)
      {
        view.flags38 = busy ? (view.flags38 | 1u) : (view.flags38 & ~1u);
      }
    };

    // FUN_00283ab8(entity, action): what an order means. Every state also
    // ends by calling it with 6, which is "nothing to do" -- go idle, or wind
    // the volley down first if it is still spinning.
    void FUN_00283ab8_action(Context &context, std::int16_t action)
    {
      OriginalEntity &entity = context.entity;
      View &view = context.view;
      const std::int32_t targetSlot = context.FUN_0023a958_target();
      entity.crossTarget19c = targetSlot;
      const OriginalEntity &target = context.slotEntity(targetSlot);
      const float distance = context.distanceTo(target);
      const float bearing = context.bearingTo(target);
      entity.crossHeading1b0 = bearing;

      const auto idle = [&]() {
        // LAB_00283ca8.
        FUN_00225bf0_set_state_and_animation(entity, 2, 5);
        const std::uint32_t roll =
            context.environment.random ? context.environment.random() : 0u;
        entity.fadeRamp62 = static_cast<std::uint16_t>(
            (static_cast<std::int16_t>(roll % 0x3Cu) + 0x3C) * 0x20);
        view.currentAction0f = 6;
        context.setBusy(false);
      };
      // LAB_00283c80: a volley still spinning winds down first.
      const auto settle = [&]() {
        if (entity.state60 == 6)
        {
          entity.state60 = 7;
          context.setBusy(true);
          return;
        }
        idle();
      };

      switch (action)
      {
      case 2:
        // The run-up, but only from more than 3.0 away and from above.
        if (3.0f < distance && target.positionY28 < entity.positionY28)
        {
          entity.crossAim1b4 = FUN_00216690_wrap_angle(bearing + kFGpffff939c_runUpOffset);
          view.currentAction0f = 2;
          context.setBusy(true);
          FUN_00225bf0_set_state_and_animation(entity, 3, 1);
          return;
        }
        settle();
        return;
      case 3:
        if ((context.FUN_0023f268_member_flags(target) & 0x400u) == 0)
        {
          view.currentAction0f = 3;
          entity.crossSpeed1b8 = 0.0f;
          entity.crossTimer1c0 = 0xB40;
          context.setBusy(true);
          FUN_00225bf0_set_state_and_animation(entity, 6, 5);
          return;
        }
        settle();
        return;
      case 10:
        FUN_00225bf0_set_state_and_animation(entity, 1, 5);
        view.currentAction0f = 10;
        context.setBusy(false);
        return;
      case 0x11:
        // Arrive invisible and spinning; state 11 fades it in.
        entity.fadeLevel134 = 3;
        entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFFFEu);
        entity.fadeRamp62 = 0x60;
        entity.crossSpeed1b8 = kUGpffff93a0_appearSpin;
        FUN_00225bf0_set_state_and_animation(entity, 0x0B, 5);
        view.currentAction0f = 0x11;
        context.setBusy(true);
        return;
      default:
        settle();
        return;
      }
    }

    // FUN_002839a0: the pending order. Returns 1 when the wrapper should skip
    // its damage pass -- dead, or an order to stand down just taken.
    bool FUN_002839a0_action_check(Context &context)
    {
      OriginalEntity &entity = context.entity;
      View &view = context.view;
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        return true;
      }
      if (!context.haveRecord)
      {
        return false;
      }
      if ((view.flags38 & 1u) == 0 && view.pendingAction0e != 0)
      {
        switch (view.pendingAction0e)
        {
        case 2:
        case 3:
        case 4:
        case 6:
        case 0x11:
          FUN_00283ab8_action(context, view.pendingAction0e);
          break;
        case 10:
          // The pending byte is left standing.
          FUN_00225bf0_set_state_and_animation(entity, 2, 5);
          view.currentAction0f = 10;
          context.setBusy(true);
          return true;
        default:
          break;
        }
        view.pendingAction0e = 0;
      }
      if (entity.animationA0 != 5 && entity.rotationY158 != 0.0f)
      {
        entity.rotationY158 += FUN_0023a320_approach_angle(
            entity.rotationY158, 0.0f, context.ticks() * kFGpffff9398_spinSettle);
      }
      return false;
    }

    // FUN_00283d60, state 0.
    void FUN_00283d60_init(Context &context)
    {
      OriginalEntity &entity = context.entity;
      const ActorEnvironment &environment = context.environment;
      entity.halfword08 = 0;
      entity.halfword04 = 9;
      entity.verticalAcceleration48 = kUGpffff93a4_gravity;
      entity.hitVolumeOffset110[2] = -(entity.hitVolumeHeight120 * 0.5f);

      // FUN_0025bae8(0, type) + FUN_0023a518.
      if (environment.uGpffffadf8_stats != nullptr)
      {
        const auto record = environment.uGpffffadf8_stats->FUN_00229688_record(
            0, static_cast<std::int32_t>(entity.typeId00) - 0x7C);
        if (record.has_value())
        {
          entity.radius54 = record->radius0c;
          entity.hitVolumeRadius11c = record->radius0c;
          entity.height58 = record->height10;
          entity.hitVolumeHeight120 = record->height10;
          const auto hitPoints =
              static_cast<std::int16_t>(static_cast<std::int8_t>(record->byte06));
          entity.staggerTimer12a = static_cast<std::uint16_t>(hitPoints);
          entity.maxHitPoints128 = static_cast<std::uint16_t>(hitPoints);
          entity.attackPower12c = static_cast<std::uint16_t>(
              static_cast<std::int16_t>(static_cast<std::int8_t>(record->byte07)));
          entity.defence12e = static_cast<std::uint16_t>(
              static_cast<std::int16_t>(static_cast<std::int8_t>(record->byte08)));
        }
      }
      entity.crossHome1a4 = {entity.positionX20, entity.positionZ24, entity.positionY28};

      // FUN_00216078(type, 0) and (type, 1): two records, not three.
      if (environment.DAT_00354d6c_hitParameters != nullptr)
      {
        auto &records = DAT_00355d80_enemy83Attacks();
        if (const auto dive = environment.DAT_00354d6c_hitParameters->FUN_00216078_record(
                entity.typeId00, 0))
        {
          records.dive = *dive;
        }
        if (const auto shard = environment.DAT_00354d6c_hitParameters->FUN_00216078_record(
                entity.typeId00, 1))
        {
          records.shard = *shard;
        }
      }

      if (environment.FUN_0023f8b8_bind_battle_actor)
      {
        entity.battleActorRecord198 = environment.FUN_0023f8b8_bind_battle_actor(context.slot);
        context.haveRecord = environment.DAT_00354eb4_battleActor &&
                             environment.DAT_00354eb4_battleActor(entity.battleActorRecord198,
                                                                  context.view);
      }
      entity.battleFlags96 = static_cast<std::uint8_t>(entity.battleFlags96 | 1u);
      // FUN_0023a480: face pool slot 0.
      const OriginalEntity &lead = environment.entityPool->slot(0);
      entity.facingRadians5c =
          std::atan2(lead.positionZ24 - entity.positionZ24, lead.positionX20 - entity.positionX20);
      FUN_00283ab8_action(context, context.view.pendingAction0e == 0x11 ? 0x11 : 10);
    }

    // FUN_00283e50, state 1 (and the tail of state 2).
    void FUN_00283e50_idle(Context &context)
    {
      OriginalEntity &entity = context.entity;
      if (entity.animationA0 == 5)
      {
        entity.rotationY158 =
            FUN_00216690_wrap_angle(entity.rotationY158 + context.ticks() * kFGpffff93a8_idleSpin);
      }
    }

    // 0x00283EA0, state 2.
    void LAB_00283ea0_aim(Context &context)
    {
      OriginalEntity &entity = context.entity;
      entity.facingRadians5c += FUN_0023a320_approach_angle(
          entity.facingRadians5c, entity.crossHeading1b0, context.ticks() * kFGpffff93ac_aimTurn);
      entity.fadeRamp62 = static_cast<std::uint16_t>(FUN_0023a678_countdown(
          static_cast<std::int16_t>(entity.fadeRamp62), context.environment.frameTicks));
      if (entity.fadeRamp62 == 0)
      {
        FUN_00283ab8_action(context, 10);
      }
      FUN_00283e50_idle(context);
    }

    // 0x00283F10, state 3: the run-up.
    void LAB_00283f10_run_up(Context &context)
    {
      OriginalEntity &entity = context.entity;
      float heading = entity.crossHeading1b0;
      const float step = FUN_0023a320_approach_angle(heading, entity.crossAim1b4,
                                                     context.ticks() * kFGpffff93b0_runUpTurn);
      if (step == 0.0f)
      {
        entity.crossSpeed1b8 = 0.0f;
        entity.crossAim1b4 = context.bearingTo(context.slotEntity(entity.crossTarget19c));
        entity.state60 = 4;
      }
      else
      {
        heading += step;
      }
      const float speed = context.ticks() * kFGpffff93b4_runUpSpeed;
      entity.desiredDeltaX30 += speed * std::cos(heading);
      entity.desiredDeltaZ34 += speed * std::sin(heading);
      entity.desiredDeltaY38 += speed;
      entity.crossHeading1b0 = heading;
      entity.facingRadians5c =
          FUN_00216690_wrap_angle(entity.facingRadians5c + context.ticks() * kFGpffff93b8_runUpSpin);
    }

    void FUN_002842b8_home(Context &context);

    // FUN_00284008, state 4: the dive.
    void FUN_00284008_dive(Context &context)
    {
      OriginalEntity &entity = context.entity;
      const OriginalEntity &target = context.slotEntity(entity.crossTarget19c);
      float heading = entity.crossHeading1b0;
      const float step = FUN_0023a320_approach_angle(heading, context.bearingTo(target),
                                                     context.ticks() * kDAT_0035332c_diveTurn);
      if (step != 0.0f)
      {
        heading += step;
      }
      const float offset = FUN_002166e8_angle_delta(entity.crossAim1b4, context.bearingTo(target));
      if (std::fabs(offset) < kDAT_00353330_diveCone)
      {
        const float half = entity.scale14c * kDAT_00353334_diveBox;
        const std::array<float, 6> box{entity.positionX20 - half, entity.positionX20 + half,
                                       entity.positionZ24 - half, entity.positionZ24 + half,
                                       entity.positionY28 - 0.5f, entity.positionY28 + 0.5f};
        if (context.environment.hitTest != nullptr)
        {
          FUN_00215ac8_box_hit_test(entity, context.slot, box, DAT_00355d80_enemy83Attacks().dive,
                                    *context.environment.hitTest);
        }
        const float distance = FUN_00283d20_ballistic_step(
            entity.verticalAcceleration48, entity.crossSpeed1b8, context.environment.frameTicks);
        const float pitch = std::atan2(
            (target.positionY28 + target.height58 * 0.5f) - entity.positionY28,
            hypot2(target.positionX20 - entity.positionX20, target.positionZ24 - entity.positionZ24));
        const float level = distance * std::cos(pitch);
        entity.desiredDeltaX30 -= level * std::cos(heading);
        entity.desiredDeltaZ34 -= level * std::sin(heading);
        entity.crossHeading1b0 = heading;
        entity.desiredDeltaY38 -= distance * std::sin(pitch);
        entity.facingRadians5c =
            FUN_00216690_wrap_angle(entity.facingRadians5c + level * 0.03125f * context.ticks());
        return;
      }
      // Past it: turn the fall into the climb home and run state 5 at once.
      entity.state60 = 5;
      entity.crossSpeed1b8 = -entity.crossSpeed1b8;
      FUN_002842b8_home(context);
      FUN_00215e48_clear_hit_set(entity);
    }

    // FUN_002842b8, state 5.
    void FUN_002842b8_home(Context &context)
    {
      OriginalEntity &entity = context.entity;
      const auto &home = entity.crossHome1a4;
      float heading = entity.crossHeading1b0;
      const float step = FUN_0023a320_approach_angle(
          heading,
          std::atan2(home[1] - entity.positionZ24, home[0] - entity.positionX20),
          context.ticks() * kDAT_00353338_homeTurn);
      if (step != 0.0f)
      {
        heading += step;
      }
      const float travel =
          0.0f < entity.crossSpeed1b8
              ? FUN_00283d20_ballistic_step(entity.verticalAcceleration48, entity.crossSpeed1b8,
                                            context.environment.frameTicks)
              : context.ticks() * kDAT_0035333c_homeSpeed;
      const float flat = hypot2(home[0] - entity.positionX20, home[1] - entity.positionZ24);
      const float pitch = std::atan2(home[2] - entity.positionY28, flat);
      if (travel <= flat)
      {
        const float level = travel * std::cos(pitch);
        entity.desiredDeltaX30 += level * std::cos(heading);
        entity.desiredDeltaZ34 += level * std::sin(heading);
        entity.crossHeading1b0 = heading;
        entity.desiredDeltaY38 += travel * std::sin(pitch);
        entity.facingRadians5c =
            FUN_00216690_wrap_angle(entity.facingRadians5c + level * 0.03125f * context.ticks());
        return;
      }
      FUN_00283ab8_action(context, 6);
    }

    // FUN_00284480, states 6 and 7: the volley, and winding it down.
    void FUN_00284480_volley(Context &context)
    {
      OriginalEntity &entity = context.entity;
      const ActorEnvironment &environment = context.environment;
      if (entity.state60 == 6 && entity.crossTimer1c0 == 0)
      {
        // One shard, off bone 1..4 by the frame counter's low bits.
        const std::size_t bone = (environment.DAT_003555b4_frameCounter & 3u) + 1u;
        orphen::ported::psm2::Vec3 muzzle{entity.positionX20, entity.positionZ24,
                                          entity.positionY28};
        if (environment.FUN_0020dc88_bone_point)
        {
          muzzle = environment.FUN_0020dc88_bone_point(context.slot, bone, {});
        }
        if (environment.entityPool != nullptr && environment.descriptors != nullptr)
        {
          EntityPool &pool = *environment.entityPool;
          const std::size_t shardSlot =
              pool.FUN_00265e28_allocate_and_initialize(kShardTypeId, *environment.descriptors);
          if (shardSlot < kEntitySlotCount)
          {
            OriginalEntity &shard = pool.slot(shardSlot);
            shard.positionX20 = muzzle.x;
            shard.positionZ24 = muzzle.y;
            shard.positionY28 = muzzle.z;
            shard.groundHeight4c = shard.positionY28;
            const OriginalEntity &target = context.slotEntity(entity.crossTarget19c);
            const float dx = target.positionX20 - shard.positionX20;
            const float dz = target.positionZ24 - shard.positionZ24;
            shard.shardPitch1bc = std::atan2(
                (target.positionY28 + target.height58 * 0.5f) - shard.positionY28, hypot2(dx, dz));
            shard.shardSpeed1b8 = kDAT_00353340_shardSpeed;
            shard.facingRadians5c = std::atan2(dz, dx);
          }
        }
        entity.crossTimer1c0 = 0xF00;
        context.sound(kFireCue);
        if ((context.view.flags38 & 1u) != 0)
        {
          context.view.currentAction0f = 6;
          context.setBusy(false);
        }
        if (context.slotEntity(entity.crossTarget19c).staggerTimer12a == 0)
        {
          FUN_00283ab8_action(context, 6);
          return;
        }
      }

      if (static_cast<std::int16_t>(entity.fadeRamp62) < 1)
      {
        if (entity.state60 == 6)
        {
          if (entity.crossSpeed1b8 < kDAT_00353344_volleySpinMax)
          {
            entity.crossSpeed1b8 += kDAT_00353348_volleySpinUp;
          }
        }
        else if (0.0f < entity.crossSpeed1b8)
        {
          entity.crossSpeed1b8 -= kDAT_0035334c_volleySpinDown;
        }
        else
        {
          FUN_00283ab8_action(context, 6);
        }
        entity.fadeRamp62 = 0x80;
      }
      else
      {
        entity.fadeRamp62 =
            static_cast<std::uint16_t>(entity.fadeRamp62 - static_cast<std::uint16_t>(environment.frameTicks));
      }
      const float before = entity.rotationY158;
      entity.rotationY158 = FUN_00216690_wrap_angle(before + entity.crossSpeed1b8 * context.ticks());
      if (0.0f < before && entity.rotationY158 <= 0.0f)
      {
        context.sound(kSpinCue);
      }
    }

    // FUN_00284740, state 8: knocked back.
    void FUN_00284740_knockback(Context &context)
    {
      OriginalEntity &entity = context.entity;
      const float travel = FUN_00283d20_ballistic_step(
          entity.verticalAcceleration48, entity.crossSpeed1b8, context.environment.frameTicks);
      entity.desiredDeltaX30 += travel * std::cos(entity.crossHeading1b0);
      entity.desiredDeltaZ34 += travel * std::sin(entity.crossHeading1b0);
      if (entity.crossSpeed1b8 <= kDAT_00353350_knockEnd)
      {
        const auto &home = entity.crossHome1a4;
        const float dx = home[0] - entity.positionX20;
        const float dz = home[1] - entity.positionZ24;
        const float dy = home[2] - entity.positionY28;
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEFu);
        if (1.0f < std::sqrt(dx * dx + dz * dz + dy * dy))
        {
          const float flat = hypot2(dx, dz);
          entity.crossPhase1bc = std::atan2(dy, flat);
          entity.crossHeading1b0 = std::atan2(dz, dx);
          const float reach = flat + kDAT_00353354_homeArcPad;
          entity.crossSpeed1b8 = std::sqrt((reach + reach) * entity.verticalAcceleration48);
          FUN_00225bf0_set_state_and_animation(entity, 9, 3);
          context.view.currentAction0f = 8;
          context.setBusy(true);
        }
        else
        {
          context.setBusy(false);
          FUN_00283ab8_action(context, 6);
        }
      }
    }

    // 0x002848E8, state 9: the arc home.
    void LAB_002848e8_arc_home(Context &context)
    {
      OriginalEntity &entity = context.entity;
      entity.facingRadians5c += FUN_0023a320_approach_angle(
          entity.facingRadians5c, entity.crossHeading1b0, context.ticks() * kFGpffff93e8_arcTurn);
      if ((entity.collisionFlags0c & 6u) != 0)
      {
        FUN_00283ab8_action(context, 6);
        return;
      }
      const float travel = FUN_00283d20_ballistic_step(
          entity.verticalAcceleration48, entity.crossSpeed1b8, context.environment.frameTicks);
      const float level = travel * std::cos(entity.crossPhase1bc);
      entity.desiredDeltaX30 += level * std::cos(entity.facingRadians5c);
      entity.desiredDeltaZ34 += level * std::sin(entity.facingRadians5c);
      if (std::fabs(travel) < std::fabs(entity.positionY28 - entity.crossHome1a4[2]))
      {
        entity.desiredDeltaY38 += travel * std::sin(entity.crossPhase1bc);
      }
      if (entity.crossSpeed1b8 <= 0.0f)
      {
        FUN_00283ab8_action(context, 6);
      }
    }

    // FUN_00284a10, state 10: dead.
    void FUN_00284a10_death(Context &context)
    {
      OriginalEntity &entity = context.entity;
      const ActorEnvironment &environment = context.environment;
      if (0.0f < entity.crossSpeed1b8)
      {
        const float travel = FUN_00283d20_ballistic_step(
            entity.verticalAcceleration48, entity.crossSpeed1b8, environment.frameTicks);
        entity.desiredDeltaX30 += travel * std::cos(entity.crossHeading1b0);
        entity.desiredDeltaZ34 += travel * std::sin(entity.crossHeading1b0);
      }
      entity.rotationX154 += FUN_0023a320_approach_angle(entity.rotationX154, kUGpffff93f0_tipAngle,
                                                         context.ticks() * kFGpffff93ec_tipRate);
      entity.rotationY158 += FUN_0023a320_approach_angle(entity.rotationY158, 0.0f,
                                                         context.ticks() * kFGpffff93f4_rollSettle);
      if ((entity.collisionFlags0c & 1u) == 0 &&
          !(entity.positionY28 < environment.DAT_003556fc_effectGroundZ))
      {
        return;
      }
      if (entity.hitReactionBc != 0x1F && environment.FUN_0021ed50_spawn_fountain)
      {
        environment.FUN_0021ed50_spawn_fountain(
            kUGpffff93fc_burstRise, kUGpffff9400_burstFall, kUGpffff9404_burstDrift,
            kUGpffff9408_burstSpeed, 0.0f, kUGpffff940c_burstSize, entity.positionX20,
            entity.positionZ24, entity.positionY28 - kFGpffff93f8_burstDrop, 400, 0xB4, 0, 0,
            kIceColour);
      }
      context.sound(kLandCue);
      entity.staggerTimer12a = 0;
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x800u);
      context.setBusy(false);
    }

    // FUN_00284ba0, state 11: fading in.
    void FUN_00284ba0_appear(Context &context)
    {
      OriginalEntity &entity = context.entity;
      const ActorEnvironment &environment = context.environment;
      bool fade = true;
      if (kFGpffff9410_appearSpinFloor < entity.crossSpeed1b8)
      {
        if (entity.crossTimer1c0 == 0)
        {
          entity.crossTimer1c0 = 0x80;
          entity.crossSpeed1b8 -= kFGpffff9414_appearSpinStep;
        }
        fade = entity.fadeLevel134 != 0;
      }
      else if (entity.fadeLevel134 == 0)
      {
        if (environment.FUN_002d8948_attach_cursor)
        {
          environment.FUN_002d8948_attach_cursor(context.slot);
        }
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEFu);
        FUN_00283ab8_action(context, 6);
        return;
      }
      if (fade)
      {
        const auto ramp = static_cast<std::int16_t>(
            entity.fadeRamp62 + static_cast<std::uint16_t>(environment.frameTicks));
        entity.fadeRamp62 = static_cast<std::uint16_t>(ramp);
        entity.fadeLevel134 =
            ramp < 0xFE0 ? static_cast<std::uint8_t>(static_cast<std::int32_t>(ramp) / 32) : 0;
      }
      entity.rotationY158 =
          FUN_00216690_wrap_angle(entity.rotationY158 + entity.crossSpeed1b8 * context.ticks());
    }

    void dispatch(Context &context, std::uint16_t state, bool &implemented)
    {
      implemented = true;
      switch (state)
      {
      case 0:
        FUN_00283d60_init(context);
        return;
      case 1:
        FUN_00283e50_idle(context);
        return;
      case 2:
        LAB_00283ea0_aim(context);
        return;
      case 3:
        LAB_00283f10_run_up(context);
        return;
      case 4:
        FUN_00284008_dive(context);
        return;
      case 5:
        FUN_002842b8_home(context);
        return;
      case 6:
      case 7:
        FUN_00284480_volley(context);
        return;
      case 8:
        FUN_00284740_knockback(context);
        return;
      case 9:
        LAB_002848e8_arc_home(context);
        return;
      case 10:
        FUN_00284a10_death(context);
        return;
      case 11:
        FUN_00284ba0_appear(context);
        return;
      default:
        implemented = false;
        return;
      }
    }
  } // namespace

  void FUN_00283830_ice_cross83(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment,
                                ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr)
    {
      return;
    }
    // The freeze gate runs for its side effects only; its answer is dropped.
    FUN_0023a068_freeze_gate(entity, environment.frameTicks);

    View view;
    const bool haveRecord = static_cast<bool>(environment.DAT_00354eb4_battleActor) &&
                            environment.DAT_00354eb4_battleActor(entity.battleActorRecord198, view);
    Context context{entity, slot, environment, view, haveRecord};

    if (!FUN_002839a0_action_check(context))
    {
      if (entity.pendingDamageBe != 0)
      {
        // Knocked directly away from whoever it is aimed at.
        const OriginalEntity &from =
            entity.crossTarget19c >= 0 ? context.slotEntity(entity.crossTarget19c)
                                       : environment.entityPool->slot(0);
        entity.crossHeading1b0 =
            FUN_00216690_wrap_angle(context.bearingTo(from) + kFGpffff9388_pi);
        const std::uint16_t flags04 = entity.halfword04;
        entity.halfword04 = static_cast<std::uint16_t>(flags04 | 0x10u);
        const std::int32_t remaining = static_cast<std::int32_t>(entity.staggerTimer12a) -
                                       static_cast<std::int32_t>(entity.pendingDamageBe);
        entity.staggerTimer12a = static_cast<std::uint16_t>(remaining);
        if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
        {
          // Dead: gravity back on, and state 10 falls.
          entity.state60 = 10;
          entity.halfword04 = static_cast<std::uint16_t>((flags04 & 0xFFF7u) | 0x10u);
          entity.staggerTimer12a = 0;
        }
        else
        {
          entity.state60 = 8;
          context.sound(kHitCue);
        }
        entity.crossSpeed1b8 = kUGpffff938c_knockSpeed;
        context.setBusy(true);
        FUN_00215e48_clear_hit_set(entity);
        entity.pendingDamageBe = 0;
      }
      if (0 < static_cast<std::int16_t>(entity.crossTimer1c0))
      {
        const auto left = static_cast<std::int16_t>(
            entity.crossTimer1c0 - static_cast<std::uint16_t>(environment.frameTicks));
        entity.crossTimer1c0 = left < 0 ? 0 : static_cast<std::uint16_t>(left);
      }
    }

    const std::uint16_t state = entity.state60;
    bool implemented = true;
    const std::uint32_t handlerAddress = environment.dispatchTable->stateHandler(
        kPTR_FUN_00325a18_enemy83States, kEnemy83StateCount, state);
    dispatch(context, state, implemented);
    trace.recordStateDispatch(entity.typeId00, state, handlerAddress, implemented);

    // The bob.
    entity.crossPhase1bc = FUN_00216690_wrap_angle(
        entity.crossPhase1bc + context.ticks() * kFGpffff9390_bobRate);
    entity.desiredDeltaY38 += context.ticks() * kFGpffff9394_bobHeight * std::sin(entity.crossPhase1bc);

    if (context.haveRecord && environment.DAT_00354eb4_setBattleActor)
    {
      environment.DAT_00354eb4_setBattleActor(entity.battleActorRecord198, view);
    }
  }

  void FUN_00284ca0_ice_shard(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment)
  {
    if (environment.entityPool == nullptr)
    {
      return;
    }
    FUN_0023a068_freeze_gate(entity, environment.frameTicks);
    const float ticks = static_cast<float>(static_cast<std::int32_t>(environment.frameTicks));

    if (entity.state60 == 1)
    {
      // A trail copy: shrink, and go at zero.
      entity.scale14c -= ticks * kFGpffff9418_trailShrink;
      if (entity.scale14c <= 0.0f)
      {
        FUN_00265ec0_destroy_entity(slot, environment);
        return;
      }
      entity.scaleZ150 = entity.scale14c;
      return;
    }

    const std::int8_t contacts =
        environment.hitTest != nullptr
            ? FUN_002148a8_swept_hit_test(entity, slot, DAT_00355d80_enemy83Attacks().shard,
                                          *environment.hitTest)
            : 0;
    if (contacts != 0 || (entity.collisionFlags0c & 6u) != 0)
    {
      if (environment.FUN_0021ed50_spawn_fountain)
      {
        environment.FUN_0021ed50_spawn_fountain(
            kUGpffff9420_shatterRise, kUGpffff941c_shatterFall, kUGpffff9424_shatterDrift,
            kUGpffff9428_shatterSpeed, kShatterJitter, kUGpffff941c_shatterFall,
            entity.positionX20, entity.positionZ24, entity.positionY28, 200, 0x3C, 0, 0,
            kIceColour);
      }
      if (environment.FUN_00267d38_playSound)
      {
        environment.FUN_00267d38_playSound(kShatterCue, entity);
      }
      FUN_00265ec0_destroy_entity(slot, environment);
      return;
    }

    const float travel = entity.shardSpeed1b8 * ticks;
    const float level = travel * std::cos(entity.shardPitch1bc);
    entity.desiredDeltaX30 += level * std::cos(entity.facingRadians5c);
    entity.desiredDeltaZ34 += level * std::sin(entity.facingRadians5c);
    entity.desiredDeltaY38 += travel * std::sin(entity.shardPitch1bc);

    if (static_cast<std::int16_t>(entity.fadeRamp62) < 1)
    {
      if (environment.descriptors != nullptr)
      {
        EntityPool &pool = *environment.entityPool;
        const std::size_t trailSlot =
            pool.FUN_00265e28_allocate_and_initialize(entity.typeId00, *environment.descriptors);
        if (trailSlot < kEntitySlotCount)
        {
          OriginalEntity &trail = pool.slot(trailSlot);
          trail.positionX20 = entity.positionX20;
          trail.positionZ24 = entity.positionZ24;
          trail.positionY28 = entity.positionY28;
          trail.state60 = 1;
          entity.fadeRamp62 = 0x40;
          trail.groundHeight4c = entity.groundHeight4c;
        }
      }
    }
    else
    {
      entity.fadeRamp62 =
          static_cast<std::uint16_t>(entity.fadeRamp62 - static_cast<std::uint16_t>(environment.frameTicks));
    }
  }

} // namespace orphen::ported::entity
