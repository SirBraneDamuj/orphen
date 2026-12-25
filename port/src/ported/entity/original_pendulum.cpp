#include "ported/entity/original_pendulum.h"

#include "ported/entity/entity_pool.h"
#include "ported/entity/original_hit_test.h"
#include "ported/model/psc3_skeleton.h"
#include "ported/resource/hit_parameter_table.h"

#include <cmath>
#include <span>

namespace orphen::ported::entity
{
  namespace
  {
    using orphen::ported::model::FUN_00216690_wrap_angle;

    constexpr float kDAT_0035462c_scale = 100000.0f;
    constexpr float kDAT_00354634_bottom = 0.08726644515991211f; // five degrees
    constexpr float kDAT_00354638_quarterTurn = 1.570796012878418f;
    constexpr std::uint16_t kFUN_002d5a40_whooshCue = 0x24E;
    constexpr std::int8_t kHitCooldownFrames = 0xF;

    std::uint32_t readWord(std::span<const std::uint8_t> blob, std::size_t at)
    {
      if (at + 4 > blob.size())
      {
        return 0;
      }
      return static_cast<std::uint32_t>(blob[at]) |
             (static_cast<std::uint32_t>(blob[at + 1]) << 8) |
             (static_cast<std::uint32_t>(blob[at + 2]) << 16) |
             (static_cast<std::uint32_t>(blob[at + 3]) << 24);
    }

    // The hit, 0x002D11C0..0x002D1268.
    void strike(OriginalEntity &entity, std::size_t slot, const ActorEnvironment &environment)
    {
      const auto script = environment.iGpffffb0e8_sceneScript;
      const std::size_t record = entity.pendulumRecord1b8;
      if (environment.hitTest == nullptr || record == 0 || record + 4 > script.size() ||
          FUN_002148a8_swept_hit_test(
              entity, slot,
              orphen::ported::resource::HitParameters::unpack(readWord(script, record)),
              *environment.hitTest) == 0)
      {
        return;
      }
      FUN_00215e48_clear_hit_set(entity);
      entity.freezeTimerBd = 0;
      entity.pendulumCooldown1cc = kHitCooldownFrames;

      const HitList *hitList = environment.hitTest->DAT_003151c8_hitList;
      if (hitList == nullptr || hitList->empty() || hitList->front() >= 0x100 ||
          environment.entityPool == nullptr)
      {
        return;
      }
      // The first victim is thrown square to the blade, the way it is swinging.
      // FUN_002d59b0, the rumble when that is the lead, has no motor here.
      OriginalEntity &victim = environment.entityPool->slot(hitList->front());
      victim.hitDirectionC4 = FUN_00216690_wrap_angle(
          entity.pendulumSpeed1c0 > 0.0f ? entity.facingRadians5c - kDAT_00354638_quarterTurn
                                         : entity.facingRadians5c + kDAT_00354638_quarterTurn);
    }
  } // namespace

  void FUN_002d1050_pendulum(OriginalEntity &entity,
                             std::size_t slot,
                             const ActorEnvironment &environment)
  {
    if (entity.spawnParam94 == 0)
    {
      entity.spawnParam94 = 1;
      entity.pendulumLimit1bc =
          static_cast<float>(static_cast<std::int32_t>(entity.eventFlagId198)) / kDAT_0035462c_scale;
      entity.pendulumPull1c4 = static_cast<float>(entity.scriptDword19c) / kDAT_0035462c_scale;
      entity.pendulumSpeed1c0 = entity.pendulumLimit1bc;
      // FUN_0025bc08(0, 0): the first record of the script's table at +0x24.
      const auto script = environment.iGpffffb0e8_sceneScript;
      entity.pendulumRecord1b8 = readWord(script, readWord(script, 0x24) + 4);
      entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 0x80);
    }

    // Pulled back toward hanging straight; a step that would pass the top speed
    // is not taken.
    const float pull = entity.pendulumPull1c4 *
                       static_cast<float>(static_cast<std::int32_t>(environment.frameTicks)) * 0.03125f;
    const float step = entity.rotationY158 > 0.0f ? -pull : pull;
    float speed = entity.pendulumSpeed1c0 + step;
    if (entity.pendulumLimit1bc < std::fabs(speed))
    {
      speed -= step;
    }
    const float roll = FUN_00216690_wrap_angle(entity.rotationY158 + speed);
    entity.pendulumSpeed1c0 = speed;
    entity.rotationY158 = roll;

    if (std::fabs(roll) < kDAT_00354634_bottom && entity.pendulumLastSide1c8 * roll >= 0.0f)
    {
      if (environment.FUN_00267d38_playSound)
      {
        environment.FUN_00267d38_playSound(kFUN_002d5a40_whooshCue, entity);
      }
      entity.pendulumLastSide1c8 = roll;
    }

    if (entity.pendulumCooldown1cc != 0)
    {
      --entity.pendulumCooldown1cc;
      return;
    }
    strike(entity, slot, environment);
  }

} // namespace orphen::ported::entity
