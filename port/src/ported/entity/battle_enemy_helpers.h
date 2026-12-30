#pragma once

// The small helpers every battle enemy's states are built from, for the enemy
// files written after s14_e005's. All of them are thin readings of one original
// function each; the older enemy files carry their own copies.
//
//   src/FUN_0023a4b8.c  bearing between two entities
//   src/FUN_0023a6a0.c  planar distance to a point
//   src/FUN_0023a958.c  the actor record's target, slot 0 when it has none
//   src/FUN_0025bae8.c  the stat row, and the fields a state 0 copies from it

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity.h"

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity::battle_enemy
{
  using View = ActorEnvironment::BattleActorView;

  inline std::uint32_t roll(const ActorEnvironment &environment)
  {
    return environment.random ? environment.random() : 0u;
  }

  // `(short)FUN_00216868() % n`: the few rolls compiled as a signed `div` on
  // the draw's low halfword rather than a `divu` on the whole word.
  inline std::int32_t signedRoll(const ActorEnvironment &environment, std::int32_t n)
  {
    return static_cast<std::int32_t>(static_cast<std::int16_t>(roll(environment))) % n;
  }

  inline void sound(const ActorEnvironment &environment, std::uint16_t cue, const OriginalEntity &at)
  {
    if (environment.FUN_00267d38_playSound)
    {
      environment.FUN_00267d38_playSound(cue, at);
    }
  }

  // An actor record read and written through, never cached.
  struct Record
  {
    const ActorEnvironment &environment;
    std::int32_t id;

    bool valid() const
    {
      View probe;
      return environment.DAT_00354eb4_battleActor && environment.DAT_00354eb4_battleActor(id, probe);
    }
    View read() const
    {
      View view;
      if (environment.DAT_00354eb4_battleActor)
      {
        environment.DAT_00354eb4_battleActor(id, view);
      }
      return view;
    }
    void write(const View &view) const
    {
      if (environment.DAT_00354eb4_setBattleActor && valid())
      {
        environment.DAT_00354eb4_setBattleActor(id, view);
      }
    }
    void busy(bool on) const
    {
      View view = read();
      view.flags38 = on ? (view.flags38 | 1u) : (view.flags38 & ~1u);
      write(view);
    }
    void setCurrent(std::uint8_t action) const
    {
      View view = read();
      view.currentAction0f = action;
      write(view);
    }
    void setPending(std::uint8_t action) const
    {
      View view = read();
      view.pendingAction0e = action;
      write(view);
    }
    float homeX() const { return static_cast<float>(read().spawnX14) / 10.0f; }
    float homeZ() const { return static_cast<float>(read().spawnZ16) / 10.0f; }
    float reach() const { return static_cast<float>(read().attackRange1a); }
  };

  // FUN_0023A958.
  inline std::size_t FUN_0023a958_target(const OriginalEntity &entity,
                                         const ActorEnvironment &environment)
  {
    View view;
    if (!environment.DAT_00354eb4_battleActor ||
        !environment.DAT_00354eb4_battleActor(entity.battleActorRecord198, view) ||
        view.target2c < 0 || static_cast<std::size_t>(view.target2c) >= kEntitySlotCount)
    {
      return 0;
    }
    return static_cast<std::size_t>(view.target2c);
  }

  inline float FUN_0023a4b8_bearing(const OriginalEntity &from, const OriginalEntity &to)
  {
    return std::atan2(to.positionZ24 - from.positionZ24, to.positionX20 - from.positionX20);
  }

  inline float FUN_0023a6a0_distance_to(const OriginalEntity &entity, float x, float z)
  {
    const float dx = x - entity.positionX20;
    const float dz = z - entity.positionZ24;
    return std::sqrt(dx * dx + dz * dz);
  }

  inline float FUN_0023a4e8_distance(const OriginalEntity &a, const OriginalEntity &b)
  {
    return FUN_0023a6a0_distance_to(a, b.positionX20, b.positionZ24);
  }

  inline std::uint16_t countdown(std::uint16_t timer, const ActorEnvironment &environment)
  {
    return static_cast<std::uint16_t>(
        FUN_0023a678_countdown(static_cast<std::int16_t>(timer), environment.frameTicks));
  }

  // FUN_0023A320 toward +0x19C. True once the facing has arrived.
  inline bool turn(OriginalEntity &entity, float rate, const ActorEnvironment &environment)
  {
    const float delta = FUN_0023a320_approach_angle(
        entity.facingRadians5c, entity.battleDesiredFacing19c,
        static_cast<float>(environment.frameTicks) * rate * 0.03125f);
    if (delta == 0.0f)
    {
      return true;
    }
    entity.facingRadians5c += delta;
    return false;
  }

  // Along +0x5C, added to the movement request.
  inline void moveForward(OriginalEntity &entity, float step)
  {
    entity.desiredDeltaX30 += step * std::cos(entity.facingRadians5c);
    entity.desiredDeltaZ34 += step * std::sin(entity.facingRadians5c);
  }

  // `speed * ticks / 32000`.
  inline float perTick(float speed, const ActorEnvironment &environment)
  {
    return (speed * static_cast<float>(environment.frameTicks)) / 32000.0f;
  }

  // FUN_0025BAE8(0, type) and the fields every enemy's state 0 copies out of it.
  inline void applyStats(OriginalEntity &entity, const ActorEnvironment &environment)
  {
    if (environment.uGpffffadf8_stats == nullptr)
    {
      return;
    }
    const auto record = environment.uGpffffadf8_stats->FUN_00229688_record(
        0, static_cast<std::int32_t>(entity.typeId00) - 0x7C);
    if (!record.has_value())
    {
      return;
    }
    const auto signedByte = [](std::uint8_t value) {
      return static_cast<std::uint16_t>(static_cast<std::int16_t>(static_cast<std::int8_t>(value)));
    };
    entity.radius54 = record->radius0c;
    entity.height58 = record->height10;
    entity.staggerTimer12a = signedByte(record->byte06);
    entity.attackPower12c = signedByte(record->byte07);
    entity.defence12e = signedByte(record->byte08);
    entity.hitVolumeRadius11c = record->radius0c;
    entity.hitVolumeHeight120 = record->height10;
    entity.maxHitPoints128 = signedByte(record->byte06);
  }

  // FUN_00249520(self, record, victim): one attacker at a time per party member.
  // The slot of whoever is on this one already, or 0 after claiming it. The
  // halfword is 0x0031D39E + victim.+0x95 * 100.
  inline std::uint32_t claimWord(const OriginalEntity &victim)
  {
    return static_cast<std::uint32_t>(0x0031D39C + static_cast<std::int8_t>(victim.byte95) * 100);
  }
  inline std::uint16_t FUN_00249520_claim(std::size_t slot,
                                          const OriginalEntity &victim,
                                          const ActorEnvironment &environment)
  {
    if (!environment.DAT_0031d3c8_battleTableWord || !environment.DAT_0031d3c8_setBattleTableWord)
    {
      return 0;
    }
    const std::uint32_t word = environment.DAT_0031d3c8_battleTableWord(claimWord(victim));
    if ((word >> 16) != 0)
    {
      return static_cast<std::uint16_t>(word >> 16);
    }
    environment.DAT_0031d3c8_setBattleTableWord(
        claimWord(victim), word | (static_cast<std::uint32_t>(slot & 0xFFu) << 16));
    return 0;
  }
  // FUN_002495A0(self, victim): let go of it, if the claim is this one's.
  inline void FUN_002495a0_release(std::size_t slot,
                                   const OriginalEntity &victim,
                                   const ActorEnvironment &environment)
  {
    if (!environment.DAT_0031d3c8_battleTableWord || !environment.DAT_0031d3c8_setBattleTableWord)
    {
      return;
    }
    const std::uint32_t word = environment.DAT_0031d3c8_battleTableWord(claimWord(victim));
    if ((word >> 16) == (slot & 0xFFu))
    {
      environment.DAT_0031d3c8_setBattleTableWord(claimWord(victim), word & 0xFFFFu);
    }
  }

  // FUN_00265E28 against the environment's pool. kEntitySlotCount when full.
  inline std::size_t allocate(std::int32_t type, const ActorEnvironment &environment)
  {
    if (environment.entityPool == nullptr || environment.descriptors == nullptr)
    {
      return kEntitySlotCount;
    }
    return environment.entityPool->FUN_00265e28_allocate_and_initialize(type,
                                                                        *environment.descriptors);
  }
} // namespace orphen::ported::entity::battle_enemy
