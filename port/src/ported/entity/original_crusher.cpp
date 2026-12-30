#include "ported/entity/original_crusher.h"

#include "ported/entity/entity_pool.h"
#include "ported/entity/original_hit_test.h"
#include "ported/resource/hit_parameter_table.h"

#include <cmath>
#include <span>

namespace orphen::ported::entity
{
  namespace
  {
    constexpr float kDAT_00354640_landedRadius = 0.949999988079071f;
    constexpr float kDAT_00354644_climbPerTick = 0.0015999999595806003f;
    constexpr std::uint16_t kFUN_002d5a20_landCue = 0x25F;
    constexpr std::uint16_t kFUN_002d5a30_climbCue = 0x25C;
    constexpr std::int16_t kClimbCueTicks = 0x140;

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

    void playCue(const ActorEnvironment &environment, std::uint16_t cue, const OriginalEntity &entity)
    {
      if (environment.FUN_00267d38_playSound)
      {
        environment.FUN_00267d38_playSound(cue, entity);
      }
    }

    // State 1's hit, 0x002D1330..0x002D1390. Everyone it lands on is thrown
    // along its facing, loses their fall speed and reels for the time it rests.
    void strike(OriginalEntity &entity, std::size_t slot, const ActorEnvironment &environment)
    {
      const auto script = environment.iGpffffb0e8_sceneScript;
      const std::size_t record = entity.crusherRecord1a4;
      if (environment.hitTest == nullptr || environment.entityPool == nullptr || record == 0 ||
          record + 4 > script.size() ||
          FUN_002148a8_swept_hit_test(
              entity, slot,
              orphen::ported::resource::HitParameters::unpack(readWord(script, record)),
              *environment.hitTest) == 0 ||
          environment.hitTest->DAT_003151c8_hitList == nullptr)
      {
        return;
      }
      for (const std::uint16_t victimSlot : *environment.hitTest->DAT_003151c8_hitList)
      {
        if (victimSlot >= kEntitySlotCount)
        {
          break;
        }
        OriginalEntity &victim = environment.entityPool->slot(victimSlot);
        victim.hitDirectionC4 = entity.facingRadians5c;
        victim.verticalVelocity44 = 0.0f;
        victim.hitSourceC0 = static_cast<std::uint16_t>(entity.eventFlagId198 + 0xFu);
      }
    }
  } // namespace

  void FUN_002d1290_crusher(OriginalEntity &entity,
                            std::size_t slot,
                            const ActorEnvironment &environment)
  {
    // The result is not looked at, so hit-stop does not hold it still.
    FUN_0023a068_freeze_gate(entity, environment.frameTicks);
    const auto ticks = static_cast<std::int32_t>(environment.frameTicks);

    switch (entity.state60)
    {
    case 0:
    {
      if (environment.FUN_00227798_probe)
      {
        entity.groundHeight4c = environment
                                    .FUN_00227798_probe(entity.positionX20, entity.positionZ24,
                                                        entity.positionY28 - 1.0f)
                                    .height;
      }
      entity.state60 = 6;
      entity.scriptDword1a0 *= 32;
      entity.halfword04 = static_cast<std::uint16_t>((entity.halfword04 & 0xFFF7u) | 1u);
      entity.crusherHome1a8 = entity.positionY28;
      // FUN_0025bc08(0, 1): the second record of the script's table at +0x24.
      const auto script = environment.iGpffffb0e8_sceneScript;
      entity.crusherRecord1a4 = readWord(script, readWord(script, 0x24) + 4) + 4;
      break;
    }

    case 1:
      strike(entity, slot, environment);
      if ((entity.collisionFlags0c & 1u) != 0)
      {
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFFEu);
        entity.state60 = 2;
        entity.fadeRamp62 = static_cast<std::uint16_t>(entity.eventFlagId198 << 5);
        entity.radius54 = kDAT_00354640_landedRadius;
        FUN_00215e48_clear_hit_set(entity);
        playCue(environment, kFUN_002d5a20_landCue, entity);
        if (environment.entityPool != nullptr)
        {
          const OriginalEntity &lead = environment.entityPool->slot(0);
          const float dx = entity.positionX20 - lead.positionX20;
          const float dz = entity.positionZ24 - lead.positionZ24;
          const float distance = std::sqrt(dx * dx + dz * dz);
          // FUN_002d59a8 after the shake is the rumble, which has no motor here.
          if (distance < 5.0f && environment.FUN_0022dcf0_shake_camera)
          {
            environment.FUN_0022dcf0_shake_camera((5.0f - distance) / 250.0f, 1000);
          }
        }
      }
      break;

    case 2:
    case 4:
    {
      const auto left = static_cast<std::int16_t>(entity.fadeRamp62 - ticks);
      entity.fadeRamp62 = static_cast<std::uint16_t>(left);
      if (left < 1)
      {
        ++entity.state60;
        if (entity.state60 == 3)
        {
          entity.radius54 = entity.hitVolumeRadius11c;
          entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 8u);
          FUN_00215e48_clear_hit_set(entity);
          entity.fadeRamp62 = 0;
        }
      }
      break;
    }

    case 3:
      if (environment.entityPool != nullptr &&
          environment.entityPool->slot(0).interactTarget68 == static_cast<std::int32_t>(slot))
      {
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 1u);
      }
      if (entity.crusherHome1a8 <= entity.positionY28)
      {
        entity.state60 = 4;
        // Unlike the rest on the floor this is not turned into ticks, so the
        // script's 5 to 30 "frames" at the top are over in one.
        entity.fadeRamp62 = static_cast<std::uint16_t>(entity.scriptDword19c);
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFFEu);
      }
      else
      {
        entity.positionY28 += static_cast<float>(ticks) * kDAT_00354644_climbPerTick;
      }
      if (static_cast<std::int16_t>(entity.fadeRamp62) < kClimbCueTicks)
      {
        entity.fadeRamp62 = static_cast<std::uint16_t>(entity.fadeRamp62 + ticks);
      }
      else
      {
        playCue(environment, kFUN_002d5a30_climbCue, entity);
        entity.fadeRamp62 = 0;
      }
      break;

    case 5:
      entity.state60 = 1;
      entity.halfword04 = static_cast<std::uint16_t>((entity.halfword04 | 1u) & 0xFFF7u);
      break;

    case 6:
      entity.scriptDword1a0 -= ticks;
      if (entity.scriptDword1a0 < 1)
      {
        entity.state60 = 1;
      }
      break;

    default:
      break;
    }
  }

} // namespace orphen::ported::entity
