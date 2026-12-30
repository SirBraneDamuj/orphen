#include "ported/entity/original_element_object.h"

#include "ported/battle/battle_tables.h"
#include "ported/entity/original_hit_test.h"

#include <cmath>

namespace orphen::ported::entity
{
  namespace
  {
    // DAT_00354B74. The same 0.08 the billboard pass scales +0x133 by; see
    // original_entity.h.
    constexpr float kDAT_00354b74_depthBiasUnit = 0.07999999821186066f;

    // FUN_0030BD20, the EE's float-to-int truncation.
    int FUN_0030bd20_trunc(float value) { return static_cast<int>(value); }

    // The lamp's constants, all read out of SLUS_200.11.
    constexpr float kDAT_00352724_droppedBody = 0.00999999977648258f;    // 0x3C23D70A
    constexpr float kDAT_00352728_dropNudge = 0.0010000000474974513f;    // 0x3A83126F
    constexpr float kDAT_0035272c_burstScale = 0.699999988079071f;       // 0x3F333333
    constexpr float kDAT_00352730_twoPi = 6.283184051513672f;            // 0x40C90FD8
    constexpr float kFlameScale = 2.0f;                                  // lui 0x4000
    // DAT_00354F88, FUN_002484D0's only reader and nothing writes it: element
    // 0, +10% power, reaction 0.
    constexpr std::uint32_t kDAT_00354f88_burnHit = 0x000A0001u;
    constexpr std::int32_t kBurnFrames = 0x4B0; // the lamp's and the brazier's
    constexpr float kUGpffff87c4_brazierBody = 0.30000001192092896f;
    constexpr std::int16_t kFlameType = 0x47;
    constexpr std::int16_t kBurstType = 0x122;

    constexpr std::int8_t kPhaseFalling = 100; // 'd'
    constexpr std::int8_t kPhaseLanded = 101;  // 'e'
    constexpr std::int8_t kPhaseBurning = 102; // 'f'

    // FUN_002484D0:96-127, the ring of flames. Returns false when the pool
    // ran out, which in the original is a `return` out of the whole function.
    bool spawnFlames(OriginalEntity &lamp,
                     std::size_t lampSlot,
                     const ActorEnvironment &environment,
                     std::array<std::uint8_t, 10> *slots = nullptr)
    {
      if (environment.entityPool == nullptr || environment.descriptors == nullptr)
      {
        return false;
      }
      EntityPool &pool = *environment.entityPool;
      for (int flame = 0; flame < 10; ++flame)
      {
        // `divu`, not `div`: Ghidra prints the two remainders as signed and
        // casts the second through uint, but both are unsigned, so the angle
        // is one of 36 ten-degree steps and the reach 0.50..0.79.
        const std::uint32_t angleRoll = environment.random ? environment.random() : 0u;
        const std::uint32_t degrees = (angleRoll % 0x24u) * 10u;
        const float angle = (static_cast<float>(static_cast<std::int32_t>(degrees)) * kDAT_00352730_twoPi) / 360.0f;
        const std::uint32_t reachRoll = environment.random ? environment.random() : 0u;
        const float reach = static_cast<float>(static_cast<std::int32_t>(reachRoll % 0x1Eu)) / 100.0f + 0.5f;
        // FUN_00305130 is cosf, FUN_00305218 sinf.
        const float x = lamp.positionX20 + reach * std::cos(angle);
        const float y = lamp.positionZ24 + reach * std::sin(angle);
        const float height = lamp.positionY28;

        // FUN_002D6C68: FUN_00265E28 plus a diagnostic when the pool is full.
        const std::size_t spawned = pool.FUN_00265e28_allocate_and_initialize(kFlameType, *environment.descriptors);
        if (spawned >= kEntitySlotCount)
        {
          return false;
        }
        if (slots != nullptr)
        {
          // The brazier's copy of this ring keeps the ten slots.
          (*slots)[static_cast<std::size_t>(flame)] = static_cast<std::uint8_t>(spawned);
        }
        auto &piece = pool.slot(spawned);
        piece.scale14c = kFlameScale;
        piece.scaleZ150 = kFlameScale;
        piece.positionX20 = x;
        piece.halfword04 = static_cast<std::uint16_t>((piece.halfword04 & 0xFFF7u) | 0x10u);
        piece.descriptorFlags02 = static_cast<std::uint16_t>((piece.descriptorFlags02 & 0xFFF7u) | 0x1000u);
        piece.positionZ24 = y;
        // +0x198 is the lamp's address in the original; LAB_002D05C0 reads its
        // type through it.
        piece.breakParent198 = static_cast<std::int16_t>(lampSlot);
        piece.facingRadians5c = angle;
        piece.positionY28 = height;
      }
      return true;
    }
  } // namespace

  std::int32_t FUN_002d6ce0_spawn_burst(float scaleX,
                                        float scaleZ,
                                        std::uint16_t animation,
                                        float x,
                                        float y,
                                        float z,
                                        const ActorEnvironment &environment)
  {
    if (environment.entityPool == nullptr || environment.descriptors == nullptr)
    {
      return -1;
    }
    EntityPool &pool = *environment.entityPool;
    const std::size_t spawned = pool.FUN_00265e28_allocate_and_initialize(kBurstType, *environment.descriptors);
    if (spawned >= kEntitySlotCount)
    {
      return -1;
    }
    auto &burst = pool.slot(spawned);
    burst.scale14c = scaleX;
    burst.scaleZ150 = scaleZ;
    burst.animationA0 = animation;
    burst.positionX20 = x;
    burst.halfword08 = static_cast<std::uint16_t>(burst.halfword08 | 0x4040u);
    burst.positionZ24 = y;
    burst.positionY28 = z;
    burst.groundHeight4c = z;
    burst.previousGroundHeight50 = z;
    // FUN_00225740(+0x164, -1) resets every animation channel of the new
    // entity's model; a slot fresh out of FUN_00265E28 has nothing to reset.
    return static_cast<std::int32_t>(spawned);
  }

  void LAB_00239f80_burst(OriginalEntity &entity,
                          std::size_t slot,
                          const ActorEnvironment &environment)
  {
    if (static_cast<std::int8_t>(entity.spawnParam94) == 0)
    {
      entity.spawnParam94 = static_cast<std::uint8_t>(entity.spawnParam94 + 1);
    }
    if ((entity.flags06 & 1u) != 0)
    {
      FUN_00265ec0_destroy_entity(slot, environment);
    }
  }

  void FUN_002f11c8_lamp(OriginalEntity &lamp,
                         std::size_t slot,
                         const ActorEnvironment &environment)
  {
    // 0x002F11C8: the type's own two bits, then the tail call.
    lamp.descriptorFlags02 = static_cast<std::uint16_t>(lamp.descriptorFlags02 & 0xFE7Fu);

    // FUN_002484D0:26-41.
    if (static_cast<std::int8_t>(lamp.spawnParam94) == 1)
    {
      lamp.halfword04 = static_cast<std::uint16_t>(lamp.halfword04 & 0xFFEFu);
    }
    if (static_cast<std::int8_t>(lamp.spawnParam94) == 0)
    {
      lamp.pendingDamageBe = 0;
      lamp.fadeRamp62 = 0;
      lamp.halfword04 = static_cast<std::uint16_t>(lamp.halfword04 & 0xFFEFu);
      lamp.spawnParam94 = 1;
    }
    if (lamp.freezeTimerBd != 0)
    {
      lamp.freezeTimerBd = 0;
    }
    if ((lamp.descriptorFlags02 & 0x1000u) == 0)
    {
      lamp.descriptorFlags02 = static_cast<std::uint16_t>(lamp.descriptorFlags02 | 8u);
    }
    lamp.hitVolumeHeight120 = 1.0f;
    lamp.radius54 = 1.0f;
    lamp.height58 = 1.0f;
    lamp.hitVolumeRadius11c = 1.0f;

    // :128-142. Struck: let go.
    if (lamp.pendingDamageBe != 0)
    {
      lamp.pendingDamageBe = 0;
      lamp.staggerTimer12a = 0;
      lamp.descriptorFlags02 = static_cast<std::uint16_t>((lamp.descriptorFlags02 & 0xFFF7u) | 0x1000u);
      lamp.halfword04 = static_cast<std::uint16_t>((lamp.halfword04 & 0xFFF7u) | 0x10u);
      lamp.desiredDeltaY38 = kDAT_00352728_dropNudge;
      lamp.hitVolumeRadius11c = kDAT_00352724_droppedBody;
      // A bare store, not FUN_00225BC8.
      lamp.animationA0 = 4;
      lamp.spawnParam94 = static_cast<std::uint8_t>(kPhaseFalling);
      lamp.desiredDeltaX30 = kDAT_00352728_dropNudge;
      lamp.radius54 = kDAT_00352724_droppedBody;
      lamp.height58 = kDAT_00352724_droppedBody;
      FUN_00215e48_clear_hit_set(lamp);
      return;
    }

    // :47-58. Falling, until FUN_002262C0 reports ground under it.
    if (static_cast<std::int8_t>(lamp.spawnParam94) == kPhaseFalling)
    {
      if ((lamp.collisionFlags0c & 4u) != 0)
      {
        lamp.fadeRamp62 = static_cast<std::uint16_t>(orphen::ported::battle::FUN_00248e48_arm_timer(kBurnFrames));
        lamp.spawnParam94 = static_cast<std::uint8_t>(kPhaseLanded);
      }
      lamp.attackPower12c = 1;
      lamp.defence12e = 0;
      return;
    }

    // :61-93. Burning.
    if (static_cast<std::int8_t>(lamp.spawnParam94) >= kPhaseBurning)
    {
      if ((lamp.flags06 & 1u) != 0)
      {
        FUN_00215e48_clear_hit_set(lamp);
      }
      if (environment.hitTest != nullptr)
      {
        const auto parameters = orphen::ported::resource::HitParameters::unpack(kDAT_00354f88_burnHit);
        const std::int8_t contacts = FUN_002148a8_swept_hit_test(lamp, slot, parameters, *environment.hitTest);
        // A burst on the first slot DAT_003151C8 names, and only the first.
        if (contacts != 0 && environment.hitTest->DAT_003151c8_hitList != nullptr &&
            environment.entityPool != nullptr)
        {
          const auto &hitList = *environment.hitTest->DAT_003151c8_hitList;
          for (std::size_t index = 0; index < hitList.size() && index < 0x100; ++index)
          {
            if (static_cast<std::int16_t>(hitList[index]) >= 0)
            {
              const auto &victim = environment.entityPool->slot(hitList[index]);
              FUN_002d6ce0_spawn_burst(kDAT_0035272c_burstScale, kDAT_0035272c_burstScale, 1,
                                       victim.positionX20, victim.positionZ24, victim.positionY28,
                                       environment);
              break;
            }
          }
        }
      }
      if (lamp.fadeRamp62 != 0)
      {
        lamp.fadeRamp62 = orphen::ported::battle::FUN_00248e58_step_timer(
            lamp.fadeRamp62, static_cast<std::uint16_t>(environment.frameTicks));
        if (lamp.fadeRamp62 == 0)
        {
          FUN_00265ec0_destroy_entity(slot, environment);
          return;
        }
      }
    }

    // :94-127. Landed: light the ring, once.
    if (static_cast<std::int8_t>(lamp.spawnParam94) == kPhaseLanded)
    {
      lamp.spawnParam94 = static_cast<std::uint8_t>(kPhaseBurning);
      spawnFlames(lamp, slot, environment);
    }
  }

  void FUN_00248888_brazier(OriginalEntity &brazier,
                            std::size_t slot,
                            const ActorEnvironment &environment)
  {
    // 0x002F11B0.
    brazier.descriptorFlags02 = static_cast<std::uint16_t>(brazier.descriptorFlags02 & 0xFE7Fu);
    if (environment.entityPool == nullptr)
    {
      return;
    }
    EntityPool &pool = *environment.entityPool;
    if (brazier.spawnParam94 == 0)
    {
      brazier.pendingDamageBe = 0;
      brazier.fadeRamp62 = 0;
      brazier.spawnParam94 = 1;
      brazier.brazierFlames19a.fill(0);
    }
    brazier.freezeTimerBd = 0;
    brazier.descriptorFlags02 = static_cast<std::uint16_t>(brazier.descriptorFlags02 | 8u);
    brazier.halfword04 = static_cast<std::uint16_t>(brazier.halfword04 & 0xFFEFu);
    brazier.hitVolumeRadius11c = kUGpffff87c4_brazierBody;
    brazier.staggerTimer12a = 1;
    brazier.radius54 = kUGpffff87c4_brazierBody;
    brazier.height58 = kUGpffff87c4_brazierBody;
    brazier.hitVolumeHeight120 = 1.0f;

    const auto light = [&]() {
      if (environment.iGpffffb5c8_lure != nullptr)
      {
        *environment.iGpffffb5c8_lure = static_cast<std::int32_t>(slot);
      }
      brazier.fadeRamp62 =
          static_cast<std::uint16_t>(orphen::ported::battle::FUN_00248e48_arm_timer(kBurnFrames));
      brazier.pendingDamageBe = 0;
    };
    // FUN_00266098.
    const auto releaseLight = [&]() {
      if (brazier.lightSlot195 >= 0 && environment.DAT_00343888_lights != nullptr)
      {
        environment.DAT_00343888_lights->slot(static_cast<std::uint32_t>(brazier.lightSlot195)).radius = 0.0f;
        brazier.lightSlot195 = -1;
      }
    };

    if (brazier.fadeRamp62 == 0)
    {
      if (brazier.pendingDamageBe != 0)
      {
        light();
        brazier.scaleZ150 = 1.0f;
        brazier.halfword08 = static_cast<std::uint16_t>(brazier.halfword08 & 0xFFFEu);
        spawnFlames(brazier, slot, environment, &brazier.brazierFlames19a);
      }
    }
    else
    {
      brazier.fadeRamp62 = orphen::ported::battle::FUN_00248e58_step_timer(
          brazier.fadeRamp62, static_cast<std::uint16_t>(environment.frameTicks));
      if (brazier.fadeRamp62 == 0)
      {
        if (environment.iGpffffb5c8_lure != nullptr &&
            *environment.iGpffffb5c8_lure == static_cast<std::int32_t>(slot))
        {
          *environment.iGpffffb5c8_lure = -1;
        }
        for (std::uint8_t &flame : brazier.brazierFlames19a)
        {
          if (flame != 0)
          {
            FUN_00265ec0_destroy_entity(flame, environment);
            flame = 0;
          }
        }
        brazier.halfword08 = static_cast<std::uint16_t>(brazier.halfword08 | 1u);
      }
    }
    if (brazier.fadeRamp62 == 0)
    {
      releaseLight();
      return;
    }
    if (brazier.pendingDamageBe != 0)
    {
      light();
    }

    const std::uint32_t left = (static_cast<std::uint32_t>(brazier.fadeRamp62) * 100u) / 0xF00u;
    brazier.scaleZ150 = static_cast<float>(left) / 1000.0f;
    brazier.scale14c = static_cast<float>(left) / 1000.0f;
    const float twice = static_cast<float>(left << 1) / 1000.0f;
    if (auto *lights = environment.DAT_00343888_lights)
    {
      if (brazier.lightSlot195 < 0)
      {
        // FUN_0023EB20: from slot 3 up, then from 0.
        std::int32_t found = lights->FUN_00266008_allocateFromThree();
        if (found < 0)
        {
          found = lights->FUN_00266050_allocateFromZero();
        }
        brazier.lightSlot195 = static_cast<std::int8_t>(found);
        if (found >= 0)
        {
          auto &lamp = lights->slot(static_cast<std::uint32_t>(found));
          if (found != 0)
          {
            lamp.alpha = 1;
          }
          lamp.red = 0xB4;
          lamp.green = 0;
          lamp.blue = 0;
          lamp.x = brazier.positionX20;
          lamp.y = brazier.positionZ24;
          lamp.z = brazier.positionY28;
        }
      }
      if (brazier.lightSlot195 >= 0)
      {
        const auto index = static_cast<std::uint32_t>(brazier.lightSlot195);
        lights->slot(index).radius = twice;
        lights->noteRadius(index, twice);
      }
    }
    for (const std::uint8_t flame : brazier.brazierFlames19a)
    {
      if (flame != 0)
      {
        pool.slot(flame).scale14c = twice;
        pool.slot(flame).scaleZ150 = twice;
      }
    }
  }

  bool FUN_002f0608_element_object(OriginalEntity &entity,
                                   const orphen::ported::resource::StatRecord &record,
                                   ElementDamageTable &damage)
  {
    // :10. Cleared before the kind test, so even a non-element placement loses
    // these two bits on the way through.
    entity.descriptorFlags02 = static_cast<std::uint16_t>(entity.descriptorFlags02 & 0xFE7Fu);

    // :12-14. The row's +0x27 read as a *signed* char. 0 is "not one of these",
    // and the two explicit tests for 0x0E and 0x0F are already covered by
    // `> 9`; they are kept because the original keeps them.
    const auto kind = static_cast<std::int8_t>(record.tail18[0x0F]);
    if (kind == 0 || kind > 9 || kind == 0x0E || kind == 0x0F)
    {
      return false;
    }

    // :17. FUN_00267E78(entity + 0x198, 0x40) clears +0x198..+0x1D7. At the one
    // call site the entity was built by FUN_00229C40 a few lines earlier and
    // nothing has written that range, so the clear has nothing to do; the port
    // models those bytes as half a dozen per-behaviour readings rather than one
    // buffer, and zeroing them all here would mean picking a reading.
    entity.elementOriginalType19e = entity.typeId00;
    // The model does **not** follow the retype. FUN_00229C40 bound it at spawn
    // into +0x15C/+0x160 off the placement's own type, and FUN_002F0608 rewrites
    // only +0x00 -- so a Darkness Element keeps the 0x37C prop it was placed as.
    // Without this the port re-resolves the model from the live type every
    // frame and draws 0x72, which is a party character: the element came out as
    // a second Orphen standing in the arena.
    entity.modelTypeId15c = entity.typeId00;
    const auto typeId = static_cast<std::int16_t>(kind + 0x6B);
    entity.typeId00 = typeId;

    // :22-45. The damage row, keyed by the *new* type id.
    const std::size_t row = static_cast<std::uint16_t>(typeId) < ElementDamageTable::kRowCount
                                ? static_cast<std::size_t>(static_cast<std::uint16_t>(typeId))
                                : 0u;
    std::uint32_t elementIndex = 0;
    if (record.tail18[0] == 0)
    {
      // Walk +0x19 upward for the first non-zero entry; the index that lands on
      // it is the element, and the byte is the power. The walk is allowed to run
      // one past the elemental block and read the kind byte itself at index 15,
      // which is the original's own bound.
      std::uint32_t at = 0;
      const std::uint8_t *found = nullptr;
      while (true)
      {
        elementIndex = at + 1;
        if (elementIndex > 0xF)
        {
          break;
        }
        const std::uint8_t *candidate = &record.tail18[1 + at];
        at = elementIndex;
        if (*candidate != 0)
        {
          found = candidate;
          break;
        }
      }
      if (found != nullptr)
      {
        damage.rows[row].power = *found;
        damage.rows[row].byte03 = record.byte08;
        damage.rows[row].elementMask = static_cast<std::uint16_t>(1u << (elementIndex & 0x1Fu));
      }
    }
    else
    {
      damage.rows[row].elementMask = 1;
      damage.rows[row].byte03 = record.byte08;
      damage.rows[row].power = record.tail18[0];
    }

    // :47-50.
    entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEFu);
    FUN_00225bc8_set_animation(entity, 0);
    entity.spawnParam94 = 0;

    // :51-66. Kind 9 -- the elemental field effects, the 'kouka' rows -- is the
    // odd one: it stays hidden, takes the collision bit, and its hit points are
    // the element index rather than the row's own. Everything else is a solid
    // object the player can hit.
    if (kind == 9)
    {
      entity.state60 = 1;
      entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 1u);
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
      entity.staggerTimer12a = static_cast<std::uint16_t>(elementIndex);
    }
    else
    {
      entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFFFEu);
      entity.descriptorFlags02 = static_cast<std::uint16_t>(entity.descriptorFlags02 | 8u);
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEFu);
      entity.state60 = 0;
      entity.staggerTimer12a = record.byte06;
    }

    // :67-79. The body, straight off the same row.
    entity.radius54 = record.radius0c;
    entity.hitVolumeRadius11c = record.radius0c;
    entity.attackPower12c = record.byte07;
    entity.height58 = record.height10;
    entity.hitVolumeHeight120 = record.height10;
    entity.depthBias133 =
        static_cast<std::int8_t>(FUN_0030bd20_trunc(record.float14 / kDAT_00354b74_depthBiasUnit));
    // :81. +0x26 doubled. FUN_002F08F8 reads it back as the respawn delay.
    entity.fadeRamp62 = static_cast<std::uint16_t>(record.tail18[0x0E] << 1);
    return true;
  }

} // namespace orphen::ported::entity

namespace orphen::ported::entity
{
  namespace
  {
    // The fade both families share: 0x319C down by 20 a tick, shown as
    // +0x134 = ramp / 100, and finished below 300.
    inline constexpr std::int16_t kFadeStart = 0x319C;
    inline constexpr std::int16_t kFadeEnd = 300;
    inline constexpr std::int32_t kRespawnUnit = 0x780;
    inline constexpr float kElementReach = 1.5f;
    inline constexpr float kElementBurstScale = 0.5f;
    inline constexpr std::uint8_t kHealingGlow = 100; // 'd'

    std::int16_t stepFade(OriginalEntity &entity, std::uint32_t frameTicks)
    {
      entity.elementFade19c = static_cast<std::int16_t>(
          static_cast<std::uint16_t>(entity.elementFade19c) - static_cast<std::uint16_t>(frameTicks * 20u));
      return entity.elementFade19c;
    }

    // 0x002F0EB8 (types 0x6E..0x72, state 1) and the first half of 0x002F1050
    // (type 0x74, state 1): count +0x198 down to state 2, fading out meanwhile.
    // Returns true when the timer moved it to state 2.
    bool LAB_002f0eb8_spent(OriginalEntity &entity, std::uint32_t frameTicks)
    {
      if (entity.elementTimer198 != 0)
      {
        entity.elementTimer198 -= static_cast<std::int32_t>(frameTicks);
        if (entity.elementTimer198 < 1)
        {
          entity.elementFade19c = kFadeStart;
          entity.state60 = 2;
          entity.elementTimer198 = 0;
          return true;
        }
      }
      if (entity.elementFade19c != 0)
      {
        entity.fadeLevel134 = static_cast<std::uint8_t>(entity.elementFade19c / 100);
        if (stepFade(entity, frameTicks) < kFadeEnd)
        {
          entity.elementFade19c = 0;
          entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 1u);
        }
      }
      return false;
    }

    // The fade in, shared by 0x002F0F50 and 0x002F1120. True when it finished.
    bool fadeIn(OriginalEntity &entity, std::uint32_t frameTicks)
    {
      entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFFFEu);
      if (entity.elementFade19c == 0)
      {
        return false;
      }
      entity.fadeLevel134 = static_cast<std::uint8_t>(0x87 - entity.elementFade19c / 100);
      if (stepFade(entity, frameTicks) >= kFadeEnd)
      {
        return false;
      }
      entity.fadeLevel134 = 0;
      entity.elementFade19c = 0;
      entity.state60 = 0;
      return true;
    }

    // FUN_002F08F8, state 0.
    void FUN_002f08f8_standing(OriginalEntity &entity, std::size_t slot, const ActorEnvironment &environment)
    {
      if (entity.pendingDamageBe != 0)
      {
        entity.pendingDamageBe = 0;
        if ((entity.halfword04 & 0x10u) == 0)
        {
          FUN_00225bc8_set_animation(entity, 2);
          const auto hitPoints = static_cast<std::int16_t>(entity.staggerTimer12a);
          entity.descriptorFlags02 =
              static_cast<std::uint16_t>((entity.descriptorFlags02 & 0xFFF7u) | 0x1000u);
          entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
          entity.staggerTimer12a = static_cast<std::uint16_t>(hitPoints - 1);
          if (environment.DAT_00354ec0_markerTable == 0 && hitPoints != 1 &&
              environment.FUN_0023ee20_set_untargetable)
          {
            environment.FUN_0023ee20_set_untargetable(entity.byte95, true);
          }
          FUN_00215e48_clear_hit_set(entity);
          return;
        }
      }
      if (entity.animationA0 != 2)
      {
        return;
      }
      if (environment.hitTest != nullptr)
      {
        orphen::ported::resource::HitParameters parameters{};
        if (environment.DAT_0058b970_elementDamage != nullptr &&
            entity.typeId00 < ElementDamageTable::kRowCount)
        {
          const auto &row = environment.DAT_0058b970_elementDamage->rows[entity.typeId00];
          parameters = orphen::ported::resource::HitParameters::unpack(
              static_cast<std::uint32_t>(row.elementMask) |
              (static_cast<std::uint32_t>(row.power) << 16) |
              (static_cast<std::uint32_t>(row.byte03) << 24));
        }
        const std::array<float, 6> box{entity.positionX20 - kElementReach, entity.positionX20 + kElementReach,
                                       entity.positionZ24 - kElementReach, entity.positionZ24 + kElementReach,
                                       entity.positionY28 - kElementReach, entity.positionY28 + kElementReach};
        const std::int8_t contacts =
            FUN_00215ac8_box_hit_test(entity, slot, box, parameters, *environment.hitTest);
        if (contacts != 0 && environment.hitTest->DAT_003151c8_hitList != nullptr &&
            environment.entityPool != nullptr)
        {
          // The original walks all 256 entries of DAT_003151C8 and takes the
          // positive ones -- slot 0 never gets a burst. The 0x9F camera offer
          // is not ported (see the header).
          int bursts = 0;
          const auto &hitList = *environment.hitTest->DAT_003151c8_hitList;
          for (std::size_t index = 0; index < hitList.size() && index < 0x100; ++index)
          {
            const auto victimSlot = static_cast<std::int16_t>(hitList[index]);
            if (victimSlot <= 0 || bursts >= 5)
            {
              continue;
            }
            const OriginalEntity &victim = environment.entityPool->slot(static_cast<std::size_t>(victimSlot));
            FUN_002d6ce0_spawn_burst(kElementBurstScale, kElementBurstScale, 1, victim.positionX20,
                                     victim.positionZ24, victim.positionY28 + victim.height58 * 0.5f,
                                     environment);
            ++bursts;
          }
        }
      }
      if ((entity.flags06 & 1u) != 0)
      {
        FUN_00225bc8_set_animation(entity, 0);
        entity.state60 = 1;
        entity.elementFade19c = kFadeStart;
        entity.elementTimer198 =
            static_cast<std::int32_t>(static_cast<std::int16_t>(entity.fadeRamp62)) * kRespawnUnit;
        if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
        {
          FUN_00265ec0_destroy_entity(slot, environment);
        }
      }
    }

    // FUN_002F0BC8, the Healing Element's state 0.
    void FUN_002f0bc8_healing_standing(OriginalEntity &entity,
                                       std::size_t slot,
                                       const ActorEnvironment &environment)
    {
      if (entity.pendingDamageBe != 0)
      {
        FUN_00225bc8_set_animation(entity, 1);
        const auto hitPoints = static_cast<std::int16_t>(entity.staggerTimer12a);
        entity.descriptorFlags02 =
            static_cast<std::uint16_t>((entity.descriptorFlags02 & 0xFFF7u) | 0x1000u);
        entity.pendingDamageBe = 0;
        entity.staggerTimer12a = static_cast<std::uint16_t>(hitPoints - 1);
        if (environment.DAT_00354ec0_markerTable == 0 && hitPoints != 1 &&
            environment.FUN_0023ee20_set_untargetable)
        {
          environment.FUN_0023ee20_set_untargetable(entity.byte95, true);
        }
        FUN_00215e48_clear_hit_set(entity);
        return;
      }
      if (entity.animationA0 != 1 || (entity.flags06 & 1u) == 0)
      {
        return;
      }

      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x10u);
      FUN_00225bc8_set_animation(entity, 0);
      entity.state60 = 1;
      entity.elementFade19c = kFadeStart;
      entity.elementTimer198 =
          static_cast<std::int32_t>(static_cast<std::int16_t>(entity.fadeRamp62)) * kRespawnUnit;

      if (environment.FUN_002f0bc8_party_to_heal && environment.entityPool != nullptr &&
          environment.descriptors != nullptr)
      {
        EntityPool &pool = *environment.entityPool;
        const auto heal = static_cast<std::int16_t>(entity.attackPower12c);
        for (const std::size_t memberSlot : environment.FUN_002f0bc8_party_to_heal())
        {
          OriginalEntity &member = pool.slot(memberSlot);
          const int healed = static_cast<std::int16_t>(member.staggerTimer12a) + heal;
          const int most = static_cast<std::int16_t>(member.maxHitPoints128);
          member.staggerTimer12a = static_cast<std::uint16_t>(most < healed ? most : healed);

          const std::size_t glowSlot = pool.FUN_00265e28_allocate_and_initialize(
              entity.elementOriginalType19e, *environment.descriptors);
          if (glowSlot >= kEntitySlotCount)
          {
            continue;
          }
          OriginalEntity &glow = pool.slot(glowSlot);
          glow.groundHeight4c = member.groundHeight4c;
          glow.previousGroundHeight50 = member.previousGroundHeight50;
          glow.facingRadians5c = member.facingRadians5c;
          glow.positionX20 = member.positionX20;
          glow.positionZ24 = member.positionZ24;
          FUN_00225bc8_set_animation(glow, 3);
          glow.flags06 = 0;
          glow.spawnParam94 = kHealingGlow;
          // Retyped after the spawn, so it keeps the element's own model.
          glow.modelTypeId15c = glow.typeId00;
          glow.typeId00 = entity.typeId00;
        }
      }
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1)
      {
        FUN_00265ec0_destroy_entity(slot, environment);
      }
    }

    // 0x002F0F50, state 2.
    void LAB_002f0f50_return(OriginalEntity &entity, const ActorEnvironment &environment)
    {
      if (!fadeIn(entity, environment.frameTicks))
      {
        return;
      }
      entity.descriptorFlags02 =
          static_cast<std::uint16_t>((entity.descriptorFlags02 | 8u) & 0xEFFFu);
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEFu);
      if (environment.DAT_00354ec0_markerTable == 0 && entity.staggerTimer12a != 0 &&
          environment.FUN_0023ee20_set_untargetable)
      {
        environment.FUN_0023ee20_set_untargetable(entity.byte95, false);
      }
    }

    // DAT_0031DA1E, the summon id a summon arms (a signed byte).
    std::int8_t DAT_0031da1e_summonId(const ActorEnvironment &environment)
    {
      if (!environment.DAT_0031d3c8_battleTableWord)
      {
        return 0;
      }
      return static_cast<std::int8_t>((environment.DAT_0031d3c8_battleTableWord(0x0031DA1C) >> 16) & 0xFFu);
    }
  } // namespace

  void FUN_002f0810_element(OriginalEntity &entity,
                            std::size_t slot,
                            const ActorEnvironment &environment,
                            ActorTrace &trace)
  {
    if (environment.dispatchTable == nullptr)
    {
      return;
    }
    const std::uint16_t state = entity.state60;
    const std::uint32_t handlerAddress =
        environment.dispatchTable->stateHandler(kPTR_FUN_00326ef8_elementStates, kElementStateCount, state);
    entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 1u);
    bool implemented = true;
    switch (state)
    {
    case 0:
      FUN_002f08f8_standing(entity, slot, environment);
      break;
    case 1:
      LAB_002f0eb8_spent(entity, environment.frameTicks);
      break;
    case 2:
      LAB_002f0f50_return(entity, environment);
      break;
    default:
      implemented = false;
      break;
    }
    trace.recordStateDispatch(entity.typeId00, state, handlerAddress, implemented);
    entity.pendingDamageBe = 0;
  }

  void FUN_002f0860_healing_element(OriginalEntity &entity,
                                    std::size_t slot,
                                    const ActorEnvironment &environment,
                                    ActorTrace &trace)
  {
    if (entity.spawnParam94 == kHealingGlow)
    {
      if ((entity.flags06 & 1u) != 0)
      {
        FUN_00265ec0_destroy_entity(slot, environment);
      }
      return;
    }
    if (environment.dispatchTable == nullptr)
    {
      return;
    }
    const std::uint16_t state = entity.state60;
    const std::uint32_t handlerAddress =
        environment.dispatchTable->stateHandler(kPTR_FUN_00326f08_healingStates, kElementStateCount, state);
    bool implemented = true;
    switch (state)
    {
    case 0:
      FUN_002f0bc8_healing_standing(entity, slot, environment);
      break;
    case 1:
      LAB_002f0eb8_spent(entity, environment.frameTicks);
      break;
    case 2:
      LAB_002f0f50_return(entity, environment);
      break;
    default:
      implemented = false;
      break;
    }
    // Slot-typed 0x73 whatever happened above: a last hit destroys the entity.
    trace.recordStateDispatch(0x73, state, handlerAddress, implemented);
  }

  void FUN_002f08b8_field_effect(OriginalEntity &entity,
                                 std::size_t slot,
                                 const ActorEnvironment &environment,
                                 ActorTrace &trace)
  {
    (void)slot;
    if (environment.dispatchTable == nullptr)
    {
      return;
    }
    const std::uint16_t state = entity.state60;
    const std::uint32_t handlerAddress = environment.dispatchTable->stateHandler(
        kPTR_LAB_00326f18_fieldEffectStates, kElementStateCount, state);
    entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 0x11u);
    bool implemented = true;
    switch (state)
    {
    case 0:
      // 0x002F1000.
      entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFFFEu);
      if (entity.elementTimer198 != 0)
      {
        entity.elementTimer198 -= static_cast<std::int32_t>(environment.frameTicks);
        if (entity.elementTimer198 < 1)
        {
          entity.elementTimer198 = 0;
        }
      }
      else if ((entity.flags06 & 1u) != 0)
      {
        entity.elementFade19c = kFadeStart;
        entity.state60 = 1;
      }
      break;
    case 1:
      // 0x002F1050.
      if (LAB_002f0eb8_spent(entity, environment.frameTicks))
      {
        break;
      }
      if (DAT_0031da1e_summonId(environment) == static_cast<std::int16_t>(entity.staggerTimer12a) &&
          entity.elementFade19c == 0)
      {
        entity.elementFade19c = kFadeStart;
        entity.state60 = 2;
        entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFFFEu);
      }
      break;
    case 2:
      // 0x002F1120.
      entity.animationA0 = 1;
      if (fadeIn(entity, environment.frameTicks))
      {
        entity.elementTimer198 =
            static_cast<std::int32_t>(static_cast<std::int16_t>(entity.fadeRamp62)) * kRespawnUnit;
      }
      break;
    default:
      implemented = false;
      break;
    }
    trace.recordStateDispatch(entity.typeId00, state, handlerAddress, implemented);
  }

} // namespace orphen::ported::entity
