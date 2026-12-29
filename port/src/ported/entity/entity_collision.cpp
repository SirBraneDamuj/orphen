#include "ported/entity/entity_collision.h"

#include <cmath>
#include <cstdint>

namespace orphen::ported::entity
{
  namespace
  {
    EntityCollisionStats g_stats;

    // Read out of the save state at 0x0035247C / 0x00352480 / 0x00352484. The
    // table repeats the same triple four times, once per direction
    // (0x00352488.., 0x00352494..), so one set of constants covers all four
    // functions -- the originals just each reach for their own copy.
    constexpr float kShoveDAT_0035247c = 0.02f;
    constexpr float kSkinDAT_00352480 = 0.001f;
    constexpr float kTouchDAT_00352484 = 0.01f;

    // The solve workspace FUN_002262c0 stacks at DAT_70000000, reduced to the
    // fields these four read. Offsets are the workspace's own.
    struct Solve
    {
      OriginalEntity *self = nullptr; // +0x128
      std::size_t selfSlot = 0;
      float selfX = 0.0f;             // +0x134
      float selfY = 0.0f;             // +0x138
      float deltaX = 0.0f;            // +0x140
      float deltaY = 0.0f;            // +0x144
      float height = 0.0f;            // +0x14C
      float radius = 0.0f;            // +0x150
      float heading = 0.0f;           // +0x154, FUN_00305408(deltaY, deltaX)
      std::uint16_t flags04 = 0;      // +0x160, the entity's own +0x04
    };

    bool live(const EntityPool &pool, std::size_t index)
    {
      // `'\0' < (char)(&DAT_005a96b0)[i]` -- strictly positive, so an Allocated
      // slot (-1) is skipped as well as a Free one.
      return static_cast<std::int8_t>(pool.status(index)) > 0;
    }

    // The vertical overlap test all four share: the two capsules' [z, z+height)
    // bands must intersect. Note it is the *workspace* height on one side and
    // the other entity's +0x58 on the other.
    bool verticalOverlap(const Solve &solve, const OriginalEntity &other)
    {
      const float selfZ = solve.self->positionY28;
      return other.positionY28 < selfZ + solve.height &&
             selfZ < other.positionY28 + other.height58;
    }

    // Common to all four: skip self, skip anything whose +0x04 bit 0 is set,
    // and skip a pair that shares bit 0x2000.
    bool candidate(const Solve &solve, std::size_t index, const OriginalEntity &other)
    {
      return index != solve.selfSlot && (other.halfword04 & 1) == 0 &&
             (solve.flags04 & other.halfword04 & 0x2000) == 0;
    }

    // FUN_00228380:39-63. The shove: the blocker is nudged along the *mover's*
    // heading, not along the contact normal, and only when the gap has already
    // closed to within 0.01. Suppressed if the mover carries +0x04 bit 0x40 or
    // the blocker carries bit 0x80 -- "I do not push" and "I am not pushed".
    void applyContact(Solve &solve, std::size_t index, OriginalEntity &other, float gap,
                      std::uint32_t axisBit)
    {
      const bool touching = gap <= kTouchDAT_00352484;
      ++g_stats.clamps;
      solve.self->blockedBy64 = static_cast<std::int32_t>(index);
      // The original ORs into the workspace's result word at +0x12C and merges
      // it into the entity later; the port has nowhere else to put it.
      //
      // **The two axes use different bits.** FUN_00228380 and FUN_002285d8 --
      // the +X and -X sweeps -- write 0x20; FUN_00228838 and FUN_00228a90 --
      // +Z and -Z -- write 0x40. Collapsing both onto 0x20 loses nothing a
      // caller tests for on its own (`& 0x60` is the pair), but it is the
      // original's shape and the follower's `& 0x262` stuck counter reads one
      // of them.
      solve.self->collisionFlags0c |= axisBit;
      if (touching && (solve.flags04 & 0x40) == 0 && (other.halfword04 & 0x80) == 0)
      {
        other.desiredDeltaX30 += std::cos(solve.heading) * kShoveDAT_0035247c;
        other.desiredDeltaZ34 += std::sin(solve.heading) * kShoveDAT_0035247c;
        ++g_stats.shoves;
      }
    }

    // src/FUN_00228380.c -- travelling +X.
    void FUN_00228380(EntityPool &pool, Solve &solve)
    {
      // The function's own first test: self +0x04 bit 0 disables entity
      // collision for this entity outright, as mover as well as blocker.
      if ((solve.flags04 & 1) != 0)
      {
        return;
      }

      float allowed = solve.deltaX; // +0x15C
      const float r = solve.radius;
      const float xEdge = solve.selfX + r;
      float yHigh = solve.self->positionZ24 + r;
      float yLow = solve.self->positionZ24 - r;
      // The sideways sweep is widened on whichever side the Y request is
      // heading, so a diagonal move tests the volume it will actually pass
      // through rather than the one it starts in.
      if (solve.deltaY > 0.0f)
      {
        yHigh += solve.deltaY;
      }
      else
      {
        yLow += solve.deltaY;
      }

      for (std::size_t index = 0; index < EntityPool::slotCount(); ++index)
      {
        if (!live(pool, index))
        {
          continue;
        }
        OriginalEntity &other = pool.slot(index);
        if (!candidate(solve, index, other) || !(solve.selfX < other.positionX20))
        {
          continue;
        }
        const float otherRadius = other.radius54;
        float gap = ((other.positionX20 - otherRadius) - xEdge) - kSkinDAT_00352480;
        if (gap < allowed && (other.positionZ24 - otherRadius) < yHigh &&
            yLow < (other.positionZ24 + otherRadius) && verticalOverlap(solve, other))
        {
          if (gap < 0.0f)
          {
            gap = 0.0f;
          }
          allowed = gap;
          applyContact(solve, index, other, gap, 0x20u);
        }
      }

      if (solve.deltaX != allowed)
      {
        solve.deltaX = allowed;
      }
    }

    // src/FUN_002285d8.c -- travelling -X. Mirrors the above: +0x15C holds the
    // *magnitude*, and the writeback negates it.
    void FUN_002285d8(EntityPool &pool, Solve &solve)
    {
      // The function's own first test: self +0x04 bit 0 disables entity
      // collision for this entity outright, as mover as well as blocker.
      if ((solve.flags04 & 1) != 0)
      {
        return;
      }

      float allowed = -solve.deltaX;
      const float r = solve.radius;
      const float xEdge = solve.selfX - r;
      float yHigh = solve.self->positionZ24 + r;
      float yLow = solve.self->positionZ24 - r;
      if (solve.deltaY > 0.0f)
      {
        yHigh += solve.deltaY;
      }
      else
      {
        yLow += solve.deltaY;
      }

      for (std::size_t index = 0; index < EntityPool::slotCount(); ++index)
      {
        if (!live(pool, index))
        {
          continue;
        }
        OriginalEntity &other = pool.slot(index);
        if (!candidate(solve, index, other) || !(other.positionX20 < solve.selfX))
        {
          continue;
        }
        const float otherRadius = other.radius54;
        float gap = (xEdge - (other.positionX20 + otherRadius)) - kSkinDAT_00352480;
        if (gap < allowed && (other.positionZ24 - otherRadius) < yHigh &&
            yLow < (other.positionZ24 + otherRadius) && verticalOverlap(solve, other))
        {
          if (gap < 0.0f)
          {
            gap = 0.0f;
          }
          allowed = gap;
          applyContact(solve, index, other, gap, 0x20u);
        }
      }

      if (solve.deltaX != allowed)
      {
        solve.deltaX = -allowed;
      }
    }

    // src/FUN_00228838.c -- travelling +Y.
    void FUN_00228838(EntityPool &pool, Solve &solve)
    {
      // The function's own first test: self +0x04 bit 0 disables entity
      // collision for this entity outright, as mover as well as blocker.
      if ((solve.flags04 & 1) != 0)
      {
        return;
      }

      float allowed = solve.deltaY;
      const float r = solve.radius;
      const float yEdge = solve.selfY + r;
      float xHigh = solve.self->positionX20 + r;
      float xLow = solve.self->positionX20 - r;
      if (solve.deltaX > 0.0f)
      {
        xHigh += solve.deltaX;
      }
      else
      {
        xLow += solve.deltaX;
      }

      for (std::size_t index = 0; index < EntityPool::slotCount(); ++index)
      {
        if (!live(pool, index))
        {
          continue;
        }
        OriginalEntity &other = pool.slot(index);
        if (!candidate(solve, index, other) || !(solve.selfY < other.positionZ24))
        {
          continue;
        }
        const float otherRadius = other.radius54;
        float gap = ((other.positionZ24 - otherRadius) - yEdge) - kSkinDAT_00352480;
        if (gap < allowed && (other.positionX20 - otherRadius) < xHigh &&
            xLow < (other.positionX20 + otherRadius) && verticalOverlap(solve, other))
        {
          if (gap < 0.0f)
          {
            gap = 0.0f;
          }
          allowed = gap;
          applyContact(solve, index, other, gap, 0x40u);
        }
      }

      if (solve.deltaY != allowed)
      {
        solve.deltaY = allowed;
      }
    }

    // src/FUN_00228a90.c -- travelling -Y.
    void FUN_00228a90(EntityPool &pool, Solve &solve)
    {
      // The function's own first test: self +0x04 bit 0 disables entity
      // collision for this entity outright, as mover as well as blocker.
      if ((solve.flags04 & 1) != 0)
      {
        return;
      }

      float allowed = -solve.deltaY;
      const float r = solve.radius;
      const float yEdge = solve.selfY - r;
      float xHigh = solve.self->positionX20 + r;
      float xLow = solve.self->positionX20 - r;
      if (solve.deltaX > 0.0f)
      {
        xHigh += solve.deltaX;
      }
      else
      {
        xLow += solve.deltaX;
      }

      for (std::size_t index = 0; index < EntityPool::slotCount(); ++index)
      {
        if (!live(pool, index))
        {
          continue;
        }
        OriginalEntity &other = pool.slot(index);
        if (!candidate(solve, index, other) || !(other.positionZ24 < solve.selfY))
        {
          continue;
        }
        const float otherRadius = other.radius54;
        float gap = (yEdge - (other.positionZ24 + otherRadius)) - kSkinDAT_00352480;
        if (gap < allowed && (other.positionX20 - otherRadius) < xHigh &&
            xLow < (other.positionX20 + otherRadius) && verticalOverlap(solve, other))
        {
          if (gap < 0.0f)
          {
            gap = 0.0f;
          }
          allowed = gap;
          applyContact(solve, index, other, gap, 0x40u);
        }
      }

      if (solve.deltaY != allowed)
      {
        solve.deltaY = -allowed;
      }
    }
  } // namespace

  void FUN_002262c0_clamp_movement_against_entities(EntityPool &pool, std::size_t slot)
  {
    OriginalEntity &entity = pool.slot(slot);

    // FUN_002262c0:40, `*(undefined4 *)(iVar12 + 100) = 0` -- decimal 100 is
    // +0x64. It clears to **zero**, not -1, whether or not a clamp fires this
    // frame. Zero is a legitimate blocker (pool slot 0 is the lead), which is
    // why the original's readers gate on +0x0C's 0x60 bits rather than on a
    // sentinel, and why FUN_00259378's state machine has an explicit
    // "the blocker is the lead" branch.
    entity.blockedBy64 = 0;

    // The clamp block sits behind `if (+0x30 != 0) ... else if (+0x34 != 0)`,
    // so a stationary entity never walks the pool. That matters: this is an
    // O(256) sweep per moving entity, and in a normal scene almost nothing is
    // moving.
    if (entity.desiredDeltaX30 == 0.0f && entity.desiredDeltaZ34 == 0.0f)
    {
      return;
    }

    // FUN_00305408(+0x34, +0x30) at 0x00226794 -- atan2 of the request, which
    // is the heading the shove is applied along.
    const float heading = std::atan2(entity.desiredDeltaZ34, entity.desiredDeltaX30);
    FUN_002262c0_clamp_step_against_entities(pool, slot, heading, entity.desiredDeltaX30,
                                             entity.desiredDeltaZ34);
  }

  void FUN_002262c0_clamp_step_against_entities(EntityPool &pool, std::size_t slot, float heading,
                                                float &stepX, float &stepZ)
  {
    OriginalEntity &entity = pool.slot(slot);

    // FUN_002262c0:36 -- the gate the whole solve is behind.
    if ((entity.halfword04 & 0x100) != 0)
    {
      return;
    }

    ++g_stats.sweeps;

    Solve solve;
    solve.self = &entity;
    solve.selfSlot = slot;
    solve.selfX = entity.positionX20;
    solve.selfY = entity.positionZ24;
    solve.deltaX = stepX;
    solve.deltaY = stepZ;
    solve.height = entity.height58;
    solve.radius = entity.radius54;
    solve.heading = heading;
    solve.flags04 = entity.halfword04;

    // FUN_002262c0:0x002267C4..0x00226820, in this order. X resolves first, and
    // the Y pass reads the X request *after* it was clamped, so a diagonal move
    // into a corner narrows twice.
    if (solve.deltaX > 0.0f)
    {
      FUN_00228380(pool, solve);
    }
    else if (solve.deltaX < 0.0f)
    {
      FUN_002285d8(pool, solve);
    }

    if (solve.deltaY > 0.0f)
    {
      FUN_00228838(pool, solve);
    }
    else if (solve.deltaY < 0.0f)
    {
      FUN_00228a90(pool, solve);
    }

    stepX = solve.deltaX;
    stepZ = solve.deltaY;
  }

  const EntityCollisionStats &entityCollisionStats() { return g_stats; }
  void resetEntityCollisionStats() { g_stats = EntityCollisionStats{}; }

  namespace
  {
    // DAT_00352424.
    constexpr float kDAT_00352424_rideDropLimit = 0.3f;

    // The record78 +0x0A names, or null. +0x0A packs the triangle half into
    // bit 14, which FUN_002262c0 masks off with 0x3FFF.
    const orphen::ported::psm2::DRecord78 *groundRecord(const OriginalEntity &entity,
                                                        const orphen::ported::psm2::Psm2RuntimeState &map)
    {
      if (entity.groundPrimitive0a < 0)
      {
        return nullptr;
      }
      const std::size_t index = static_cast<std::size_t>(entity.groundPrimitive0a) & 0x3FFFu;
      return index < map.DAT_003556b0_dRecords78.size() ? &map.DAT_003556b0_dRecords78[index] : nullptr;
    }
  } // namespace

  EntitySupport FUN_00228cf0_entity_support(const EntityPool &pool, std::size_t selfSlot, float x,
                                            float z, float feet, float radius,
                                            std::uint16_t flags04)
  {
    EntitySupport best;
    if ((flags04 & 1) != 0)
    {
      return best;
    }
    for (std::size_t index = 0; index < EntityPool::slotCount(); ++index)
    {
      if (index == selfSlot || !live(pool, index))
      {
        continue;
      }
      const OriginalEntity &other = pool.slot(index);
      if ((other.halfword04 & 1) != 0 || (flags04 & other.halfword04 & 0x2000) != 0)
      {
        continue;
      }
      const float r = other.radius54;
      if (!(other.positionX20 - r < x + radius && x - radius < other.positionX20 + r &&
            other.positionZ24 - r < z + radius && z - radius < other.positionZ24 + r))
      {
        continue;
      }
      const float top = other.positionY28 + other.height58;
      if (other.positionY28 < feet && best.height < top)
      {
        best.height = top;
        best.slot = static_cast<std::int32_t>(index);
      }
    }
    return best;
  }

  std::uint32_t FUN_002262c0_ease_drawn_height(OriginalEntity &entity, std::uint32_t result)
  {
    constexpr float kDAT_00352454_easeWindow = 0.26f;
    constexpr float kDAT_00352458_easeStep = 0.04f;

    const float y = entity.positionY28;
    float &drawn = entity.previousY2c;
    if (y == drawn)
    {
      return result;
    }
    if ((result & 0x0001u) != 0 && drawn < y && y - kDAT_00352454_easeWindow < drawn)
    {
      const float eased = drawn + kDAT_00352458_easeStep;
      drawn = eased <= y ? eased : y;
      return result | 0x20000u;
    }
    drawn = y;
    return result;
  }

  float FUN_0020cdc0_drawn_height(const OriginalEntity &entity)
  {
    return (entity.collisionFlags0c & 0x20000u) != 0 ? entity.previousY2c : entity.positionY28;
  }

  std::uint32_t FUN_002262c0_rest_on_support(EntityPool &pool, std::int32_t supportSlot)
  {
    if (supportSlot < 0 || static_cast<std::size_t>(supportSlot) >= EntityPool::slotCount())
    {
      return 0;
    }
    OriginalEntity &under = pool.slot(static_cast<std::size_t>(supportSlot));
    if (under.verticalVelocity44 > 0.0f)
    {
      under.verticalVelocity44 = 0.0f;
    }
    return 0x0100u;
  }

  void FUN_002262c0_ride_collision_group(OriginalEntity &entity,
                                         const orphen::ported::psm2::Psm2RuntimeState &map,
                                         const std::function<std::optional<float>()> &FUN_00227070_sample)
  {
    // :41-49. Every gate falls through to the freeze test without touching
    // anything.
    const auto *standingOn = groundRecord(entity, map);
    if (standingOn == nullptr || standingOn->byte13 == 0)
    {
      return;
    }
    const std::int8_t group = standingOn->groupIndex14;
    if (group < 0 || static_cast<std::size_t>(group) >= map.DAT_003556e0_collisionGroups.size() ||
        map.DAT_003556e0_collisionGroups[static_cast<std::size_t>(group)].dirty5a == 0)
    {
      return;
    }

    // :50-54. 128 or more is FUN_00227840's "nothing here".
    const std::optional<float> floor = FUN_00227070_sample ? FUN_00227070_sample() : std::nullopt;
    if (!floor.has_value())
    {
      return;
    }

    if (*floor < entity.groundHeight4c)
    {
      // :55-77. The floor went down. Only an actor standing exactly on it,
      // not rising, and within 0.3 of it goes down too; everyone else just
      // has the cached ground lowered and falls onto it under gravity.
      if (entity.positionY28 == entity.groundHeight4c && entity.verticalVelocity44 <= 0.0f &&
          entity.positionY28 - *floor < kDAT_00352424_rideDropLimit)
      {
        entity.positionY28 = *floor;
        entity.previousGroundHeight50 = *floor;
      }
      entity.groundHeight4c = *floor;
      return;
    }

    // :78-87. The floor rose or held. FUN_00227070 has rewritten +0x0A by now,
    // and the lift only carries the actor if the sample is still on the same
    // group.
    const auto *nowOn = groundRecord(entity, map);
    if (nowOn == nullptr || nowOn->groupIndex14 != group)
    {
      return;
    }
    entity.groundHeight4c = *floor;
    if (entity.positionY28 < *floor)
    {
      entity.positionY28 = *floor;
    }
  }

} // namespace orphen::ported::entity
