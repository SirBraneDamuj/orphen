#include "ported/entity/original_dart.h"

#include "ported/entity/entity_pool.h"
#include "ported/entity/original_enemy_attack.h"
#include "ported/entity/original_hit_test.h"
#include "ported/model/psc3_skeleton.h"
#include "ported/resource/hit_parameter_table.h"

#include <array>
#include <cmath>
#include <span>

namespace orphen::ported::entity
{
  namespace
  {
    using orphen::ported::model::FUN_00216690_wrap_angle;

    constexpr float kDAT_00354648_gravity = 4.999999873689376e-06f;
    constexpr float kDAT_0035464c_speed = 0.017999999225139618f;
    constexpr float kDAT_00354650_halfX = 0.05000000074505806f;
    constexpr float kHalfZ = 0.25f;
    constexpr float kDAT_00354654_halfHeight = 0.10000000149011612f;
    constexpr float kDAT_00354658_spinPerTick = 0.019999999552965164f;
    constexpr float kDAT_0035465c_slowest = 0.0010000000474974513f;
    constexpr float kDAT_00354660_slowPerFrame = 9.999999747378752e-05f;
    constexpr float kDAT_00354664_dropPerFrame = 0.004999999888241291f;
    constexpr std::uint16_t kFUN_002d5a00_breakCue = 0x26A;
    // +0x0C: a wall, a body on either axis, or something under or over it.
    constexpr std::uint32_t kContactBits = 0x266;
    constexpr std::uint32_t kBodyBits = 0x60;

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

    // 0x002D172C..0x002D17A0: stopped by a body the box test did not catch.
    void meetBody(OriginalEntity &entity,
                  std::size_t slot,
                  const orphen::ported::resource::HitParameters &parameters,
                  const ActorEnvironment &environment)
    {
      if ((entity.collisionFlags0c & kBodyBits) == 0 || environment.entityPool == nullptr ||
          entity.blockedBy64 < 0 ||
          static_cast<std::size_t>(entity.blockedBy64) >= environment.entityPool->slotCount())
      {
        return;
      }
      const auto otherSlot = static_cast<std::size_t>(entity.blockedBy64);
      OriginalEntity &other = environment.entityPool->slot(otherSlot);
      if (otherSlot == 0 && !environment.cGpffffb6d0_deathLatch && (other.halfword04 & 0x10u) == 0)
      {
        other.hitDirectionC4 = entity.facingRadians5c;
        FUN_00216128_direct_hit(entity, slot, other, parameters, environment);
      }
      else if (other.typeId00 == entity.typeId00)
      {
        FUN_00265ec0_destroy_entity(otherSlot, environment);
      }
    }
  } // namespace

  void FUN_002d1570_dart(OriginalEntity &entity,
                         std::size_t slot,
                         const ActorEnvironment &environment)
  {
    // The result is not looked at, so hit-stop does not hold it still.
    FUN_0023a068_freeze_gate(entity, environment.frameTicks);
    const auto script = environment.iGpffffb0e8_sceneScript;

    if (entity.spawnParam94 == 0)
    {
      entity.spawnParam94 = 1;
      entity.descriptorFlags02 = 0x2000;
      entity.previousPoseColumnAe = static_cast<std::uint16_t>(entity.animationA0);
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFF7u);
      // FUN_0025bc08(0, 2): the third record of the script's table at +0x24.
      entity.dartRecord1ac = readWord(script, readWord(script, 0x24) + 4) + 8;
      const std::uint32_t wait =
          environment.random ? environment.random() & 3u : 0u;
      entity.fadeRamp62 = static_cast<std::uint16_t>((wait * 30u + 60u) * 32u);
      // Meant to vary the fall, but `random % 10 / 1000000` is integer division
      // and always 0. The draw is still taken.
      if (environment.random)
      {
        environment.random();
      }
      entity.verticalAcceleration48 = kDAT_00354648_gravity;
      entity.dartSpeed1a8 = kDAT_0035464c_speed;
    }

    const auto parameters =
        orphen::ported::resource::HitParameters::unpack(readWord(script, entity.dartRecord1ac));
    // The box does not turn with the dart: it is always long in Z.
    const std::array<float, 6> box{entity.positionX20 - kDAT_00354650_halfX,
                                   entity.positionX20 + kDAT_00354650_halfX,
                                   entity.positionZ24 - kHalfZ,
                                   entity.positionZ24 + kHalfZ,
                                   entity.positionY28 - kDAT_00354654_halfHeight,
                                   entity.positionY28 + kDAT_00354654_halfHeight};
    const bool hit =
        environment.hitTest != nullptr &&
        FUN_00215ac8_box_hit_test(entity, slot, box, parameters, *environment.hitTest) != 0;

    if (!hit && entity.pendingDamageBe == 0 && (entity.collisionFlags0c & kContactBits) == 0)
    {
      const float ticks = static_cast<float>(environment.frameTicks);
      const float step = entity.dartSpeed1a8 * 0.25f * ticks;
      entity.desiredDeltaX30 += step * std::cos(entity.facingRadians5c);
      entity.desiredDeltaZ34 += step * std::sin(entity.facingRadians5c);
      entity.rotationY158 =
          FUN_00216690_wrap_angle(entity.rotationY158 + ticks * kDAT_00354658_spinPerTick);
      if (static_cast<std::int16_t>(entity.fadeRamp62) > 0)
      {
        entity.fadeRamp62 = static_cast<std::uint16_t>(entity.fadeRamp62 - environment.frameTicks);
      }
      else if (kDAT_0035465c_slowest < entity.dartSpeed1a8)
      {
        entity.dartSpeed1a8 -= kDAT_00354660_slowPerFrame;
        entity.desiredDeltaY38 -= kDAT_00354664_dropPerFrame;
      }
      return;
    }

    // FUN_002206a8 sizes the burst from +0xBE, so this is four hits' worth.
    entity.pendingDamageBe = 4;
    if (environment.hitTest != nullptr && environment.hitTest->FUN_002206a8_spawn_hit_sparks)
    {
      environment.hitTest->FUN_002206a8_spawn_hit_sparks(entity, 0);
    }
    if (!hit)
    {
      meetBody(entity, slot, parameters, environment);
    }
    // The original plays the cue after freeing the slot, from a pointer that
    // still reads the old position. Here the slot is wiped, so it goes first.
    if (environment.FUN_00267d38_playSound)
    {
      environment.FUN_00267d38_playSound(kFUN_002d5a00_breakCue, entity);
    }
    FUN_00265ec0_destroy_entity(slot, environment);
  }

} // namespace orphen::ported::entity
