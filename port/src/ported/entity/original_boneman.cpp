#include "ported/entity/original_boneman.h"

#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/original_dust_pool.h"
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
    using orphen::ported::psm2::Vec3;

    inline constexpr std::int16_t kBonemanType = 0x99;
    inline constexpr std::int16_t kFirstBoneType = 0xC7; // the head
    inline constexpr std::size_t kBoneCount = 11;
    inline constexpr std::uint32_t kFightOverFlag = 0x3FF;

    // Read out of SLUS_200.11. Rates are per tick.
    inline constexpr float kDAT_00353e00_pi = 3.141592025756836f;
    inline constexpr float kDAT_00353e04_boneGravity = 0.0002500000118743628f;
    inline constexpr float kDAT_00353e08_arcMargin = 0.05000000074505806f;
    inline constexpr float kDAT_00353e0c_turnRate = 0.005454152822494507f;
    inline constexpr float kDAT_00353e10_aimRate = 0.0027270764112472534f;
    inline constexpr Vec3 kDAT_00353e14_hand{-0.09300000220537186f, 0.0f, -0.06000003218650818f};
    inline constexpr float kDAT_00353e1c_chest = 0.6000000238418579f;
    inline constexpr float kDAT_00353e20_headSlowing = 0.0002500000118743628f;
    inline constexpr float kDAT_00353e24_headHeight = 0.4000000059604645f;
    inline constexpr float kDAT_00353e28_walkRate = 0.00015624999650754035f;
    inline constexpr float kDAT_00353e2c_slowest = 0.004000000189989805f;
    inline constexpr float kDAT_00353e30_slowing = 6.25000029685907e-05f;
    inline constexpr float kDAT_00353e34_unrollRate = 0.005454152822494507f;
    inline constexpr float kDAT_00353e38_dustSize = 0.4000000059604645f;
    inline constexpr float kDAT_00353e3c_quarterTurn = 1.570796012878418f;

    // DAT_00325FA0: per bone type, the body bone it falls from and an offset in
    // that bone's space.
    struct BoneSource
    {
      std::size_t bone;
      Vec3 offset;
    };
    inline constexpr std::array<BoneSource, kBoneCount> kDAT_00325fa0_bones{{
        {7, {0.0f, 0.0f, -0.019999999552965164f}},
        {4, {0.0f, 0.0f, -0.07999999821186066f}},
        {17, {0.0f, 0.0f, 0.0f}},
        {15, {0.0f, 0.0f, 0.0f}},
        {14, {0.0f, 0.0f, 0.0f}},
        {25, {0.004999999888241291f, 0.0f, 0.0f}},
        {24, {0.0f, 0.0f, 0.0f}},
        {11, {0.0f, 0.0f, 0.0f}},
        {10, {0.0f, 0.0f, -0.07000000029802322f}},
        {20, {0.0f, 0.0f, -0.3100000023841858f}},
        {19, {0.0f, 0.0f, -0.04500000178813934f}},
    }};

    // 0x00355DD8. FUN_002ACA68 fills record 0 only.
    EnemyAttackRecords &DAT_00355dd8_bonemanAttacks()
    {
      static EnemyAttackRecords records;
      return records;
    }

    void set_bits(std::uint16_t &word, std::uint16_t bits) { word = static_cast<std::uint16_t>(word | bits); }
    void clear_bits(std::uint16_t &word, std::uint16_t bits) { word = static_cast<std::uint16_t>(word & ~bits); }

    // The wrappers' tail for +0x1C8. Nothing in either type arms it.
    void tick_1c8(OriginalEntity &entity, const ActorEnvironment &environment)
    {
      if (entity.bonemanTimer1c8 != 0)
      {
        entity.bonemanTimer1c8 =
            static_cast<std::int16_t>(entity.bonemanTimer1c8 - static_cast<std::int16_t>(environment.frameTicks));
        if (entity.bonemanTimer1c8 < 0)
        {
          entity.bonemanTimer1c8 = 0;
        }
      }
    }

    void push(OriginalEntity &entity, float angle, float distance)
    {
      entity.desiredDeltaX30 += distance * std::cos(angle);
      entity.desiredDeltaZ34 += distance * std::sin(angle);
    }

    float planar(float dx, float dz) { return std::sqrt(dx * dx + dz * dz); }

    // ------------------------------------------------------------ the skeleton

    struct Boneman
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;
      EntityPool &pool;

      Record own() const { return Record{environment, entity.battleActorRecord198}; }
      float ticks() const { return static_cast<float>(environment.frameTicks); }
      bool clipEnded() const { return (entity.flags06 & 1u) != 0; }
      void turn(float rate) const
      {
        entity.facingRadians5c += FUN_0023a320_approach_angle(
            entity.facingRadians5c, entity.bonemanAim1bc, ticks() * rate);
      }
    };

    // FUN_002AC698. Only action 2 is an attack; everything else is a wait of
    // one to two seconds that hands the record back.
    void FUN_002ac698_choose(const Boneman &b, std::uint8_t action)
    {
      OriginalEntity &entity = b.entity;
      std::size_t target = FUN_0023a958_target(entity, b.environment);
      if (b.pool.slot(target).staggerTimer12a != 0)
      {
        if (b.pool.slot(target).typeId00 < 1)
        {
          target = 0;
        }
        entity.bonemanTarget19c = static_cast<std::int32_t>(target);
        entity.bonemanAim1bc = FUN_0023a4b8_bearing(entity, b.pool.slot(target));
        clear_bits(entity.halfword04, 0x11);
        if (action == 2)
        {
          FUN_00225bf0_set_state_and_animation(entity, 3, 3);
          b.own().setCurrent(2);
          b.own().busy(true);
          return;
        }
      }
      entity.bonemanTarget19c = static_cast<std::int32_t>(target);
      FUN_00225bf0_set_state_and_animation(entity, 2, 0);
      entity.fadeRamp62 = static_cast<std::uint16_t>((roll(b.environment) % 0x3Cu + 0x3Cu) << 5);
      b.own().setCurrent(6);
      b.own().busy(false);
    }

    // FUN_002AC5C8. True skips the damage half of the wrapper.
    bool FUN_002ac5c8_action_check(const Boneman &b)
    {
      if (static_cast<std::int16_t>(b.entity.staggerTimer12a) < 1)
      {
        return true;
      }
      const Record record = b.own();
      if (!record.valid())
      {
        return false;
      }
      const View view = record.read();
      if ((view.flags38 & 1u) != 0 || view.pendingAction0e == 0)
      {
        return false;
      }
      switch (view.pendingAction0e)
      {
      case 0x0A:
        // The one arm that leaves the pending byte alone.
        FUN_00225bf0_set_state_and_animation(b.entity, 2, 0);
        record.setCurrent(0x0A);
        record.busy(true);
        return true;
      case 2:
      case 3:
      case 4:
      case 6:
      case 0x11:
        FUN_002ac698_choose(b, view.pendingAction0e);
        break;
      default:
        break;
      }
      record.setPending(0);
      return false;
    }

    // FUN_002AC7B8: a bone of each type where that bone was, thrown at random
    // around the direction of the body. +0x1A8 keeps where it belongs, relative
    // to the body, for the way back up.
    void FUN_002ac7b8_fall_apart(const Boneman &b)
    {
      const OriginalEntity &body = b.entity;
      for (std::size_t index = 0; index < kBoneCount; ++index)
      {
        const std::size_t made =
            allocate(kFirstBoneType + static_cast<std::int32_t>(index), b.environment);
        if (made >= kEntitySlotCount)
        {
          b.entity.bonemanBones1ca[index] = 0;
          continue;
        }
        const BoneSource &source = kDAT_00325fa0_bones[index];
        OriginalEntity &bone = b.pool.slot(made);
        bone.animationA0 = 1;
        bone.facingRadians5c = body.facingRadians5c;
        clear_bits(bone.halfword08, 0x6);
        bone.state60 = 4;
        bone.byte95 = body.byte95;
        Vec3 at{body.positionX20, body.positionZ24, body.positionY28};
        if (b.environment.FUN_0020dc88_bone_point)
        {
          at = b.environment.FUN_0020dc88_bone_point(b.slot, source.bone, source.offset);
        }
        bone.positionX20 = at.x;
        bone.positionZ24 = at.y;
        bone.positionY28 = at.z;
        bone.groundHeight4c = body.groundHeight4c;
        bone.verticalVelocity44 = static_cast<float>(roll(b.environment) % 0x19u + 5u) / 1000.0f;
        bone.verticalAcceleration48 = kDAT_00353e04_boneGravity;
        const float inward = FUN_0023a4b8_bearing(bone, body);
        bone.bonemanAim1bc = orphen::ported::model::FUN_00216690_wrap_angle(
            inward + static_cast<float>(roll(b.environment) % 200u) / 100.0f);
        bone.bonemanSpeed1c4 = static_cast<float>(roll(b.environment) % 5u + 10u) / 3200.0f;
        bone.bonemanGoal1a8 = {at.x - body.positionX20, at.y - body.positionZ24,
                               at.z - body.positionY28};
      }
    }

    // State 0, FUN_002ACA68.
    void FUN_002aca68_init(const Boneman &b)
    {
      OriginalEntity &entity = b.entity;
      const ActorEnvironment &environment = b.environment;
      applyStats(entity, environment);
      FUN_00216078_fill_attack_records(entity.typeId00, DAT_00355dd8_bonemanAttacks(), environment);
      if (environment.FUN_0023f8b8_bind_battle_actor)
      {
        entity.battleActorRecord198 = environment.FUN_0023f8b8_bind_battle_actor(b.slot);
      }
      if (!b.own().valid() || b.own().read().pendingAction0e != 0x11)
      {
        entity.state60 = 1;
        return;
      }

      // Respawned by the encounter: find the bones the last body left and give
      // each one the arc back to its place.
      entity.state60 = 9;
      entity.halfword04 = static_cast<std::uint16_t>((entity.halfword04 & ~1u) | 0x10u);
      b.own().setCurrent(0x11);
      b.own().busy(true);
      if (environment.FUN_00227798_probe)
      {
        const float floor = environment
                                .FUN_00227798_probe(entity.positionX20, entity.positionZ24,
                                                    entity.positionY28 + 0.5f)
                                .height;
        entity.positionY28 = floor;
        entity.groundHeight4c = floor;
      }
      for (std::size_t other = 10; other < kEntitySlotCount; ++other)
      {
        OriginalEntity &bone = b.pool.slot(other);
        const std::int32_t index = bone.typeId00 - kFirstBoneType;
        if (bone.byte95 != entity.byte95 || index < 0 ||
            index >= static_cast<std::int32_t>(kBoneCount))
        {
          continue;
        }
        entity.bonemanBones1ca[static_cast<std::size_t>(index)] = static_cast<std::uint8_t>(other);
        bone.bonemanTarget19c = static_cast<std::int32_t>(b.slot);
        bone.bonemanGoal1a8[0] += entity.positionX20;
        bone.bonemanGoal1a8[1] += entity.positionZ24;
        bone.bonemanGoal1a8[2] += entity.positionY28;
        const float dx = bone.bonemanGoal1a8[0] - bone.positionX20;
        const float dz = bone.bonemanGoal1a8[1] - bone.positionZ24;
        const float distance = planar(dx, dz);
        bone.facingRadians5c = std::atan2(dz, dx);
        bone.bonemanPitch1c0 = std::atan2(bone.bonemanGoal1a8[2] - bone.positionY28, distance);
        const float reach = distance + kDAT_00353e08_arcMargin;
        bone.bonemanSpeed1c4 = std::sqrt((reach + reach) * bone.verticalAcceleration48);
        bone.state60 = 5;
        set_bits(bone.halfword08, 2);
        bone.fadeRamp62 = 0xFE0;
      }
    }

    // State 2, FUN_002ACD30.
    void FUN_002acd30_wait(const Boneman &b)
    {
      OriginalEntity &entity = b.entity;
      if (b.environment.eventFlag && b.environment.eventFlag(kFightOverFlag))
      {
        entity.pendingDamageBe = entity.maxHitPoints128;
      }
      b.turn(kDAT_00353e0c_turnRate);
      entity.fadeRamp62 = countdown(entity.fadeRamp62, b.environment);
      if (entity.fadeRamp62 == 0)
      {
        FUN_002ac698_choose(b, 6);
      }
    }

    // State 3, 0x002ACDC0: the throw. The head leaves the hand on the clip's
    // marker, aimed at three fifths of the target's height.
    void LAB_002acdc0_throw(const Boneman &b)
    {
      OriginalEntity &entity = b.entity;
      b.turn(kDAT_00353e10_aimRate);
      if ((entity.flagsAa & 0x100u) == 0 || (entity.flags06 & 4u) == 0)
      {
        return;
      }
      const std::size_t made = allocate(kFirstBoneType, b.environment);
      if (made >= kEntitySlotCount)
      {
        FUN_002ac698_choose(b, 6);
        return;
      }
      OriginalEntity &head = b.pool.slot(made);
      Vec3 at{entity.positionX20, entity.positionZ24, entity.positionY28};
      if (b.environment.FUN_0020dc88_bone_point && b.environment.FUN_0020dd78_bone_for_role)
      {
        at = b.environment.FUN_0020dc88_bone_point(
            b.slot, b.environment.FUN_0020dd78_bone_for_role(b.slot, 1), kDAT_00353e14_hand);
      }
      head.animationA0 = 1;
      head.positionX20 = at.x;
      head.positionZ24 = at.y;
      head.positionY28 = at.z;
      head.groundHeight4c = entity.groundHeight4c;
      const std::int32_t held = entity.bonemanTarget19c;
      const OriginalEntity &target = b.pool.slot(held < 0 ? 0u : static_cast<std::size_t>(held));
      const float up =
          target.positionY28 + target.height58 * kDAT_00353e1c_chest - head.positionY28;
      const float distance =
          planar(target.positionX20 - head.positionX20, target.positionZ24 - head.positionZ24);
      head.state60 = 2;
      head.halfword04 = 9;
      head.verticalAcceleration48 = kDAT_00353e20_headSlowing;
      head.attackPower12c = entity.attackPower12c;
      head.defence12e = entity.defence12e;
      head.facingRadians5c = entity.facingRadians5c;
      head.bonemanHeadPitch1b8 = std::atan2(up, distance);
      const float reach = distance + 0.25f;
      head.bonemanSpeed1c4 = std::sqrt((reach + reach) * head.verticalAcceleration48);
      head.bonemanBones1ca[0] = static_cast<std::uint8_t>(b.slot);
      head.bonemanGoal1a8 = {head.positionX20, head.positionZ24, head.positionY28};
      FUN_00225bf0_set_state_and_animation(entity, 7, 4);
      entity.bonemanBones1ca[0] = static_cast<std::uint8_t>(made);
      entity.height58 -= kDAT_00353e24_headHeight;
    }

    // States 4 and 8, FUN_002AD060 and FUN_002AD1C8, the same code twice: the
    // head goes back on.
    void FUN_002ad1c8_catch(const Boneman &b)
    {
      OriginalEntity &entity = b.entity;
      if (entity.animationA0 != 5)
      {
        entity.animationA0 = 5;
        return;
      }
      if (b.clipEnded())
      {
        entity.bonemanBones1ca[0] = 0;
        FUN_00229ef0_set_scale(entity, entity.scale14c, b.environment.descriptors);
        FUN_002ac698_choose(b, 6);
      }
    }

    // State 6, FUN_002AD0E8. Nothing in the type enters it.
    void FUN_002ad0e8_return(const Boneman &b)
    {
      OriginalEntity &entity = b.entity;
      const float dx = entity.bonemanGoal1a8[0] - entity.positionX20;
      const float dz = entity.bonemanGoal1a8[1] - entity.positionZ24;
      const float step = b.ticks() * kDAT_00353e28_walkRate;
      if (step <= planar(dx, dz))
      {
        push(entity, std::atan2(dz, dx), step);
        return;
      }
      FUN_002ac698_choose(b, 6);
    }

    // State 9, FUN_002AD230: hidden until every bone is home.
    void FUN_002ad230_gather(const Boneman &b)
    {
      OriginalEntity &entity = b.entity;
      for (const std::uint8_t at : entity.bonemanBones1ca)
      {
        if (at != 0 && b.pool.slot(at).typeId00 >= 1 && b.pool.slot(at).byte95 == entity.byte95)
        {
          return;
        }
      }
      FUN_002ac698_choose(b, 6);
      clear_bits(entity.halfword08, 1);
      clear_bits(entity.halfword04, 0x11);
      if (b.environment.FUN_002d8948_attach_cursor)
      {
        b.environment.FUN_002d8948_attach_cursor(b.slot);
      }
      entity.bonemanBones1ca.fill(0);
    }

    // ------------------------------------------------------------- one bone

    struct Bone
    {
      OriginalEntity &entity;
      std::size_t slot;
      const ActorEnvironment &environment;
      EntityPool &pool;

      float ticks() const { return static_cast<float>(environment.frameTicks); }
      // +0x1CA on a bone is one byte: the skeleton it was thrown by.
      OriginalEntity &owner() const { return pool.slot(entity.bonemanBones1ca[0]); }
      void hand_back() const { FUN_00225bf0_set_state_and_animation(owner(), 8, 5); }

      // FUN_0020DA68 for bone 0, then FUN_0020D8C0 with the roll replaced.
      void roll_model(float angle) const
      {
        entity.bonemanGoalRoll1b4 = angle;
        if (slot >= environment.boneOverrides.size() || !environment.FUN_0020da68_sample_bone_pose)
        {
          return;
        }
        auto pose = environment.FUN_0020da68_sample_bone_pose(slot, 0, entity.animationA0);
        if (!pose.has_value())
        {
          return;
        }
        (*pose)[0] = angle;
        orphen::ported::model::FUN_0020d8c0_set_bone_override(environment.boneOverrides[slot], 0,
                                                              *pose, 0);
      }
    };

    // State 2, FUN_002AD378: the thrown head. Speed falls through zero, so the
    // way back is the same arc run backwards; touching anything on the way out
    // turns it round early, and on the way back ends it.
    void FUN_002ad378_thrown_head(const Bone &b)
    {
      OriginalEntity &entity = b.entity;
      if (b.environment.hitTest != nullptr)
      {
        FUN_002148a8_swept_hit_test(entity, b.slot, DAT_00355dd8_bonemanAttacks().record[0],
                                    *b.environment.hitTest);
      }
      if ((entity.collisionFlags0c & 0x202u) != 0)
      {
        if (entity.bonemanSpeed1c4 <= 0.0f)
        {
          if (b.owner().typeId00 == kBonemanType)
          {
            b.hand_back();
          }
          FUN_00265ec0_destroy_entity(b.slot, b.environment);
          return;
        }
        entity.bonemanSpeed1c4 = -entity.bonemanSpeed1c4;
      }
      const float step = b.ticks() * 0.125f;
      const float slowing = entity.verticalAcceleration48 * step;
      const float travelled = entity.bonemanSpeed1c4 * step - slowing * step * 0.5f;
      const float along = travelled * std::cos(entity.bonemanHeadPitch1b8);
      entity.bonemanSpeed1c4 -= slowing;
      push(entity, entity.facingRadians5c, along);
      entity.desiredDeltaY38 += travelled * std::sin(entity.bonemanHeadPitch1b8);
      entity.rotationX154 =
          orphen::ported::model::FUN_00216690_wrap_angle(entity.rotationX154 + along * 3.0f);
      if (!(entity.bonemanSpeed1c4 < 0.0f))
      {
        return;
      }
      const float left = planar(entity.bonemanGoal1a8[0] - entity.positionX20,
                                entity.bonemanGoal1a8[1] - entity.positionZ24);
      if (entity.bonemanReturning1d5 == 0)
      {
        entity.bonemanHeadPitch1b8 = std::atan2(entity.positionY28 - entity.bonemanGoal1a8[2], left);
        entity.bonemanReturning1d5 = 1;
        return;
      }
      if (b.owner().typeId00 == kBonemanType)
      {
        if (std::fabs(along) <= left)
        {
          return;
        }
        if (b.owner().state60 == 7)
        {
          b.hand_back();
        }
      }
      FUN_00265ec0_destroy_entity(b.slot, b.environment);
    }

    // State 3, FUN_002AD5D0. Nothing enters it. Its last half moves the bone,
    // calls FUN_0026BF38 -- a bare return -- and moves it back.
    void FUN_002ad5d0_slide(const Bone &b)
    {
      push(b.entity, b.entity.facingRadians5c, b.entity.bonemanSpeed1c4 * b.ticks());
      if ((b.entity.collisionFlags0c & 2u) != 0)
      {
        FUN_00265ec0_destroy_entity(b.slot, b.environment);
      }
    }

    // State 4, FUN_002AD6A0: dropping, and rolling as it goes.
    void FUN_002ad6a0_drop(const Bone &b)
    {
      OriginalEntity &entity = b.entity;
      if ((entity.collisionFlags0c & 1u) != 0)
      {
        entity.state60 = 6;
        return;
      }
      const float step = entity.bonemanSpeed1c4 * 0.5f * b.ticks();
      push(entity, entity.bonemanAim1bc, step);
      if (kDAT_00353e2c_slowest < entity.bonemanSpeed1c4)
      {
        entity.bonemanSpeed1c4 -= kDAT_00353e30_slowing;
      }
      b.roll_model(orphen::ported::model::FUN_00216690_wrap_angle(entity.bonemanGoalRoll1b4 +
                                                                  step * 4.0f));
    }

    // State 5, 0x002AD7F0: flying home. It moves its own position rather than
    // asking the physics to, unrolls, fades, and is spent when the arc is.
    void LAB_002ad7f0_fly_home(const Bone &b)
    {
      OriginalEntity &entity = b.entity;
      const float turn = FUN_0023a320_approach_angle(entity.bonemanGoalRoll1b4, 0.0f,
                                                     b.ticks() * kDAT_00353e34_unrollRate);
      if (turn != 0.0f)
      {
        b.roll_model(orphen::ported::model::FUN_00216690_wrap_angle(entity.bonemanGoalRoll1b4 + turn));
      }
      const float step = b.ticks() * 0.125f;
      const float slowing = entity.verticalAcceleration48 * step;
      const float travelled = entity.bonemanSpeed1c4 * step - slowing * step * 0.5f;
      const float along = travelled * std::cos(entity.bonemanPitch1c0);
      if (!(along > 0.0f))
      {
        if (b.environment.DAT_00355a9c_dust != nullptr)
        {
          b.environment.DAT_00355a9c_dust->FUN_00219af0_spawn_impact(
              entity.positionX20, entity.positionZ24, entity.positionY28, kDAT_00353e38_dustSize,
              entity.radius54, 0.0f, entity.radius54, 0x1E, 3, 5, 1, false, b.environment.random);
        }
        FUN_00265ec0_destroy_entity(b.slot, b.environment);
        return;
      }
      entity.positionX20 += along * std::cos(entity.facingRadians5c);
      entity.positionZ24 += along * std::sin(entity.facingRadians5c);
      entity.positionY28 += travelled * std::sin(entity.bonemanPitch1c0);
      entity.bonemanSpeed1c4 -= slowing;
      entity.fadeRamp62 = static_cast<std::uint16_t>(entity.fadeRamp62 - b.environment.frameTicks);
      const auto left = static_cast<std::int16_t>(entity.fadeRamp62);
      if (left < 0x80)
      {
        FUN_00265ec0_destroy_entity(b.slot, b.environment);
        return;
      }
      entity.fadeLevel134 = static_cast<std::uint8_t>(left / 32);
    }

    // State 6, FUN_002ADA28: on the floor. The second half reads the owner byte,
    // which a dropped bone never has, so it is the state 0 above that sends
    // them home; kept as it is written.
    void FUN_002ada28_lie(const Bone &b)
    {
      OriginalEntity &entity = b.entity;
      if (b.environment.eventFlag && b.environment.eventFlag(kFightOverFlag))
      {
        set_bits(entity.halfword04, 0x800);
        return;
      }
      if (b.owner().typeId00 == kBonemanType && b.owner().state60 == 9)
      {
        entity.fadeLevel134 = 0x7F;
        entity.state60 = 5;
        set_bits(entity.halfword04, 8);
        entity.bonemanSpeed1c4 = 0.0f;
        b.roll_model(kDAT_00353e3c_quarterTurn);
      }
    }
  } // namespace

  void FUN_002ac458_boneman_99(OriginalEntity &entity,
                               std::size_t slot,
                               const ActorEnvironment &environment,
                               ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr ||
        FUN_0023a068_freeze_gate(entity, environment.frameTicks))
    {
      return;
    }
    const Boneman b{entity, slot, environment, *environment.entityPool};
    if (!FUN_002ac5c8_action_check(b))
    {
      if (static_cast<std::int16_t>(entity.pendingDamageBe) != 0)
      {
        entity.staggerTimer12a =
            static_cast<std::uint16_t>(entity.staggerTimer12a - entity.pendingDamageBe);
        entity.facingRadians5c =
            entity.lastAttackerSlotCc >= 0
                ? FUN_0023a4b8_bearing(
                      entity, b.pool.slot(static_cast<std::size_t>(entity.lastAttackerSlotCc)))
                : orphen::ported::model::FUN_00216690_wrap_angle(entity.hitDirectionC4 +
                                                                 kDAT_00353e00_pi);
        if (entity.bonemanBones1ca[0] != 0)
        {
          // Hit while its head is out: the head is simply back on.
          FUN_00265ec0_destroy_entity(entity.bonemanBones1ca[0], environment);
          entity.bonemanBones1ca[0] = 0;
          FUN_00229ef0_set_scale(entity, entity.scale14c, environment.descriptors);
        }
        if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
        {
          entity.staggerTimer12a = 0;
          FUN_002ac7b8_fall_apart(b);
          FUN_00265ec0_destroy_entity(slot, environment);
          return;
        }
        FUN_00225bf0_set_state_and_animation(
            entity, 5, static_cast<std::uint16_t>((roll(environment) & 1u) | 0x0Cu));
        b.own().busy(true);
        entity.bonemanGoal1a8[0] = entity.positionX20;
        entity.bonemanGoal1a8[1] = entity.positionZ24;
        set_bits(entity.halfword04, 0x10);
        entity.hitFlagsC2 = 0;
        entity.pendingDamageBe = 0;
      }
      tick_1c8(entity, environment);
    }

    const std::uint16_t state = entity.state60;
    trace.recordStateDispatch(entity.typeId00, state,
                              environment.dispatchTable->stateHandler(
                                  kPTR_FUN_00326050_boneman99States, kBoneman99StateCount, state),
                              state < kBoneman99StateCount);
    switch (state)
    {
    case 0: FUN_002aca68_init(b); break;
    case 2: FUN_002acd30_wait(b); break;
    case 3: LAB_002acdc0_throw(b); break;
    case 4:
    case 8: FUN_002ad1c8_catch(b); break;
    case 5: // 0x002AD0C8: hurt
      if (b.clipEnded())
      {
        FUN_002ac698_choose(b, 6);
      }
      break;
    case 6: FUN_002ad0e8_return(b); break;
    case 9: FUN_002ad230_gather(b); break;
    default: break; // 1 and 7 are 0x002ACD28, a bare return
    }
  }

  void FUN_002ad308_boneman_bone(OriginalEntity &entity,
                                 std::size_t slot,
                                 const ActorEnvironment &environment,
                                 ActorTrace &trace)
  {
    if (environment.entityPool == nullptr || environment.dispatchTable == nullptr)
    {
      return;
    }
    // Called for its side effects: 0x002AD31C never looks at the answer, so a
    // frozen bone keeps moving.
    FUN_0023a068_freeze_gate(entity, environment.frameTicks);
    tick_1c8(entity, environment);
    const Bone b{entity, slot, environment, *environment.entityPool};
    const std::uint16_t state = entity.state60;
    trace.recordStateDispatch(entity.typeId00, state,
                              environment.dispatchTable->stateHandler(
                                  kPTR_LAB_00326078_bonemanBoneStates, kBonemanBoneStateCount, state),
                              state < kBonemanBoneStateCount);
    switch (state)
    {
    case 2: FUN_002ad378_thrown_head(b); break;
    case 3: FUN_002ad5d0_slide(b); break;
    case 4: FUN_002ad6a0_drop(b); break;
    case 5: LAB_002ad7f0_fly_home(b); break;
    case 6: FUN_002ada28_lie(b); break;
    default: break; // 0 and 1 are bare returns
    }
  }
} // namespace orphen::ported::entity
