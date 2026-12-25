#include "ported/entity/original_leki.h"

#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/original_entity_sound.h"
#include "ported/model/psc3_skeleton.h"

#include <cmath>
#include <cstdint>

namespace orphen::ported::entity
{
  namespace
  {
    // 0x00352ABC..0x00352AD8, read out of SLUS_200.11.
    constexpr float kUGpffff8b4c_followDistance = 0.20000000298023224f;
    constexpr float kFGpffff8b50_side = 1.570796012878418f;
    constexpr float kFGpffff8b54_idleTurn = 0.005454152822494507f;
    constexpr float kDAT_00352ac8_arrived = 0.4000000059604645f;
    constexpr float kDAT_00352acc_bumpTurn = 0.5235986709594727f;
    constexpr float kDAT_00352ad0_trotTurn = 0.0027270764112472534f;
    constexpr float kDAT_00352ad4_speed = 216.00001525878906f;
    constexpr float kDAT_00352ad8_speedScale = 200000.0f;

    constexpr std::uint32_t kLekiFlag = 0x507;
    constexpr std::uint32_t kCleoInPartyFlag = 0x502;
    constexpr std::size_t kCleoClass = 1;
    constexpr std::size_t kLekiClass = 6;
    constexpr std::uint16_t kReaimTicks = 0x1E0;

    // The search half of FUN_0025ae30. It scans slots 10 up and falls back on the
    // lead, but a party member bound to type 0x37 is only found by the roster.
    std::size_t findCleo(const ActorEnvironment &environment)
    {
      const EntityPool &pool = *environment.entityPool;
      if (environment.eventFlag && environment.eventFlag(kCleoInPartyFlag))
      {
        const auto &slots = environment.DAT_00343692_partySlots;
        if (kCleoClass < slots.size() && slots[kCleoClass] < kEntitySlotCount)
        {
          return slots[kCleoClass];
        }
        return 0;
      }
      for (std::size_t slot = kFirstScriptSlot; slot < kEntitySlotCount; ++slot)
      {
        if (pool.status(slot) != SlotStatus::Free &&
            FUN_002298d0_character_class(pool.slot(slot).typeId00) == static_cast<int>(kCleoClass))
        {
          return slot;
        }
      }
      return 0;
    }

    void FUN_0025ae30_bind(OriginalEntity &entity, std::size_t slot, const ActorEnvironment &environment)
    {
      if (environment.eventFlag && environment.eventFlag(kLekiFlag))
      {
        FUN_00265ec0_destroy_entity(slot, environment);
        return;
      }
      const std::size_t cleoSlot = findCleo(environment);
      const OriginalEntity &cleo = environment.entityPool->slot(cleoSlot);
      if (environment.FUN_002663a0_setEventFlag)
      {
        environment.FUN_002663a0_setEventFlag(kLekiFlag);
      }
      if (environment.set_DAT_00343692_partySlot)
      {
        environment.set_DAT_00343692_partySlot(kLekiClass, static_cast<std::uint16_t>(slot));
      }
      entity.desiredHeight1ac = kUGpffff8b4c_followDistance;
      entity.followFormationAngle1bc =
          orphen::ported::model::FUN_00216690_wrap_angle(cleo.facingRadians5c + kFGpffff8b50_side);
      entity.class1Slot19c = static_cast<std::int16_t>(cleoSlot);
      entity.halfword04 = static_cast<std::uint16_t>((entity.halfword04 | 1u) & 0xFFF7u);
      entity.maxStepDown7c = cleo.maxStepDown7c;
      FUN_00225bf0_set_state_and_animation(entity, 2, 1);
    }

    void FUN_0025afc0_wait(OriginalEntity &entity, const OriginalEntity &cleo,
                           const ActorEnvironment &environment)
    {
      const float bearing = battle_enemy::FUN_0023a4b8_bearing(entity, cleo);
      if (battle_enemy::FUN_0023a4e8_distance(entity, cleo) > 1.0f)
      {
        FUN_00225bf0_set_state_and_animation(entity, 3, 0xE);
        entity.followBumpCount1c8 = 0;
        entity.desiredFacing1a8 = bearing;
        entity.fadeRamp62 = kReaimTicks;
        return;
      }
      entity.facingRadians5c += FUN_0023a320_approach_angle(
          entity.facingRadians5c, bearing,
          static_cast<float>(environment.frameTicks) * kFGpffff8b54_idleTurn);
    }

    void FUN_0025b060_trot(OriginalEntity &entity, const OriginalEntity &cleo,
                           const ActorEnvironment &environment)
    {
      const float ticks = static_cast<float>(environment.frameTicks);
      // The side is fixed when it binds. It does not turn with her.
      const float angle = entity.followFormationAngle1bc;
      const float goalX = cleo.positionX20 + entity.desiredHeight1ac * std::cos(angle);
      const float goalZ = cleo.positionZ24 + entity.desiredHeight1ac * std::sin(angle);
      const float deltaX = goalX - entity.positionX20;
      const float deltaZ = goalZ - entity.positionZ24;
      if (std::sqrt(deltaX * deltaX + deltaZ * deltaZ) < kDAT_00352ac8_arrived)
      {
        FUN_00225bf0_set_state_and_animation(entity, 2, 1);
        return;
      }

      if ((entity.collisionFlags0c & 0x62u) != 0)
      {
        entity.desiredFacing1a8 = orphen::ported::model::FUN_00216690_wrap_angle(
            entity.desiredFacing1a8 + kDAT_00352acc_bumpTurn);
        entity.followBumpCount1c8 = static_cast<std::int8_t>(entity.followBumpCount1c8 + 1);
        entity.fadeRamp62 = static_cast<std::uint16_t>(entity.fadeRamp62 + 0xA0);
        if (entity.followBumpCount1c8 < 5)
        {
          entity.fadeRamp62 = 0;
        }
        else if ((cleo.collisionFlags0c & 0x1000u) == 0 && environment.FUN_0023ae60_on_camera_axis &&
                 !environment.FUN_0023ae60_on_camera_axis(entity.positionX20, entity.positionZ24))
        {
          entity.positionX20 = goalX;
          entity.positionZ24 = goalZ;
          entity.positionY28 = cleo.groundHeight4c;
          entity.groundHeight4c = cleo.groundHeight4c;
          FUN_00225bf0_set_state_and_animation(entity, 2, 1);
          return;
        }
      }

      entity.facingRadians5c += FUN_0023a320_approach_angle(
          entity.facingRadians5c, entity.desiredFacing1a8, ticks * kDAT_00352ad0_trotTurn);
      entity.fadeRamp62 = static_cast<std::uint16_t>(entity.fadeRamp62 - environment.frameTicks);
      if (static_cast<std::int16_t>(entity.fadeRamp62) < 0)
      {
        entity.desiredFacing1a8 = std::atan2(deltaZ, deltaX);
        entity.fadeRamp62 = kReaimTicks;
      }
      const float step = (ticks * kDAT_00352ad4_speed) / kDAT_00352ad8_speedScale;
      entity.desiredDeltaX30 += step * std::cos(entity.facingRadians5c);
      entity.desiredDeltaZ34 += step * std::sin(entity.facingRadians5c);
    }
  } // namespace

  void FUN_0025ade0_leki_update(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment)
  {
    if (FUN_0023a068_freeze_gate(entity, environment.frameTicks) || environment.entityPool == nullptr)
    {
      return;
    }
    if (entity.state60 == 1)
    {
      FUN_0025ae30_bind(entity, slot, environment);
      return;
    }
    // A script that writes state 2 or 3 without state 1 first leaves the
    // original following a null pointer. There is nobody to follow here.
    if (entity.class1Slot19c < 0 || static_cast<std::size_t>(entity.class1Slot19c) >= kEntitySlotCount)
    {
      return;
    }
    const OriginalEntity &cleo =
        environment.entityPool->slot(static_cast<std::size_t>(entity.class1Slot19c));
    if (entity.state60 == 2)
    {
      FUN_0025afc0_wait(entity, cleo, environment);
    }
    else if (entity.state60 == 3)
    {
      FUN_0025b060_trot(entity, cleo, environment);
    }
  }
} // namespace orphen::ported::entity
