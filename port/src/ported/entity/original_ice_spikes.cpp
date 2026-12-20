#include "ported/entity/original_ice_spikes.h"

#include "ported/entity/entity_pool.h"
#include "ported/entity/original_dust_pool.h"
#include "ported/entity/original_hit_test.h"
#include "ported/model/psc3_skeleton.h"
#include "ported/resource/hit_parameter_table.h"

#include <array>
#include <cmath>

namespace orphen::ported::entity
{
  namespace
  {
    // The two breaks are one function compiled twice with its own constants, and
    // so are the two state 3s. What differs is here.
    struct SpikeConstants
    {
      float riseSpeed1a0;          // +0x1A0 at the break
      std::uint32_t spinRoll;      // the `divu` in front of both spin rates
      float spinDivisor;
      float fountainRadiusAdd;     // on top of +0x54
      float fountainHeightAdd;     // on top of +0x58
      float fountainFall;
      float fountainDrift;
      float fountainSize;
      float dustSize;
      std::uint8_t dustShape;
      float gravity;
      float shrink;
    };

    // 0x00352D44..0x00352D68.
    constexpr SpikeConstants kStanding66{
        0.0160000008f, 0x960, 10000.0f,       0.200000003f, 0.100000001f, 0.00499999989f,
        0.00400000019f, 0.0199999996f, 0.400000006f, 0, 0.000119999997f, 0.000624999986f};
    // 0x00352D6C..0x00352D90.
    constexpr SpikeConstants kHanging67{
        0.00400000019f, 0x320, 10000.0f,      0.200000003f, 0.100000001f, 0.00499999989f,
        0.00400000019f, 0.0199999996f, 0.400000006f, 1, 7.99999998e-05f, 0.00015625f};

    // `lui 0x46FA`, under (rand % 25 + 5).
    constexpr float kFlySpeedDivisor = 32000.0f;
    constexpr std::uint32_t kShardColour = 0x00AAD2EC;
    constexpr std::uint16_t kFUN_0026e750_breakCue = 0x26B;
    constexpr std::uint16_t kHitCooldownTicks = 0x1E0;

    constexpr std::size_t kBoneCount = 0x18;
    constexpr std::size_t kFirstShard = 2;
    constexpr std::size_t kLastShard = 0x14;
    constexpr int kShardCount = 0x13;

    using Pose = std::array<float, orphen::ported::model::kPoseFieldCount>;

    // What +0x19C points at: 0x424 bytes state 0 takes from the bump arena at
    // DAT_0035572C and zeroes. FUN_0020D8C0's order for the poses -- rotation
    // xyz, translation xyz, scale. The port keys it by pool slot.
    struct ShardWork
    {
      std::array<Pose, kBoneCount> pose000{};
      std::array<float, kBoneCount> heading2a0{};
      std::array<float, kBoneCount> spinX300{};
      std::array<float, kBoneCount> spinY360{};
      std::array<float, kBoneCount> speed3c0{};
    };

    ShardWork &shardWork(std::size_t slot)
    {
      static std::array<ShardWork, kEntitySlotCount> work;
      return work[slot];
    }

    std::uint32_t roll(const ActorEnvironment &environment)
    {
      return environment.random ? environment.random() : 0u;
    }

    // FUN_0026D9E0 and FUN_0026E0D0.
    void breakSpike(OriginalEntity &entity,
                    std::size_t slot,
                    const SpikeConstants &constants,
                    bool hanging,
                    const ActorEnvironment &environment)
    {
      entity.spikeRise1a0 = constants.riseSpeed1a0;
      entity.state60 = 3;
      entity.animationA0 = 3;
      entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 0x10u);

      ShardWork &work = shardWork(slot);
      for (std::size_t bone = 0; bone < kBoneCount; ++bone)
      {
        orphen::ported::psm2::Vec3 at{entity.positionX20, entity.positionZ24, entity.positionY28};
        if (environment.FUN_0020dc88_bone_point)
        {
          at = environment.FUN_0020dc88_bone_point(slot, bone, {});
        }
        // FUN_00305408 is atan2. Shard to centre, not the other way: the pieces
        // cross the middle of the cluster on their way out.
        work.heading2a0[bone] = std::atan2(entity.positionZ24 - at.y, entity.positionX20 - at.x);
        if (environment.FUN_0020da68_sample_bone_pose)
        {
          if (const auto pose =
                  environment.FUN_0020da68_sample_bone_pose(slot, bone, entity.animationA0))
          {
            work.pose000[bone] = *pose;
          }
        }
        work.spinX300[bone] =
            static_cast<float>(roll(environment) % constants.spinRoll) / constants.spinDivisor;
        work.spinY360[bone] =
            static_cast<float>(roll(environment) % constants.spinRoll) / constants.spinDivisor;
        work.speed3c0[bone] =
            static_cast<float>(roll(environment) % 0x19u + 5u) / kFlySpeedDivisor;
      }

      // Bit 4: the hit tests skip it from here on.
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
      // The original's `if (+0x60 != 3) FUN_00225BF0(1, 2)` cannot run: +0x60
      // was set to 3 above and nothing between writes it.

      if (environment.FUN_0021ed50_spawn_fountain)
      {
        // 0x0026DC18 adds the dust's size word to the ground height, one load
        // serving both calls.
        const float z = hanging ? entity.positionY28 + entity.hitVolumeOffset110[2]
                                : entity.groundHeight4c + constants.dustSize;
        environment.FUN_0021ed50_spawn_fountain(
            0.0f, constants.fountainFall, constants.fountainDrift,
            entity.radius54 + constants.fountainRadiusAdd,
            entity.height58 + constants.fountainHeightAdd, constants.fountainSize,
            entity.positionX20, entity.positionZ24, z, 400, 100, 0, 0, kShardColour);
      }
      if (environment.DAT_00355a9c_dust != nullptr)
      {
        const float z = hanging ? entity.positionY28 + entity.hitVolumeOffset110[2] * 0.5f
                                : entity.positionY28;
        environment.DAT_00355a9c_dust->FUN_00219af0_spawn_impact(
            entity.positionX20, entity.positionZ24, z, constants.dustSize, entity.radius54, 0.0f,
            entity.radius54, 0x3C, 0xF, 5, constants.dustShape, true, environment.random);
      }
      entity.pendingDamageBe = 0;
      if (environment.FUN_00267d38_playSound)
      {
        environment.FUN_00267d38_playSound(kFUN_0026e750_breakCue, entity);
      }
    }

    // State 0, 0x0026DCD0 and 0x0026E3C8.
    void armSpike(OriginalEntity &entity, std::size_t slot, bool hanging)
    {
      entity.halfword04 = static_cast<std::uint16_t>((entity.halfword04 | 1u) & 0xFFEFu);
      entity.descriptorFlags02 = static_cast<std::uint16_t>(entity.descriptorFlags02 | 0x2000u);
      entity.state60 = 2;
      if (hanging)
      {
        // `neg.s` of +0x120 into +0x118.
        entity.hitVolumeOffset110[2] = -entity.hitVolumeHeight120;
      }
      shardWork(slot) = ShardWork{};
    }

    // State 2, FUN_0026DD30 and 0x0026E430: the same instructions but for which
    // break they call.
    void sweepSpike(OriginalEntity &entity,
                    std::size_t slot,
                    const SpikeConstants &constants,
                    bool hanging,
                    const ActorEnvironment &environment)
    {
      if (static_cast<std::int16_t>(entity.fadeRamp62) > 0)
      {
        entity.fadeRamp62 = static_cast<std::uint16_t>(entity.fadeRamp62 - environment.frameTicks);
        return;
      }
      const auto script = environment.iGpffffb0e8_sceneScript;
      const std::size_t record = entity.eventFlagId198;
      if (environment.hitTest == nullptr || record + 4 > script.size())
      {
        return;
      }
      const std::uint32_t packed = static_cast<std::uint32_t>(script[record]) |
                                   (static_cast<std::uint32_t>(script[record + 1]) << 8) |
                                   (static_cast<std::uint32_t>(script[record + 2]) << 16) |
                                   (static_cast<std::uint32_t>(script[record + 3]) << 24);
      if (FUN_002148a8_swept_hit_test(entity, slot,
                                      orphen::ported::resource::HitParameters::unpack(packed),
                                      *environment.hitTest) == 0)
      {
        return;
      }
      FUN_00215e48_clear_hit_set(entity);
      entity.fadeRamp62 = kHitCooldownTicks;
      entity.staggerTimer12a = static_cast<std::uint16_t>(entity.staggerTimer12a - 1);
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        breakSpike(entity, slot, constants, hanging, environment);
      }
      // FUN_0023A4B8 over the first victim DAT_003151C8 names: the blow comes
      // from the spike, not from the way its model happens to face.
      const HitList *hitList = environment.hitTest->DAT_003151c8_hitList;
      if (hitList != nullptr && !hitList->empty() && hitList->front() < 0x100 &&
          environment.entityPool != nullptr)
      {
        OriginalEntity &victim = environment.entityPool->slot(hitList->front());
        victim.hitDirectionC4 = std::atan2(victim.positionZ24 - entity.positionZ24,
                                           victim.positionX20 - entity.positionX20);
      }
    }

    // State 3, FUN_0026DDF8 and 0x0026E4F8: nineteen shards fly, fall, spin and
    // shrink, and the entity goes once none is left.
    void flyShards(OriginalEntity &entity,
                   std::size_t slot,
                   const SpikeConstants &constants,
                   bool hanging,
                   const ActorEnvironment &environment)
    {
      ShardWork &work = shardWork(slot);
      const auto ticks = static_cast<float>(static_cast<std::int32_t>(environment.frameTicks));
      const float step = ticks * 0.125f;
      const float drop = step * constants.gravity;
      const float rise = entity.spikeRise1a0;
      const float climb = rise * step - drop * step * 0.5f;
      const float shrink = ticks * constants.shrink;

      const auto setBone = [&](std::size_t bone)
      {
        if (slot < environment.boneOverrides.size())
        {
          orphen::ported::model::FUN_0020d8c0_set_bone_override(environment.boneOverrides[slot],
                                                                bone, work.pose000[bone], 0);
        }
      };

      int finished = 0;
      for (std::size_t bone = kFirstShard; bone <= kLastShard; ++bone)
      {
        Pose &pose = work.pose000[bone];
        // Only the standing spike retires a shard that has fallen to its own
        // base; the hanging one's fall until they have shrunk away.
        if ((!hanging && !(pose[5] > 0.0f)) || !(pose[6] > 0.0f))
        {
          ++finished;
          continue;
        }
        const float travel = work.speed3c0[bone] * ticks;
        pose[0] = orphen::ported::model::FUN_00216690_wrap_angle(pose[0] + work.spinX300[bone]);
        pose[1] = orphen::ported::model::FUN_00216690_wrap_angle(pose[1] + work.spinY360[bone]);
        pose[3] += travel * std::cos(work.heading2a0[bone]);
        pose[4] += travel * std::sin(work.heading2a0[bone]);
        pose[5] += climb;
        pose[6] -= shrink;
        if (pose[6] < 0.0f)
        {
          pose[6] = 0.0f;
        }
        setBone(bone);
      }
      if (!hanging)
      {
        setBone(kLastShard + 1);
      }
      entity.spikeRise1a0 = rise - drop;
      if (finished == kShardCount)
      {
        FUN_00265ec0_destroy_entity(slot, environment);
      }
    }

    void runSpike(OriginalEntity &entity,
                  std::size_t slot,
                  const SpikeConstants &constants,
                  bool hanging,
                  const ActorEnvironment &environment)
    {
      // Both wrappers drop the gate's answer: a frozen spike keeps running.
      FUN_0023a068_freeze_gate(entity, environment.frameTicks);
      if (entity.pendingDamageBe != 0)
      {
        breakSpike(entity, slot, constants, hanging, environment);
      }
      switch (static_cast<std::int16_t>(entity.state60))
      {
      case 0:
        armSpike(entity, slot, hanging);
        break;
      case 2:
        sweepSpike(entity, slot, constants, hanging, environment);
        break;
      case 3:
        flyShards(entity, slot, constants, hanging, environment);
        break;
      default: // 1 is 0x0026DD28, `jr ra`; the tables end at 3
        break;
      }
    }
  } // namespace

  void FUN_0026d988_ice_spike(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment)
  {
    runSpike(entity, slot, kStanding66, false, environment);
  }

  void FUN_0026e078_hanging_ice_spike(OriginalEntity &entity,
                                      std::size_t slot,
                                      const ActorEnvironment &environment)
  {
    runSpike(entity, slot, kHanging67, true, environment);
  }

} // namespace orphen::ported::entity
