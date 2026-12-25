#include "ported/battle/battle_encounter.h"

#include "ported/battle/battle_tables.h"

#include <cmath>
#include <cstdio>
#include <iostream>

namespace orphen::ported::battle
{

  void BattleEncounter::FUN_0023f288_reset()
  {
    memory_.clear();
    blob_ = 0;
    actorArray_ = 0;
    masterScript_ = 0;
    placement_ = 0;
    actorCount_ = 0;
    groupActorArrays_.clear();
    DAT_00354fa4_ = 0;
    countdown_ = 0;
    cameraSplines_ = 0;
    cameraSplineCount_ = 0;
    paths_ = 0;
    pathCount_ = 0;
    pathTable_ = 0;
    pathTableCount_ = 0;
    pathCurves_.clear();
    pathLookupCount_ = 0;
    masterPc_ = 0;
    masterYield_ = 0;
    masterTriggers_ = 0;
    masterFlags_ = 0;
    masterHalted_ = false;
    masterHaltOpcode_ = 0;
    masterHaltOffset_ = 0;
    actorHalted_ = false;
    actorHaltOpcode_ = 0;
    actorHaltOffset_ = 0;
  }

  bool BattleEncounter::FUN_0023f318_load(const std::vector<std::uint8_t> &script,
                                          std::uint32_t headerWord7,
                                          bool DAT_003555d3_groupEScene)
  {
    FUN_0023f288_reset();
    if (script.size() < headerWord7 + 4u || headerWord7 == 0)
    {
      return false;
    }

    // FUN_0025ba28(0). The section table's first entry is the battle data, and
    // a zero there is how a section-14 scene says it has none.
    memory_ = script;
    const std::uint32_t blob = read<std::uint32_t>(headerWord7);
    if (blob == 0 || blob + 0x18u > memory_.size())
    {
      memory_.clear();
      return false;
    }
    blob_ = (blob + 3u) & ~3u; // :23-25, the same align-up

    // :31-36. DAT_00354F98 is the blob's body and DAT_00354F94 is the base
    // every offset inside it is relative to -- or zero, if bit 31 of the first
    // word says the blob has already been relocated once. The port reloads a
    // fresh copy per scene, so the bit is always clear here; it is reproduced
    // because it is what makes a second FUN_0023f318 on the same blob a no-op.
    const std::uint32_t body = blob_ + 0x10u;
    const bool alreadyRelocated = read<std::int32_t>(blob_) < 0;
    const std::uint32_t base = alreadyRelocated ? 0u : body;
    write<std::uint32_t>(blob_, read<std::uint32_t>(blob_) | 0x80000000u);

    // :38-50. The placement sub-blob, DAT_00354FA8. Six pointers inside it are
    // relocated the same way. FUN_002471e8 and FUN_00247520 walk it for the
    // battle's camera splines and its scripted 0x192 markers; neither is
    // ported yet, so the fixups are all this does with it.
    if (read<std::uint32_t>(blob_ + 4) != 0)
    {
      const std::uint32_t placement = read<std::uint32_t>(blob_ + 4) + base;
      write<std::uint32_t>(blob_ + 4, placement);
      placement_ = placement;
      for (const std::uint32_t field : {0x48u, 0x50u, 0x70u, 0x58u, 0x60u, 0x68u})
      {
        write<std::uint32_t>(placement + field, read<std::uint32_t>(placement + field) + base);
      }
      // FUN_00246fc0's answer, without its per-spline relocation and its
      // thousandths-to-float pass: +0x5C is the number of camera spline pairs
      // and +0x60 the array. FUN_0023c340 only needs the array to be non-null.
      cameraSplineCount_ = read<std::uint32_t>(placement + 0x5C);
      cameraSplines_ = cameraSplineCount_ != 0 ? read<std::uint32_t>(placement + 0x60) : 0;
    }

    // :51-55. Outside a battle scene only the paths are wanted, and the group
    // table is not there to read: s11_e011 has unrelated bytes in its place,
    // which read as a count that grew the list below past 6 GB.
    if (!DAT_003555d3_groupEScene)
    {
      return true;
    }

    // :64-72. The group table: one count, then two offsets per group -- the
    // actor array and the master battle script. FUN_0023f318 takes group 0 and
    // never looks at the rest.
    const std::uint32_t groupCount = read<std::uint32_t>(body);
    for (std::uint32_t index = 0; index < groupCount; ++index)
    {
      const std::uint32_t entry = body + 4u + index * 8u;
      write<std::uint32_t>(entry + 4, read<std::uint32_t>(entry + 4) + (base & ~3u));
      write<std::uint32_t>(entry + 0, read<std::uint32_t>(entry + 0) + (base & ~3u));
      // uGpffffb02c / iGpffffb030. FUN_0023f318 only reads group 0, but
      // FUN_0023f8b8 searches every group for the record an entity belongs to,
      // so the whole table is kept rather than just the selected pair.
      groupActorArrays_.push_back(read<std::uint32_t>(entry + 0));
    }
    if (groupCount == 0)
    {
      memory_.clear();
      blob_ = 0;
      groupActorArrays_.clear();
      return false;
    }

    actorArray_ = read<std::uint32_t>(body + 4);
    masterScript_ = read<std::uint32_t>(body + 8);
    // :74. DAT_00354EAC = DAT_0031DBD8: the VM starts on the master script.
    masterPc_ = masterScript_;
    // :78. DAT_00354FA4 = DAT_00354F98 + count * 2 + 1, i.e. the word just past
    // the group table. FUN_0023fb50 reads a halfword there for the pre-battle
    // countdown and nothing else looks at it.
    DAT_00354fa4_ = body + 4u + groupCount * 8u;

    // The original stores a pointer at +0x08 and the port stores a pool slot,
    // so "no entity" has to be spelled differently. Every record starts unbound.
    for (std::uint32_t index = 0; index < 64u; ++index)
    {
      const std::uint32_t at = record(index);
      if (at + kActorRecordStride > memory_.size() || read<std::uint8_t>(at + actor::kId00) == 0)
      {
        break;
      }
      setEntitySlot(at, kNoEntity);
    }

    FUN_0023fb50_reset_records();
    return true;
  }

  // FUN_002471e8 and FUN_00247520. Run by the caller straight after
  // FUN_0023f318_load, because FUN_0025d618 needs the scene script's own
  // expression evaluator and this class only holds a copy of the bytes.
  //
  // FUN_002471e8 relocates each record's +0x04 by the script base; the port's
  // offsets are script offsets already, so that is the identity. Its in-place
  // FUN_0025d618 plus thousandths-to-float pass is the decoder's job.
  void BattleEncounter::FUN_002471e8_build_paths(
      const WaypointDecoder &decode, const std::function<void(std::uint32_t)> &spawnRider)
  {
    pathCurves_.clear();
    if (placement_ == 0 || placement_ + 0x74u > memory_.size())
    {
      return;
    }

    // FUN_002471e8. Its `+100 == 0` test is on the whole word; the loop bound
    // is the halfword.
    if (read<std::uint32_t>(placement_ + 0x64) != 0)
    {
      paths_ = read<std::uint32_t>(placement_ + 0x68);
      pathCount_ = read<std::uint16_t>(placement_ + 0x64);
      pathLookupCount_ = read<std::int16_t>(placement_ + 0x5C);
      for (std::uint16_t index = 0; index < pathCount_; ++index)
      {
        const std::uint32_t at = paths_ + index * 0x210u;
        if (at + 0x0Cu > memory_.size())
        {
          break;
        }
        const std::uint8_t kind = read<std::uint8_t>(at + 3) & 0x7Fu;
        if (kind != 0 && kind != 1)
        {
          continue;
        }
        std::vector<orphen::ported::psm2::Vec3> points;
        if (!decode || !decode(read<std::uint32_t>(at + 4), points) || points.empty())
        {
          continue;
        }
        // FUN_00266a78(record + 0x0C, list + 1, count, 1): chord-length knots.
        // A kind-0 record builds the same curve inside FUN_002d8808.
        orphen::ported::camera::Curve3 curve;
        curve.FUN_00266a78_build(points, true);
        pathCurves_[at] = curve;
        write<std::uint8_t>(at + 3, static_cast<std::uint8_t>(read<std::uint8_t>(at + 3) | 0x80u));
        if (kind == 0 && spawnRider)
        {
          // FUN_002d8808: a type 0x192 spawned onto the path.
          spawnRider(at);
        }
      }
    }

    // FUN_00247520. The three answers per row are relocated by the script base,
    // which is again the identity here.
    if (read<std::uint32_t>(placement_ + 0x6C) != 0)
    {
      pathTableCount_ = read<std::int16_t>(placement_ + 0x6C);
      pathTable_ = read<std::uint32_t>(placement_ + 0x70);
    }
  }

  std::uint32_t BattleEncounter::DAT_00354fb4_path_of(std::uint8_t id) const
  {
    if (paths_ == 0)
    {
      return 0;
    }
    for (std::int16_t index = 0; index < pathLookupCount_; ++index)
    {
      const std::uint32_t at = paths_ + static_cast<std::uint32_t>(index) * 0x210u;
      if (at + 0x0Cu > memory_.size())
      {
        break;
      }
      if (read<std::uint8_t>(at + 1) == id)
      {
        return at;
      }
    }
    return 0;
  }

  std::uint32_t BattleEncounter::FUN_002475b8_find(std::int16_t type, std::int8_t id,
                                                   std::int8_t key, std::int8_t nth,
                                                   std::int8_t field) const
  {
    if (placement_ == 0 || pathTable_ == 0 || read<std::uint32_t>(placement_ + 0x6C) == 0)
    {
      return 0;
    }
    std::int8_t matched = 0;
    for (std::int16_t index = 0; index < pathTableCount_; ++index)
    {
      const std::uint32_t at = pathTable_ + static_cast<std::uint32_t>(index) * 0x10u;
      if (at + 0x10u > memory_.size())
      {
        break;
      }
      if ((type != 0 && read<std::int16_t>(at + 0) != type) ||
          (id != 0 && read<std::int8_t>(at + 2) != id) ||
          (key != 0 && read<std::int8_t>(at + 3) != key))
      {
        continue;
      }
      if (matched++ == nth)
      {
        return field > 2 ? 0u : read<std::uint32_t>(at + 4u + static_cast<std::uint32_t>(field) * 4u);
      }
    }
    return 0;
  }

  std::optional<orphen::ported::psm2::Vec3>
  BattleEncounter::FUN_00266ce8_sample_path(std::uint32_t record, float t) const
  {
    const auto found = pathCurves_.find(record);
    if (found == pathCurves_.end())
    {
      return std::nullopt;
    }
    return found->second.FUN_00266ce8_sample(t);
  }

  void BattleEncounter::FUN_0023fb50_reset_records()
  {
    if (!available())
    {
      return;
    }
    // :8-13. The countdown, half the halfword past the group table, never
    // below 0x5A. FUN_0023fd30 spends it and the frame it lands on zero is when
    // the cursors appear.
    const std::int32_t seed = read<std::int16_t>(DAT_00354fa4_) / 2;
    countdown_ = static_cast<std::int16_t>(seed < 0x5A ? 0x5A : seed);

    // :17-30. Walk while the record's id is non-zero, clearing the four fields
    // a previous battle left behind. +0x02 is spared when it holds -1, which is
    // the "this actor is permanently out" marker FUN_00242660 sub-op 3 sets.
    std::uint32_t at = actorArray_;
    while (at + kActorRecordStride <= memory_.size() && read<std::uint8_t>(at + actor::kId00) != 0)
    {
      if (read<std::int8_t>(at + 0x02) != -1)
      {
        write<std::int8_t>(at + 0x02, 0);
      }
      write<std::int8_t>(at + 0x03, 0);
      write<std::int8_t>(at + 0x04, 0);
      write<std::int8_t>(at + 0x05, 0);
      write<std::int8_t>(at + 0x06, 0);
      write<std::int8_t>(at + 0x07, 0);
      at += kActorRecordStride;
    }

    // :32. **FUN_0023fb50 ends on FUN_0023fc08**, and FUN_0023f318 calls
    // FUN_0023fb50 as it loads -- so the actor count is established the moment
    // the scene's encounter data is read, long before any battle starts. The
    // port used to recount only inside the running battle, which left
    // DAT_00354EBA at zero through a whole preamble; FUN_00247d80 then answered
    // -1 for every id and FUN_00244248 dropped every order. That is what made
    // s14_e001's animatic unable to give the crab an action.
    //
    // The pool-reading half of FUN_0023fc08 is inert here: every record was just
    // given kNoEntity above, so the loop only counts.
    FUN_0023fc08_count();
  }

  void BattleEncounter::FUN_0023fc08_count()
  {
    actorCount_ = 0;
    if (!available() || read<std::uint8_t>(actorArray_ + actor::kId00) == 0)
    {
      return;
    }
    std::uint32_t at = actorArray_;
    do
    {
      actorCount_ = static_cast<std::int8_t>(actorCount_ + 1);
      at += kActorRecordStride;
    } while (at + kActorRecordStride <= memory_.size() &&
             read<std::uint8_t>(at + actor::kId00) != 0);
  }

  void BattleEncounter::FUN_0023fc08_bind(const orphen::ported::entity::EntityPool &pool)
  {
    actorCount_ = 0;
    if (!available() || read<std::uint8_t>(actorArray_ + actor::kId00) == 0)
    {
      return;
    }

    std::uint32_t at = actorArray_;
    do
    {
      ++actorCount_;
      const std::int32_t slot = entitySlot(at);
      const std::uint8_t id = read<std::uint8_t>(at + actor::kId00);

      // The three ways a binding goes stale, in the original's order: the
      // record never had one, the entity has been recycled into a type-0 hole,
      // or the entity is alive but is no longer carrying this record's id in
      // +0x95. All three clear +0x02 as well, so a script waiting on the group
      // marker sees the actor leave.
      bool bound = slot >= 0 && static_cast<std::size_t>(slot) < orphen::ported::entity::kEntitySlotCount;
      const orphen::ported::entity::OriginalEntity *entity =
          bound ? &pool.slot(static_cast<std::size_t>(slot)) : nullptr;
      if (bound && (entity->typeId00 == 0 || entity->byte95 != id))
      {
        bound = false;
      }

      if (!bound)
      {
        write<std::int8_t>(at + 0x02, 0);
        write<std::int8_t>(at + actor::kAlive0c, 0);
        setEntitySlot(at, kNoEntity);
      }
      else
      {
        // :36-40. +0x0C is a *death* counter, not a liveness one. Ghidra
        // spells the test `psVar3[0x95] < 1` off a short pointer, which is the
        // halfword at +0x12A -- the hit points -- and the byte test beside it
        // is the entity's own +0x95 against 0x51. So: this record's actor is
        // down, is on the enemy side of the id line, and is not mid-spawn on
        // either action byte. FUN_00240870's respawn arm reads it.
        if (static_cast<std::int16_t>(entity->staggerTimer12a) < 1 && entity->byte95 < 0x51 &&
            read<std::uint8_t>(at + actor::kPendingAction0e) != 0x11 &&
            read<std::uint8_t>(at + actor::kCurrentAction0f) != 0x11)
        {
          write<std::uint8_t>(at + actor::kAlive0c,
                              static_cast<std::uint8_t>(read<std::uint8_t>(at + actor::kAlive0c) + 1));
        }

        // :42-51. Bit 1 of the flag word is "this actor is idle": raised
        // whenever bit 0 is clear, or the current action is one of the three
        // neutral ones. FUN_00242660 sub-op 3 reads it to decide a wave is over.
        const std::uint32_t flags = read<std::uint32_t>(at + actor::kFlags38);
        const std::uint8_t action = read<std::uint8_t>(at + actor::kCurrentAction0f);
        const bool idle = (flags & 1) == 0 || action == 0x0A || action == 0x06 || action == 0x0B;
        write<std::uint32_t>(at + actor::kFlags38, idle ? (flags | 2u) : (flags & ~2u));
      }

      at += kActorRecordStride;
    } while (at + kActorRecordStride <= memory_.size() &&
             read<std::uint8_t>(at + actor::kId00) != 0);
  }

  std::uint32_t BattleEncounter::FUN_0023eba0_find(std::uint16_t id, bool allowUnbound) const
  {
    // The party half of FUN_0023eba0 -- id 0xFFFF for the master pseudo-record
    // and ids below 10 for the control blocks -- lives in BattleParty, because
    // that is where those tables are. This is the actor half only.
    if (!available())
    {
      return 0;
    }
    for (std::int32_t index = 0; index < actorCount_; ++index)
    {
      const std::uint32_t at = record(static_cast<std::size_t>(index));
      if (entitySlot(at) < 0 && !allowUnbound)
      {
        continue;
      }
      if (read<std::uint8_t>(at + actor::kId00) == static_cast<std::uint8_t>(id))
      {
        return at;
      }
    }
    return 0;
  }

  std::int32_t BattleEncounter::FUN_00247d80_index_of(std::uint8_t id) const
  {
    for (std::int32_t index = 0; index < actorCount_; ++index)
    {
      if (read<std::uint8_t>(record(static_cast<std::size_t>(index)) + actor::kId00) == id)
      {
        return index;
      }
    }
    return -1;
  }

  std::int32_t BattleEncounter::FUN_002476c0_cycle(const orphen::ported::entity::EntityPool &pool,
                                                   std::int32_t currentTarget,
                                                   std::int16_t direction, bool halfWrap) const
  {
    const std::int32_t count = DAT_00354eba_actorCount();

    // Is a record still worth aiming at? The four tests are shared by the
    // "keep what we have" arm and the search loop; the original spells them
    // twice, in the same order.
    const auto targetable = [&](std::uint32_t at, std::int32_t *entitySlotOut) {
      const std::int32_t slot = entitySlot(at);
      if (entitySlotOut != nullptr)
      {
        *entitySlotOut = slot;
      }
      if (slot < 0 || static_cast<std::size_t>(slot) >= orphen::ported::entity::kEntitySlotCount)
      {
        return false;
      }
      const auto &entity = pool.slot(static_cast<std::size_t>(slot));
      return entity.typeId00 != 0 && static_cast<std::int16_t>(entity.staggerTimer12a) > 0 &&
             (read<std::uint32_t>(at + actor::kFlags38) & 0x40u) == 0 &&
             read<std::uint8_t>(at + actor::kPendingAction0e) != 0x11 &&
             read<std::uint8_t>(at + actor::kCurrentAction0f) != 0x11;
    };

    // :20-24. Where the walk starts: the record the *current* target belongs
    // to. With no current target FUN_00247d80 answers -1, and the original
    // starts one past the end and forces a forward step -- so "no target, press
    // right" lands on record 0.
    std::int32_t start = -1;
    if (currentTarget >= 0 &&
        static_cast<std::size_t>(currentTarget) < orphen::ported::entity::kEntitySlotCount)
    {
      start = FUN_00247d80_index_of(pool.slot(static_cast<std::size_t>(currentTarget)).byte95);
    }
    if (start < 0)
    {
      start = count;
      direction = 1;
    }

    std::int32_t next = start + direction;
    if (direction == 0)
    {
      // :27-45. The validate-only call. It keeps the current record *only* if
      // the record's entity is the very entity being aimed at -- which is how a
      // target that has been recycled into some other actor gets dropped even
      // though the record still looks healthy.
      std::int32_t slot = kNoEntity;
      const std::uint32_t at = record(static_cast<std::size_t>(start < count ? start : 0));
      direction = 1;
      next = start + 1;
      if (start < count && targetable(at, &slot) && slot == currentTarget)
      {
        return start;
      }
    }

    // :47-51. Bit 0 of the third parameter jumps half the table instead of one
    // place. FUN_002462c8 sets it when the press was Up-and-Down or
    // Left-and-Down together, and arms a 120-frame lockout behind it.
    if (halfWrap)
    {
      next = static_cast<std::int16_t>(next + count / 2);
    }

    std::int32_t index = next;
    std::int32_t tries = 0;
    if (count > 0)
    {
      do
      {
        // :55-60. The wrap, in the original's asymmetric form: past the end
        // snaps to 0, before the start snaps to the last record.
        if (index >= count)
        {
          index = 0;
        }
        else if (index < 0)
        {
          index = count - 1;
        }
        const std::uint32_t at = record(static_cast<std::size_t>(index));
        // The half-wrap arm refuses to land back on the record it started
        // from, so a chord with two live targets always moves.
        if (targetable(at, nullptr) && (!halfWrap || index != start))
        {
          break;
        }
        ++tries;
        index = static_cast<std::int16_t>(index + direction);
      } while (tries < count);
    }
    return tries != count ? index : -1;
  }

  std::int32_t
  BattleEncounter::FUN_0023eff8_enemy_count(const orphen::ported::entity::EntityPool &pool) const
  {
    std::int32_t count = 0;
    for (std::int32_t index = 0; index < actorCount_; ++index)
    {
      const std::uint32_t at = record(static_cast<std::size_t>(index));
      const std::int32_t slot = entitySlot(at);
      const std::uint8_t id = read<std::uint8_t>(at + actor::kId00);
      if (slot < 0 || id >= kFirstFriendlyId)
      {
        continue;
      }
      if (pool.slot(static_cast<std::size_t>(slot)).byte95 == id)
      {
        ++count;
      }
    }
    return count;
  }

  std::int32_t
  BattleEncounter::FUN_0023f080_living_enemy_count(const orphen::ported::entity::EntityPool &pool) const
  {
    std::int32_t count = 0;
    for (std::int32_t index = 0; index < actorCount_; ++index)
    {
      const std::uint32_t at = record(static_cast<std::size_t>(index));
      const std::int32_t slot = entitySlot(at);
      const std::uint8_t id = read<std::uint8_t>(at + actor::kId00);
      if (slot < 0 || id >= kFirstFriendlyId)
      {
        continue;
      }
      const auto &entity = pool.slot(static_cast<std::size_t>(slot));
      if (entity.byte95 == id && static_cast<std::int16_t>(entity.staggerTimer12a) > 0)
      {
        ++count;
      }
    }
    return count;
  }


  // FUN_0023f8b8. See the header for why this, and not the battle VM, is what
  // puts an enemy in the actor table.
  std::uint32_t BattleEncounter::FUN_0023f8b8_bind_entity(
      orphen::ported::entity::EntityPool &pool, std::size_t entitySlot,
      const orphen::ported::resource::HitParameterTable *hits)
  {
    if (groupActorArrays_.empty() || entitySlot >= pool.slotCount())
    {
      return 0;
    }
    auto &entity = pool.slot(entitySlot);
    const auto wanted = static_cast<std::uint8_t>(entity.byte95);

    // :12-52. Every group, every record, first id match wins. A record whose
    // +0x0E already reads 0x11 is mid-spawn and keeps its action bytes and its
    // flag word; everything else is wiped back to a fresh participant.
    std::uint32_t at = 0;
    for (std::uint32_t group = 0; group < groupActorArrays_.size() && at == 0; ++group)
    {
      const std::uint32_t base = groupActorArrays_[group];
      for (std::uint32_t index = 0; index < 64u; ++index)
      {
        const std::uint32_t candidate = base + index * kActorRecordStride;
        if (candidate + kActorRecordStride > memory_.size())
        {
          break;
        }
        const std::uint8_t id = read<std::uint8_t>(candidate + actor::kId00);
        if (id == 0)
        {
          break;
        }
        if (id != wanted)
        {
          continue;
        }
        if (read<std::uint8_t>(candidate + actor::kPendingAction0e) != 0x11)
        {
          write<std::uint8_t>(candidate + actor::kGroup02, 0);
          write<std::uint32_t>(candidate + actor::kFlags38, 0);
          write<std::uint8_t>(candidate + actor::kPendingAction0e, 0);
          write<std::uint8_t>(candidate + actor::kCurrentAction0f, 0);
        }
        write<std::uint32_t>(candidate + actor::kFlags10, 0);
        write<std::uint8_t>(candidate + 0x03, 0);
        write<std::uint32_t>(candidate + 0x04, 0);
        at = candidate;
        break;
      }
    }
    if (at == 0)
    {
      return 0;
    }

    // :56-77. Walk the type's attack records and summarise what it can do into
    // +0x10: bit 0x10 for an attack with flag bit 0, 0x20 for bits 1..8, 0x40
    // for bit 9. DAT_00354C64 -- the count FUN_00216078 publishes -- bounds the
    // walk, so a type with no entry in the table contributes nothing.
    if (hits != nullptr)
    {
      const std::uint32_t count = hits->FUN_00216078_count(entity.typeId00);
      std::uint32_t flags = read<std::uint32_t>(at + actor::kFlags10);
      for (std::uint32_t index = 0; index < count; ++index)
      {
        const auto record = hits->FUN_00216078_record(entity.typeId00, index);
        if (!record.has_value())
        {
          continue;
        }
        if ((record->flags & 1u) != 0)
        {
          flags |= 0x10u;
        }
        else if ((record->flags & 0x1FEu) != 0)
        {
          flags |= 0x20u;
        }
        else if ((record->flags & 0x200u) != 0)
        {
          flags |= 0x40u;
        }
      }
      write<std::uint32_t>(at + actor::kFlags10, flags);
    }

    // :79-95. The tail. A record still holding a 0x192 cursor from a previous
    // mid-spawn drops it; a record whose authored spawn x reads 1000 is a
    // "wherever this thing already stands" record and takes the entity's own
    // position, in tenths, instead.
    if (read<std::uint8_t>(at + actor::kPendingAction0e) == 0x11)
    {
      const std::uint8_t cursor = read<std::uint8_t>(at + actor::kCursor0d);
      if (cursor != 0 && pool.slot(cursor).typeId00 == 0x192)
      {
        pool.releaseSlot(cursor);
      }
    }
    else if (read<std::int16_t>(at + actor::kSpawnX14) == 1000)
    {
      write<std::int16_t>(at + actor::kSpawnX14,
                          static_cast<std::int16_t>(entity.positionX20 * 10.0f));
      write<std::int16_t>(at + actor::kSpawnY16,
                          static_cast<std::int16_t>(entity.positionZ24 * 10.0f));
      write<std::int16_t>(at + actor::kSpawnZ18,
                          static_cast<std::int16_t>(entity.positionY28 * 10.0f));
    }
    else
    {
      write<std::int8_t>(at + actor::kGroup02, -1);
    }

    setEntitySlot(at, static_cast<std::int32_t>(entitySlot));
    entity.battleFlags96 |= 1u;
    write<std::int16_t>(at + actor::kTarget2c, -1);
    return at;
  }

  // FUN_00247d80: the index of the record carrying this id, or -1. The scan
  // stops at DAT_00354EBA, so it only ever sees records FUN_0023fc08 counted.
  std::int32_t BattleEncounter::FUN_00247d80_index_for_id(std::uint8_t id) const
  {
    for (std::int32_t index = 0; index < actorCount_; ++index)
    {
      if (read<std::uint8_t>(record(static_cast<std::size_t>(index)) + actor::kId00) == id)
      {
        return index;
      }
    }
    return -1;
  }

  // FUN_0023eff8. A record counts when it has an entity, its id is below 0x50
  // -- the enemy side of the line -- and the entity is still carrying that id
  // in +0x95. Hit points are *not* tested, so this is "how many enemies are in
  // the fight", not "how many are still standing"; FUN_0023f080 is the one
  // that checks.
  std::int32_t BattleEncounter::FUN_0023eff8_bound_enemy_count(
      const orphen::ported::entity::EntityPool &pool) const
  {
    std::int32_t count = 0;
    for (std::int32_t index = 0; index < actorCount_; ++index)
    {
      const std::uint32_t at = record(static_cast<std::size_t>(index));
      const std::int32_t slot = entitySlot(at);
      if (slot < 0 || static_cast<std::size_t>(slot) >= orphen::ported::entity::kEntitySlotCount)
      {
        continue;
      }
      const std::uint8_t id = read<std::uint8_t>(at + actor::kId00);
      if (id >= kFirstFriendlyId)
      {
        continue;
      }
      if (pool.slot(static_cast<std::size_t>(slot)).byte95 == id)
      {
        ++count;
      }
    }
    return count;
  }

  // FUN_00244248, **the action request**, and the one function that decides
  // whether an AI script's order is taken or bounced.
  //
  // The block it writes into is chosen by the entity's +0x95: below 11 that is
  // a party slot and the block is `DAT_0031D780 + slot * 0x3C`, which is the
  // control block *plus 0x0C*; from 11 up it is an actor id and the block is
  // `DAT_00354EB4 + FUN_00247d80(id) * 0x3C + 0x0C`. Both are biased by the
  // same 0x0C, which is why the decompilation spells the pending and current
  // action bytes `[2]` and `[3]` -- they are the record's +0x0E and +0x0F, the
  // same two bytes an enemy reaches through its entity's +0x198.
  //
  //   if (!force && (flags38 & 1) && pending != 0x0A && pending != 0x06) {
  //     if (pending == 0x0B) { pending = action; return 1; }
  //     if (current != 0x06) return -1;          // busy: bounce it
  //   }
  //   pending = action; return 1;
  //
  // So bit 0 of +0x38 -- the bit the enemy's own action check sets when it
  // takes an order, and its state 1 clears when it goes idle again -- is what
  // makes the AI script's `aiact` opcode spin instead of stamping over an
  // attack in progress.
  std::int32_t BattleEncounter::FUN_00244248_request_action(const VmEnvironment &environment,
                                                            std::int32_t entityId,
                                                            std::uint8_t action,
                                                            bool force)
  {
    if (entityId < 11)
    {
      if (!environment.FUN_00244248_party)
      {
        return 0;
      }
      return environment.FUN_00244248_party(static_cast<std::uint8_t>(entityId), action, force);
    }

    const std::int32_t index = FUN_00247d80_index_for_id(static_cast<std::uint8_t>(entityId));
    if (index < 0)
    {
      return 0;
    }
    const std::uint32_t at = record(static_cast<std::size_t>(index));

    if (!force)
    {
      const std::uint32_t flags = read<std::uint32_t>(at + actor::kFlags38);
      const std::int8_t pending = read<std::int8_t>(at + actor::kPendingAction0e);
      if ((flags & 1u) != 0 && pending != 0x0A && pending != 0x06)
      {
        if (pending == 0x0B)
        {
          write<std::uint8_t>(at + actor::kPendingAction0e, action);
          return 1;
        }
        if (read<std::int8_t>(at + actor::kCurrentAction0f) != 0x06)
        {
          return -1;
        }
      }
    }
    write<std::uint8_t>(at + actor::kPendingAction0e, action);
    return 1;
  }

  // FUN_0023fd30:44-53 and :57-90, the VM loop, in the one form both callers
  // use:
  //
  //   while (true) {
  //     pbGpffffaf3c = block->pc;
  //     yield = handler[*pc](block, yield);
  //     block->pc = pbGpffffaf3c;
  //     if (0 <= (short)yield) break;
  //     yield = 0;
  //   }
  //
  // A handler that returns a negative value has not finished the frame's work
  // and the loop runs the next opcode immediately; anything else is stored as
  // the yield and ends the step. Every handler moves the program counter
  // itself -- the loop only saves and restores it around the call, because the
  // handler writes it through the global DAT_00354EAC.
  //
  // Seven of the nineteen are bare LAB_ blocks with no src/FUN_*.c; their
  // bodies were recovered from SLUS_200.11 and are named in the table below.
  //
  // s14_e012's master script, at 0x1A0C, is the whole shape of the thing:
  //
  //   1a0c  12  FUN_00242c40(500, 0)        script variable 25 = 500, which is
  //                                         what makes opcode 0xBD method 0x68
  //                                         the *target display*
  //   1a14  18  install actor script, id 0x1E   ... and 0x1F, 0x20, 0x22, 0x23
  //   1a3c   5  sub-op 1: wait 2 ticks
  //   1a40   3  living enemies == 0 ? jump +0x14 (out) : fall through
  //   1a48   3  unconditional jump -12, back to the wait
  //
  // and the five scripts it installs are five overlapping tails of one body:
  //
  //   1a8c   5  sub-op 1: wait 0x78            (only the two longest have it)
  //   1a94  16  sub-op 0: 0..0x3B ticks, randomised
  //   1a98  13  sub-op 0x80: request action 6  -- go idle, face the target
  //   1a9c  17  sub-op 1: hold while any actor is attacking
  //   1aa0  13  sub-op 0x80: request action 2  -- close and strike
  //   1aa4  17  sub-op 0: hold until this record's +0x0F is back to 6
  //   1aa8  16  sub-op 0: another 0..0x3B
  //   1aac  16  sub-op 2: 0x1E ticks per enemy still in the fight
  //   ...   the same again with action 4, then a jump back to 1a94
  //
  // So an enemy's whole behaviour is: wait a random beat, take a turn only
  // when nobody else is mid-attack, close, wait for the strike to finish, wait
  // a beat scaled by how crowded the fight is, repeat.
  bool BattleEncounter::stepVmBlock(VmBlock &block, const VmEnvironment &environment,
                                    VmStepResult &result)
  {
    const orphen::ported::entity::EntityPool *pool = environment.pool;

    // Every `continue` below is a handler that returned a negative value, and
    // FUN_0023FD30 answers that by zeroing +0x2E before the next opcode runs
    // (`if (-1 < yield << 0x10) break; yield = 0;`), so the zeroing lives in the
    // loop's increment where no `continue` can skip it. Without it a yield
    // parked up by opcode 10 leaked into the next timed wait: opcode 5 sub-op
    // 1 only loads its `operand * 2` when it arrives with zero, and s14_e004's
    // master entered its 240-tick wait still holding the 200 frames it had
    // spent waiting for the first hit, so it ran out after 100 frames.
    for (int guard = 0; guard < 256; ++guard, block.yield = 0)
    {
      const std::uint8_t opcode = read<std::uint8_t>(block.pc);
      const std::uint32_t pc = block.pc;
      std::int32_t yield = 0;
      bool handled = true;
      if (gBattleVmTrace)
      {
        std::printf("[bvm] f=%u %s%d pc=0x%x op=%u bytes=%02x %02x %02x %02x %02x %02x %02x %02x yield=%d\n",
                    gBattleVmTraceFrame, block.member >= 0 ? "member" : (block.record == 0 ? "master" : "record@0x"),
                    block.member >= 0 ? block.member : static_cast<int>(block.record), pc, opcode,
                    read<std::uint8_t>(pc), read<std::uint8_t>(pc + 1), read<std::uint8_t>(pc + 2),
                    read<std::uint8_t>(pc + 3), read<std::uint8_t>(pc + 4), read<std::uint8_t>(pc + 5),
                    read<std::uint8_t>(pc + 6), read<std::uint8_t>(pc + 7), block.yield);
      }

      switch (opcode)
      {
      case 0: // LAB_00241A58: pc += 4, yield 0.
        block.pc = pc + 4;
        yield = 0;
        break;

      case 1: // LAB_00241A70: pc -= *(u16 *)(pc + 2), yield 0.
        block.pc = pc - read<std::uint16_t>(pc + 2);
        yield = 0;
        break;

      case 3:
      {
        // FUN_00242000. Count something, compare it, and either branch by the
        // signed halfword at +6 or fall through eight bytes.
        //
        //   +1  0 = equal, 1 = the count is below the operand
        //   +2  0 = "is the actor at +3 alive at all", 1 = "how many enemies
        //           are still standing", anything else = branch unconditionally
        //   +4  the operand
        //   +6  the branch, in bytes, signed
        std::int32_t count = 0;
        const std::int8_t mode = read<std::int8_t>(pc + 2);
        const std::int8_t compare = read<std::int8_t>(pc + 1);
        if (mode == 0)
        {
          const std::int32_t slot =
              pool != nullptr ? FUN_00248f18_find_by_tag(*pool, read<std::uint8_t>(pc + 3)) : -1;
          if (slot < 1)
          {
            block.pc = pc + read<std::int16_t>(pc + 6);
            continue;
          }
          count = static_cast<std::int16_t>(pool->slot(static_cast<std::size_t>(slot)).staggerTimer12a);
          if (count < 0)
          {
            count = 0;
          }
        }
        else if (mode == 1)
        {
          count = pool != nullptr ? FUN_0023f080_living_enemy_count(*pool) : 0;
        }
        else
        {
          block.pc = pc + read<std::int16_t>(pc + 6);
          continue;
        }

        const std::int16_t operand = read<std::int16_t>(pc + 4);
        if (compare == 0 ? (count == operand) : (compare != 1 ? true : (count < operand)))
        {
          block.pc = pc + read<std::int16_t>(pc + 6);
          continue;
        }
        block.pc = pc + 8;
        continue;
      }

      case 4:
      {
        // FUN_00242188, **the ten-way utility opcode**. Its sub-op at +0x01
        // picks the body, and the three ways it ends are all different:
        //
        //   pc += 8 / 0xC and return -1   the loop runs the next opcode now
        //   pc += 8 / 0xC and return 0    the frame ends here
        //   pc unmoved and return yield+1 the same instruction is retried next
        //                                 frame -- LAB_00242440, the only
        //                                 place in the function that parks
        //
        // Sub-ops 6..9 name the block they act on with a byte, and **zero means
        // the block the VM is running on**; anything else goes through
        // FUN_0023EBA0, which resolves ids below 10 to a control block and the
        // rest to an actor record. Sub-ops 3 and 4 do not: they index the
        // control blocks directly as `byte - 1`.
        //
        // s14_e031's master script is two of these and nothing else. At 0x19DC
        // sub-op 6 ORs bit 2 into control block 1's +0x38, and at 0x19E0 -- an
        // address the loop only reaches by jumping *into* the middle of that
        // instruction, which this VM's scripts do routinely -- sub-op 0 asks
        // FUN_00242C40 for camera mode 10 and parks until it is granted.
        const std::int8_t sub = read<std::int8_t>(pc + 1);

        // FUN_0023EBA0 plus the "zero means me" rule the four block sub-ops
        // share. `member` >= 0 is a control block; otherwise `record` is a
        // record offset, and 0 means the master pseudo-record, which the port
        // models as loose fields rather than as memory.
        struct Resolved
        {
          std::int32_t member = -1;
          std::uint32_t record = 0;
          bool valid = false;
        };
        const auto resolve = [&](std::uint8_t id, bool includeDead) -> Resolved
        {
          Resolved found;
          if (id == 0)
          {
            if (block.member >= 0)
            {
              found.member = block.member;
              found.valid = true;
              return found;
            }
            found.record = block.record;
            found.valid = block.record != 0;
            return found;
          }
          if (id < 10)
          {
            if (environment.FUN_0023eba0_find_control_block)
            {
              found.member = environment.FUN_0023eba0_find_control_block(id, includeDead);
              found.valid = found.member >= 0;
            }
            return found;
          }
          found.record = FUN_0023eba0_find_record(id, includeDead);
          found.valid = found.record != 0;
          return found;
        };
        const auto readField = [&](const Resolved &at, std::uint32_t offset, int width) -> std::uint32_t
        {
          if (at.member >= 0)
          {
            return environment.DAT_0031d7b0_read
                       ? environment.DAT_0031d7b0_read(at.member, offset, width)
                       : 0u;
          }
          if (width == 1)
          {
            return read<std::uint8_t>(at.record + offset);
          }
          if (width == 2)
          {
            return read<std::uint16_t>(at.record + offset);
          }
          return read<std::uint32_t>(at.record + offset);
        };
        const auto writeField = [&](const Resolved &at, std::uint32_t offset, int width,
                                    std::uint32_t value)
        {
          if (at.member >= 0)
          {
            if (environment.DAT_0031d7b0_write)
            {
              environment.DAT_0031d7b0_write(at.member, offset, width, value);
            }
            return;
          }
          if (width == 1)
          {
            write<std::uint8_t>(at.record + offset, static_cast<std::uint8_t>(value));
          }
          else if (width == 2)
          {
            write<std::uint16_t>(at.record + offset, static_cast<std::uint16_t>(value));
          }
          else
          {
            write<std::uint32_t>(at.record + offset, value);
          }
        };

        if (sub == 0)
        {
          // FUN_00242C40(mode, delay), the same camera request opcode 12 makes.
          // Granted means the next opcode runs immediately; refused parks on
          // this instruction and tries again next frame.
          const std::int16_t mode = read<std::int16_t>(pc + 4);
          const std::int16_t delay = read<std::int16_t>(pc + 6);
          if (FUN_00242c40_request_camera(mode, delay, environment, result) > 0)
          {
            block.pc = pc + 8;
            continue;
          }
          yield = static_cast<std::int16_t>(block.yield + 1);
          break;
        }

        if (sub == 1)
        {
          // Script-variable arithmetic. `+0x02` picks the operation and `+0x03`
          // the destination index; note the immediate form writes the index at
          // +0x04 and the three-address forms write the one at +0x03.
          const std::int8_t op = read<std::int8_t>(pc + 2);
          const std::uint32_t left = read<std::uint16_t>(pc + 4);
          const std::uint32_t right = read<std::uint16_t>(pc + 6);
          const auto var = [&](std::uint32_t index) -> std::int32_t
          {
            return index < environment.scriptVarCount
                       ? static_cast<std::int32_t>(environment.scriptVars[index])
                       : 0;
          };
          const auto setVar = [&](std::uint32_t index, std::int32_t value)
          {
            if (index < environment.scriptVarCount)
            {
              environment.scriptVars[index] = static_cast<std::uint32_t>(value);
            }
          };
          if (op == 0)
          {
            setVar(left, static_cast<std::int32_t>(right));
          }
          else
          {
            const std::uint32_t destination = read<std::uint8_t>(pc + 3);
            if (op == 1)
            {
              setVar(destination, var(left) + var(right));
            }
            else if (op == 2)
            {
              setVar(destination, var(left) - var(right));
            }
            else if (op == 3)
            {
              setVar(destination, var(left) * var(right));
            }
            else if (op == 4 && var(right) != 0)
            {
              // The original traps on a zero divisor rather than guarding it.
              setVar(destination, var(left) / var(right));
            }
          }
          block.pc = pc + 8;
          continue;
        }

        if (sub == 2)
        {
          // Send every bound record somewhere: request action 8 and set the
          // home spot at +0x14. `+0x02` chooses between the three halfwords the
          // instruction carries and the record's own +0x26..+0x2A, and it also
          // decides whether the instruction is eight bytes or twelve.
          const bool useOwnSpot = read<std::int8_t>(pc + 2) != 0;
          const std::int32_t count = DAT_00354eba_actorCount();
          for (std::int32_t index = 0; index < count; ++index)
          {
            const std::uint32_t record = actorArray_ + static_cast<std::uint32_t>(index) *
                                                           kActorRecordStride;
            if (read<std::int32_t>(record + actor::kEntity08) == 0)
            {
              continue;
            }
            write<std::uint8_t>(record + actor::kPendingAction0e, 8);
            if (useOwnSpot)
            {
              write<std::uint16_t>(record + actor::kSpawnX14,
                                   read<std::uint16_t>(record + 0x26));
              write<std::uint16_t>(record + actor::kSpawnZ18,
                                   read<std::uint16_t>(record + 0x2A));
              write<std::uint16_t>(record + actor::kSpawnY16,
                                   read<std::uint16_t>(record + 0x28));
            }
            else
            {
              write<std::uint16_t>(record + actor::kSpawnX14, read<std::uint16_t>(pc + 4));
              write<std::uint16_t>(record + actor::kSpawnY16, read<std::uint16_t>(pc + 6));
              write<std::uint16_t>(record + actor::kSpawnZ18, read<std::uint16_t>(pc + 8));
            }
          }
          block.pc = pc + (useOwnSpot ? 8u : 0xCu);
          yield = 0;
          break;
        }

        if (sub == 3 || sub == 4)
        {
          // Hand one party member an order, but **only while it is idle**: a
          // pending action already in +0x0E parks the instruction instead of
          // overwriting it, which is what keeps a scripted beat from cutting
          // off the move the player just started. 0x81 is the order; bit 0x80
          // is the "forced" flag the state machine strips.
          const std::int32_t member = static_cast<std::int32_t>(read<std::uint8_t>(pc + 2)) - 1;
          const std::uint32_t pending =
              environment.DAT_0031d7b0_read
                  ? environment.DAT_0031d7b0_read(member, control::kPendingAction0e, 1)
                  : 0u;
          if (pending == 0)
          {
            if (environment.DAT_0031d7b0_write)
            {
              environment.DAT_0031d7b0_write(member, control::kPendingAction0e, 1, 0x81);
            }
            if (sub == 4 && pool != nullptr && environment.DAT_0031d7b0_write)
            {
              // Sub-op 4 also aims it, by the same tag search opcode 13 uses.
              // The 0x4000 is not a slot bias -- FUN_00249610 reads +0x2C's
              // low bits as the slot and that bit as "the script chose this".
              const std::int32_t slot =
                  FUN_00248f18_find_by_tag(*pool, read<std::uint8_t>(pc + 6));
              environment.DAT_0031d7b0_write(
                  member, control::kTarget2c, 2,
                  static_cast<std::uint16_t>(static_cast<std::int16_t>(slot + 0x4000)));
            }
            block.pc = pc + 8;
            yield = block.yield;
            break;
          }
          yield = static_cast<std::int16_t>(block.yield + 1);
          break;
        }

        if (sub == 5)
        {
          // Twelve bytes, no effect. The operands are read by nothing.
          block.pc = pc + 0xC;
          continue;
        }

        if (sub == 6)
        {
          const Resolved at = resolve(read<std::uint8_t>(pc + 2), false);
          if (at.valid && readField(at, control::kEntity08, 4) != 0)
          {
            const std::int8_t mode = read<std::int8_t>(pc + 3);
            const std::uint32_t operand = read<std::uint32_t>(pc + 4);
            std::uint32_t flags = readField(at, control::kFlags38, 4);
            if (mode == 0)
            {
              flags |= operand;
            }
            else if (mode == 1)
            {
              flags &= operand;
            }
            else if (mode == 2)
            {
              flags = read<std::uint8_t>(pc + 4);
            }
            else if (mode == 4)
            {
              flags &= ~operand;
            }
            writeField(at, control::kFlags38, 4, flags);
          }
          block.pc = pc + 8;
          continue;
        }

        if (sub == 7)
        {
          // Note the id byte is at +0x03 here and at +0x02 in every other
          // block sub-op, and that this one passes `includeDead`.
          const Resolved at = resolve(read<std::uint8_t>(pc + 3), true);
          if (at.valid)
          {
            writeField(at, actor::kStat24, 1, read<std::uint8_t>(pc + 4));
            writeField(at, actor::kStat25, 1, read<std::uint8_t>(pc + 6));
          }
          block.pc = pc + 8;
          continue;
        }

        if (sub == 8 || sub == 9)
        {
          // The target preference ring. Sub-op 8 drops the current target
          // (+0x2C = -1) and writes three entries; sub-op 9 clears it to zero
          // and writes seven, and takes twelve bytes rather than eight.
          const Resolved at = resolve(read<std::uint8_t>(pc + 2), true);
          const int entries = (sub == 8) ? 3 : 7;
          if (at.valid)
          {
            writeField(at, actor::kTarget2c, 2, (sub == 8) ? 0xFFFFu : 0u);
            for (int entry = 0; entry < entries; ++entry)
            {
              // Sub-op 8's three bytes are +0x03, +0x04 and **+0x06** -- it
              // skips +0x05 -- where sub-op 9's seven run straight through.
              const std::uint32_t source =
                  (sub == 8) ? pc + 3 + static_cast<std::uint32_t>(entry == 2 ? 3 : entry)
                             : pc + 3 + static_cast<std::uint32_t>(entry);
              writeField(at, actor::kRing1d + static_cast<std::uint32_t>(entry), 1,
                         read<std::uint8_t>(source));
            }
          }
          block.pc = pc + ((sub == 8) ? 8u : 0xCu);
          continue;
        }

        // Sub-op 10 and up: the original returns the yield with the program
        // counter untouched, so the script sits on the instruction forever.
        yield = block.yield;
        break;
      }

      case 5:
      {
        // FUN_00242660. Sub-op 1 is the timer wait: the first visit returns
        // `operand * 2` as the yield and the later ones spend it with
        // FUN_00248e00, advancing four bytes when it runs out. Sub-op 0 waits
        // for an actor to exist; sub-op 3 stamps every bound record's +0x02
        // (not ported).
        //
        // Sub-op 5 holds while script variable 25 -- the camera mode opcode
        // 12 requests -- still equals the operand, then runs on. Sub-op 6 is
        // **the end of the battle**: it raises bit 8 of DAT_00354FC2, which
        // FUN_0023fd30:286 answers by sending every member home on action 0x87
        // and stopping the command input. With the battle suspended it raises
        // 0x18 instead and holds.
        const std::int8_t sub = read<std::int8_t>(pc + 1);
        if (sub == 0)
        {
          // FUN_00248F18 returns the slot, so "below one" is "not found, or
          // only the lead".
          const std::int16_t tag = read<std::int16_t>(pc + 2);
          const std::int32_t slot =
              tag < 1 || tag > 0x7F || pool == nullptr
                  ? -1
                  : FUN_00248f18_find_by_tag(*pool, static_cast<std::uint8_t>(tag));
          if (slot < 1)
          {
            block.pc = pc + 4;
          }
          yield = 0;
          break;
        }
        if (sub == 5)
        {
          const std::uint32_t mode = environment.scriptVars != nullptr && environment.scriptVarCount > 25
                                         ? environment.scriptVars[25]
                                         : 0u;
          if (static_cast<std::uint32_t>(read<std::uint16_t>(pc + 2)) == mode)
          {
            yield = 0;
          }
          else
          {
            block.pc = pc + 4;
            yield = -1;
          }
          break;
        }
        if (sub == 6)
        {
          yield = 0;
          if (environment.DAT_00354ecc_suspended == 0)
          {
            std::int32_t countdown = static_cast<std::int16_t>(block.yield - 1);
            if (environment.DAT_00354fc2_battleState != nullptr &&
                (*environment.DAT_00354fc2_battleState & 8u) == 0)
            {
              *environment.DAT_00354fc2_battleState =
                  static_cast<std::uint16_t>(*environment.DAT_00354fc2_battleState | 8u);
              countdown = -1;
            }
            yield = countdown;
            if (yield < 0)
            {
              block.pc = pc + 4;
            }
          }
          else if (environment.DAT_00354fc2_battleState != nullptr)
          {
            *environment.DAT_00354fc2_battleState =
                static_cast<std::uint16_t>(*environment.DAT_00354fc2_battleState | 0x18u);
          }
          break;
        }
        if (sub != 1)
        {
          handled = false;
          break;
        }
        if (block.yield == 0)
        {
          yield = static_cast<std::int16_t>(read<std::uint16_t>(pc + 2) << 1);
        }
        else
        {
          yield = FUN_00248e00_step_slow(static_cast<std::int16_t>(block.yield),
                                         environment.frameTicks);
          if (yield == 0)
          {
            block.pc = pc + 4;
          }
        }
        break;
      }

      case 8: // LAB_00240C58: pc += 6, yield 0.
        block.pc = pc + 6;
        yield = 0;
        break;

      case 9:
        // LAB_00240C70: `block->+0x34 = pc; pc += count * 16 + 4`, return -1.
        // FUN_00240870 walks what this installs; see FUN_00240870_walk_triggers.
        block.triggers = pc;
        block.pc = pc + 4 + static_cast<std::uint32_t>(read<std::int16_t>(pc + 2)) * 16u;
        result.triggerTableInstalled = true;
        continue;

      case 10: // LAB_00240C98: return yield + 1, pc unmoved.
        yield = static_cast<std::int16_t>(block.yield + 1);
        break;

      case 11:
      {
        // LAB_00240CB0: script variable [*(u16 *)(pc + 2)] against the dword at
        // +4. Equal advances eight bytes and continues; otherwise the step ends
        // with a yield of 1, so the comparison is retried next frame.
        const std::uint32_t index = read<std::uint16_t>(pc + 2);
        const std::uint32_t wanted = read<std::uint32_t>(pc + 4);
        const std::uint32_t value =
            index < environment.scriptVarCount ? environment.scriptVars[index] : 0u;
        if (value == wanted)
        {
          block.pc = pc + 8;
          continue;
        }
        yield = 1;
        break;
      }

      case 12:
      {
        // FUN_00240ce8 sub-op 0 -> FUN_00242c40(mode, delay): script variable
        // 25 takes the mode, unless it is already 1000 or more. The five camera
        // globals FUN_00242c40 also writes belong to the swing this port does
        // not reproduce.
        if (read<std::int8_t>(pc + 1) == 0)
        {
          const std::int16_t mode = read<std::int16_t>(pc + 4);
          if (mode > 0 && environment.scriptVarCount > 25 &&
              static_cast<std::int32_t>(environment.scriptVars[25]) < 1000)
          {
            environment.scriptVars[25] = static_cast<std::uint32_t>(mode);
            result.cameraMode = mode;
          }
        }
        block.pc = pc + 8;
        continue;
      }

      case 13:
      {
        // FUN_00240d78, **the order**. `+0x03` names the record -- zero means
        // the one the VM is running on -- and the sub-op at `+0x01` picks how
        // hard the request pushes:
        //
        //   0x01  FUN_00244248(entity, +0x02, force)   always taken
        //   0x02  FUN_00244248(entity, +0x02, 0)       taken or dropped
        //   0x80  the same, but a bounce parks the script here and it is tried
        //         again next frame -- unless the actor has died in the meantime
        //
        // and three that only a party member's script uses -- the companions'
        // whole AI (FUN_00243F80 installs it, PTR_DAT_0031D1A8):
        //
        //   0x40  roll a loadout slot and order it
        //   0x10  order the slot `+0x02` names
        //   0x20  turn a held charge into its release
        //
        // See FUN_00240d78_party_order. Every path returns 0, so an order is
        // the last thing a script does in a frame.
        const std::int8_t sub = read<std::int8_t>(pc + 1);
        const bool partySub = sub == 0x40 || sub == 0x10 || sub == 0x20;
        if (sub != 1 && sub != 2 && sub != -0x80 && !partySub)
        {
          handled = false;
          break;
        }

        // FUN_0023EBA0(byte, 1): a control block or a record by id, or the
        // block this script runs on. s14_e003's victory orders the player's
        // own control block (id 1) into action 0x87 this way.
        const std::uint8_t named = read<std::uint8_t>(pc + 3);
        const BlockRef target = named != 0 ? FUN_0023eba0_lookup(named, true, environment) : selfRef(block);
        if (!target.valid())
        {
          block.pc = pc + 4;
          continue;
        }

        const std::int32_t slot = blockEntity(target, environment);
        const bool bound = slot >= 0 &&
                           static_cast<std::size_t>(slot) < orphen::ported::entity::kEntitySlotCount &&
                           pool != nullptr;
        if (partySub)
        {
          if (bound && FUN_00240d78_party_order(sub, pc, pool->slot(static_cast<std::size_t>(slot)),
                                                environment, result))
          {
            block.pc = pc + 4;
          }
          yield = 0;
          break;
        }
        std::int32_t accepted = 1;
        if (bound)
        {
          const std::int32_t entityId =
              static_cast<std::int8_t>(pool->slot(static_cast<std::size_t>(slot)).byte95);
          accepted = FUN_00244248_request_action(environment, entityId,
                                                 read<std::uint8_t>(pc + 2), sub == 1);
        }

        if (accepted < 0)
        {
          ++result.actionsRefused;
        }
        else
        {
          ++result.actionsRequested;
        }

        // Only sub-op 0x80 waits for a bounce, and only while the actor is
        // still alive -- a dead one would spin here forever.
        bool advance = true;
        if (sub == -0x80 && accepted < 0 && bound &&
            static_cast<std::int16_t>(pool->slot(static_cast<std::size_t>(slot)).staggerTimer12a) > 0)
        {
          advance = false;
        }
        if (advance)
        {
          block.pc = pc + 4;
        }
        yield = 0;
        break;
      }

      case 14: // LAB_00241640: return the yield unchanged, pc unmoved.
        yield = static_cast<std::int16_t>(block.yield);
        break;

      case 16:
      {
        // FUN_00241698, the delay. The first visit rolls a tick count and arms
        // it with FUN_00248e48 -- `(n << 21) >> 16`, which is n truncated to
        // eleven bits and multiplied by 32, the same 32-ticks-per-unit the
        // enemy idle hold uses -- and every visit after that spends it with
        // FUN_00248e58, advancing four bytes on the frame it lands on zero.
        //
        //   0  a random 0..(operand|1)-1, or nothing at all when the operand
        //      is zero
        //   1  the same, biased by the member's DAT_0031DAD4 aggression
        //   2  the operand times the number of enemies in the fight
        //   3  a random operand, times the same
        //
        // Sub-op 1 is the companions' (PTR_DAT_0031D1A8): `rand % a + a`,
        // where `a` is the member's aggression halfword at DAT_0031DAD4 +
        // (n - 1) * 0xC, n the block entity's +0x95, and zero reads as one.
        std::int16_t remaining = block.yield;
        if (remaining == 0)
        {
          const std::int8_t sub = read<std::int8_t>(pc + 1);
          const std::uint16_t operand = read<std::uint16_t>(pc + 2);
          std::int32_t ticks = 0;
          if (sub == 0)
          {
            if (operand != 0 && environment.FUN_00216868_random)
            {
              ticks = static_cast<std::int16_t>(
                  static_cast<std::int32_t>(environment.FUN_00216868_random() & 0xFFFFu) %
                  static_cast<std::int32_t>(static_cast<std::int16_t>(operand | 1u)));
            }
          }
          else if (sub == 1)
          {
            std::int32_t aggression = 1;
            const std::int32_t self = blockEntity(selfRef(block), environment);
            if (self >= 0 && pool != nullptr &&
                static_cast<std::size_t>(self) < orphen::ported::entity::kEntitySlotCount &&
                environment.DAT_0031d300_read)
            {
              const std::int32_t n = static_cast<std::int8_t>(pool->slot(static_cast<std::size_t>(self)).byte95);
              const auto value = static_cast<std::int16_t>(environment.DAT_0031d300_read(
                  static_cast<std::uint32_t>(0x0031DAD4 + (n - 1) * 0x0C), 2));
              if (value != 0)
              {
                aggression = value;
              }
            }
            const std::uint32_t draw =
                environment.FUN_00216868_random ? (environment.FUN_00216868_random() & 0xFFFFu) : 0u;
            ticks = static_cast<std::int16_t>(
                static_cast<std::int16_t>(static_cast<std::int32_t>(draw) % aggression) + aggression);
          }
          else if (sub == 2 || sub == 3)
          {
            std::int16_t base = static_cast<std::int16_t>(operand);
            if (sub == 3)
            {
              base = environment.FUN_00216868_random
                         ? static_cast<std::int16_t>(
                               static_cast<std::int32_t>(environment.FUN_00216868_random() & 0xFFFFu) %
                               static_cast<std::int32_t>(static_cast<std::int16_t>(operand | 1u)))
                         : static_cast<std::int16_t>(0);
            }
            const std::int32_t enemies = pool != nullptr ? FUN_0023eff8_bound_enemy_count(*pool) : 0;
            ticks = static_cast<std::int16_t>(base * enemies);
            if (ticks == 0)
            {
              ticks = 1;
            }
          }
          else
          {
            handled = false;
            break;
          }
          // FUN_00248e48.
          remaining = static_cast<std::int16_t>(
              (static_cast<std::int32_t>(ticks) << 21) >> 16);
          if (remaining == 0)
          {
            remaining = 1;
          }
        }
        // FUN_00248e58: spend a whole frame's ticks, floored at zero.
        const std::uint16_t before = static_cast<std::uint16_t>(remaining);
        std::uint16_t after = 0;
        if (before != 0)
        {
          after = static_cast<std::uint16_t>(before -
                                             static_cast<std::uint16_t>(environment.frameTicks));
          if (before < after)
          {
            after = 0;
          }
        }
        if (after == 0)
        {
          block.pc = pc + 4;
        }
        yield = static_cast<std::int16_t>(after);
        break;
      }

      case 17:
      {
        // FUN_00241830, the gate. It never advances until its condition is met,
        // and when it is met it returns -1 so the next opcode runs in the same
        // frame.
        //
        //   0  hold until the record at +0x02 -- zero meaning this one -- has
        //      its *current* action byte equal to +0x03, or has died. This is
        //      the "wait for the strike to finish" half of an enemy's loop, and
        //      it is skipped entirely while DAT_00354ECC has the battle
        //      suspended.
        //   1  hold while **any** record is attacking: current or pending in
        //      2..5. One actor at a time is the whole reason enemies take
        //      turns instead of swarming.
        //   2  the same, but only counting records aimed at the same target.
        const std::int8_t sub = read<std::int8_t>(pc + 1);
        if (sub == 0)
        {
          yield = block.yield;
          if (environment.DAT_00354ecc_suspended == 0)
          {
            const std::uint8_t named = read<std::uint8_t>(pc + 2);
            const BlockRef target =
                named != 0 ? FUN_0023eba0_lookup(named, false, environment) : selfRef(block);
            bool done = !target.valid();
            if (!done)
            {
              const std::int32_t slot = blockEntity(target, environment);
              if (slot < 0 ||
                  static_cast<std::size_t>(slot) >= orphen::ported::entity::kEntitySlotCount ||
                  pool == nullptr ||
                  static_cast<std::int16_t>(
                      pool->slot(static_cast<std::size_t>(slot)).staggerTimer12a) < 1)
              {
                done = true;
              }
              else if (static_cast<std::int8_t>(blockField(target, actor::kCurrentAction0f, 1, environment)) ==
                       read<std::int8_t>(pc + 3))
              {
                done = true;
              }
            }
            if (done)
            {
              block.pc = pc + 4;
              yield = -1;
            }
          }
        }
        else if (sub == 1 || sub == 2)
        {
          const std::int16_t ownTarget = read<std::int16_t>(block.record + actor::kTarget2c);
          bool busy = false;
          for (std::int32_t index = 0; index < actorCount_ && !busy; ++index)
          {
            const std::uint32_t at = record(static_cast<std::size_t>(index));
            if (entitySlot(at) < 0)
            {
              continue;
            }
            if (sub == 2 && read<std::int16_t>(at + actor::kTarget2c) != ownTarget)
            {
              continue;
            }
            const std::uint8_t current =
                static_cast<std::uint8_t>(read<std::uint8_t>(at + actor::kCurrentAction0f) - 2u);
            const std::uint8_t pending =
                static_cast<std::uint8_t>(read<std::uint8_t>(at + actor::kPendingAction0e) - 2u);
            if (current < 4 || pending < 4)
            {
              busy = true;
            }
          }
          if (busy)
          {
            yield = block.yield;
          }
          else
          {
            block.pc = pc + 4;
            yield = -1;
          }
        }
        else
        {
          yield = block.yield;
        }
        break;
      }

      case 18:
      {
        // FUN_002419e8: install a per-actor script. `+0x02` names the record --
        // zero means the record the VM is already running on, which for the
        // master pseudo-record is nothing -- and `+0x04` is the offset from
        // this instruction to the script body. +0x38 bit 0x20 is what makes
        // FUN_0023fd30's second loop step it.
        //
        // The id is a full halfword, so 0xFFFF reaches the master itself, and
        // below 10 a party control block: s14_e003 installs scripts on both.
        const std::int16_t id = read<std::int16_t>(pc + 2);
        const BlockRef target =
            id != 0 ? FUN_0023eba0_lookup(static_cast<std::uint16_t>(id), false, environment) : selfRef(block);
        if (target.valid())
        {
          setBlockField(target, actor::kScriptPc30, 4, pc + read<std::uint32_t>(pc + 4), environment);
          setBlockField(target, actor::kFlags38, 4,
                        blockField(target, actor::kFlags38, 4, environment) | 0x20u, environment);
          ++result.actorScriptsInstalled;
        }
        block.pc = pc + 8;
        continue;
      }

      default:
        handled = false;
        break;
      }

      if (!handled)
      {
        result.halted = true;
        result.haltOpcode = opcode;
        result.haltOffset = pc;
        return false;
      }

      block.yield = static_cast<std::int16_t>(yield);
      if (static_cast<std::int16_t>(yield) >= 0)
      {
        break;
      }
      block.yield = 0;
    }
    return true;
  }

  BattleEncounter::MasterStepResult BattleEncounter::FUN_0023fd30_step_master_script(
      const VmEnvironment &environment)
  {
    MasterStepResult result;
    if (!available() || masterPc_ == 0 || masterHalted_)
    {
      return result;
    }

    VmBlock block;
    block.record = 0; // DAT_0031DBA8, which has no record fields of its own
    block.pc = masterPc_;
    block.yield = masterYield_;
    block.triggers = masterTriggers_;

    if (!stepVmBlock(block, environment, result))
    {
      masterHalted_ = true;
      masterHaltOpcode_ = result.haltOpcode;
      masterHaltOffset_ = result.haltOffset;
    }

    masterPc_ = block.pc;
    masterYield_ = block.yield;
    masterTriggers_ = block.triggers;

    // FUN_0023fd30:55-57, after the step loop.
    if (!masterHalted_ && masterTriggers_ != 0)
    {
      BlockRef master;
      master.kind = BlockRef::Kind::Master;
      FUN_00240870_walk_triggers(master, environment);
    }
    return result;
  }

  BattleEncounter::BlockRef BattleEncounter::FUN_0023eba0_lookup(std::uint16_t id, bool includeDead,
                                                                 const VmEnvironment &environment) const
  {
    BlockRef found;
    if (id == 0xFFFF)
    {
      found.kind = BlockRef::Kind::Master;
      return found;
    }
    if (static_cast<std::int16_t>(id) < 10)
    {
      if (environment.FUN_0023eba0_find_control_block)
      {
        found.member = environment.FUN_0023eba0_find_control_block(id, includeDead);
        if (found.member >= 0)
        {
          found.kind = BlockRef::Kind::Control;
        }
      }
      return found;
    }
    found.record = FUN_0023eba0_find_record(id, includeDead);
    if (found.record != 0)
    {
      found.kind = BlockRef::Kind::Record;
    }
    return found;
  }

  BattleEncounter::BlockRef BattleEncounter::selfRef(const VmBlock &block)
  {
    BlockRef self;
    if (block.member >= 0)
    {
      self.kind = BlockRef::Kind::Control;
      self.member = block.member;
    }
    else if (block.record != 0)
    {
      self.kind = BlockRef::Kind::Record;
      self.record = block.record;
    }
    else
    {
      self.kind = BlockRef::Kind::Master;
    }
    return self;
  }

  std::uint32_t BattleEncounter::blockField(const BlockRef &block, std::uint32_t offset, int width,
                                            const VmEnvironment &environment) const
  {
    switch (block.kind)
    {
    case BlockRef::Kind::Master:
      switch (offset)
      {
      case actor::kYield2e: return static_cast<std::uint16_t>(masterYield_);
      case actor::kScriptPc30: return masterPc_;
      case actor::kTriggers34: return masterTriggers_;
      case actor::kFlags38: return masterFlags_;
      default: return 0;
      }
    case BlockRef::Kind::Control:
      return environment.DAT_0031d7b0_read ? environment.DAT_0031d7b0_read(block.member, offset, width) : 0u;
    case BlockRef::Kind::Record:
      if (width == 1)
      {
        return read<std::uint8_t>(block.record + offset);
      }
      if (width == 2)
      {
        return read<std::uint16_t>(block.record + offset);
      }
      return read<std::uint32_t>(block.record + offset);
    case BlockRef::Kind::None:
    default:
      return 0;
    }
  }

  void BattleEncounter::setBlockField(const BlockRef &block, std::uint32_t offset, int width,
                                      std::uint32_t value, const VmEnvironment &environment)
  {
    switch (block.kind)
    {
    case BlockRef::Kind::Master:
      switch (offset)
      {
      case actor::kYield2e: masterYield_ = static_cast<std::int16_t>(value); break;
      case actor::kScriptPc30: masterPc_ = value; break;
      case actor::kTriggers34: masterTriggers_ = value; break;
      case actor::kFlags38: masterFlags_ = value; break;
      default: break;
      }
      break;
    case BlockRef::Kind::Control:
      if (environment.DAT_0031d7b0_write)
      {
        environment.DAT_0031d7b0_write(block.member, offset, width, value);
      }
      break;
    case BlockRef::Kind::Record:
      if (width == 1)
      {
        write<std::uint8_t>(block.record + offset, static_cast<std::uint8_t>(value));
      }
      else if (width == 2)
      {
        write<std::uint16_t>(block.record + offset, static_cast<std::uint16_t>(value));
      }
      else
      {
        write<std::uint32_t>(block.record + offset, value);
      }
      break;
    case BlockRef::Kind::None:
    default:
      break;
    }
  }

  std::int32_t BattleEncounter::blockEntity(const BlockRef &block, const VmEnvironment &environment) const
  {
    switch (block.kind)
    {
    case BlockRef::Kind::Control:
      return environment.DAT_0031d7b8_memberEntity ? environment.DAT_0031d7b8_memberEntity(block.member) : -1;
    case BlockRef::Kind::Record:
      return entitySlot(block.record);
    case BlockRef::Kind::Master:
    case BlockRef::Kind::None:
    default:
      return -1;
    }
  }

  BattleEncounter::VmStepResult BattleEncounter::FUN_0023fd30_step_party_scripts(
      const VmEnvironment &environment)
  {
    VmStepResult result;
    if (!available() || !environment.DAT_0031d7b0_read || !environment.DAT_0031d7b0_write)
    {
      return result;
    }
    const orphen::ported::entity::EntityPool *pool = environment.pool;
    for (std::int32_t member = 0; member < environment.sGpffffaf4c_memberCount; ++member)
    {
      BlockRef self;
      self.kind = BlockRef::Kind::Control;
      self.member = member;

      // :168-177. An entity, a script, and either hit points left or an
      // animation other than 0x21 -- a downed member keeps running its script
      // until its collapse animation is the one playing.
      const std::int32_t slot = blockEntity(self, environment);
      const std::uint32_t pc = blockField(self, actor::kScriptPc30, 4, environment);
      if (slot < 0 || pool == nullptr || static_cast<std::size_t>(slot) >= orphen::ported::entity::kEntitySlotCount ||
          pc == 0)
      {
        continue;
      }
      const auto &entity = pool->slot(static_cast<std::size_t>(slot));
      if (static_cast<std::int16_t>(entity.staggerTimer12a) < 1 && entity.animationA0 == 0x21)
      {
        continue;
      }

      VmBlock block;
      block.member = member;
      block.pc = pc;
      block.yield = static_cast<std::int16_t>(blockField(self, actor::kYield2e, 2, environment));
      block.triggers = blockField(self, actor::kTriggers34, 4, environment);
      const bool stepped = stepVmBlock(block, environment, result);
      if (!stepped && !actorHalted_)
      {
        actorHalted_ = true;
        actorHaltOpcode_ = result.haltOpcode;
        actorHaltOffset_ = result.haltOffset;
      }
      setBlockField(self, actor::kScriptPc30, 4, block.pc, environment);
      setBlockField(self, actor::kYield2e, 2, static_cast<std::uint16_t>(block.yield), environment);
      setBlockField(self, actor::kTriggers34, 4, block.triggers, environment);

      // :187-189.
      if (stepped && block.triggers != 0)
      {
        FUN_00240870_walk_triggers(self, environment);
      }
    }
    return result;
  }

  void BattleEncounter::FUN_00240870_walk_triggers(const BlockRef &self, const VmEnvironment &environment)
  {
    // param_1's +0x30 and +0x34, read and written in place so a wave that
    // refills this same record lands the way the original's stores do.
    const auto blockTriggers = [&]() -> std::uint32_t {
      return blockField(self, actor::kTriggers34, 4, environment);
    };
    const auto setBlockPc = [&](std::uint32_t pc) {
      setBlockField(self, actor::kScriptPc30, 4, pc, environment);
    };

    const auto find = [&](std::int16_t id, bool includeDead) -> BlockRef {
      return FUN_0023eba0_lookup(static_cast<std::uint16_t>(id), includeDead, environment);
    };
    const auto entityOf = [&](const BlockRef &found) -> std::int32_t { return blockEntity(found, environment); };
    const auto *pool = environment.pool;
    const auto entity = [&](std::int32_t slot) -> const orphen::ported::entity::OriginalEntity * {
      if (pool == nullptr || slot < 0 || static_cast<std::size_t>(slot) >= orphen::ported::entity::kEntitySlotCount)
      {
        return nullptr;
      }
      return &pool->slot(static_cast<std::size_t>(slot));
    };
    const auto hitPoints = [&](std::int32_t slot) -> std::int16_t {
      const auto *found = entity(slot);
      return found != nullptr ? static_cast<std::int16_t>(found->staggerTimer12a) : std::int16_t{0};
    };

    const std::uint32_t table = blockTriggers();
    if (table == 0)
    {
      return;
    }
    const std::int16_t count = read<std::int16_t>(table + 2);
    std::int16_t index = 0;
    for (; index < count; ++index)
    {
      const std::uint32_t entry = table + 4u + static_cast<std::uint32_t>(index) * 16u;
      const std::int16_t kind = read<std::int16_t>(entry + 0x00);
      const std::int16_t id = read<std::int16_t>(entry + 0x04);
      const std::int16_t value = read<std::int16_t>(entry + 0x06);
      const std::uint32_t jumpTo = table + static_cast<std::uint32_t>(read<std::int16_t>(entry + 0x0A));

      if (kind == 0)
      {
        // :35-45. Zero names the block itself, and the master has no entity.
        const std::int32_t slot = entityOf(id != 0 ? find(id, false) : self);
        const auto *watched = entity(slot);
        if (watched != nullptr && watched->pendingDamageBe != 0)
        {
          setBlockPc(jumpTo);
          break;
        }
      }
      else if (kind == 1)
      {
        // :46-55. A whole work word against a sign-extended halfword, and the
        // jump lands on id +0x04's block when there is one.
        const auto word = static_cast<std::uint16_t>(value);
        if (environment.scriptVars != nullptr && word < environment.scriptVarCount &&
            static_cast<std::int32_t>(environment.scriptVars[word]) ==
                static_cast<std::int32_t>(read<std::int16_t>(entry + 0x08)))
        {
          if (id == 0)
          {
            setBlockPc(jumpTo);
          }
          else
          {
            setBlockField(find(id, false), actor::kScriptPc30, 4, jumpTo, environment);
          }
          break;
        }
      }
      else if (kind == 2)
      {
        // :56-68. Gone counts as beaten.
        const BlockRef found = find(id, false);
        if (!found.valid() || hitPoints(entityOf(found)) <= value)
        {
          setBlockPc(jumpTo);
          break;
        }
      }
      else if (kind == 3)
      {
        const BlockRef found = find(id, false);
        if (found.valid() && value <= hitPoints(entityOf(found)))
        {
          setBlockPc(jumpTo);
          break;
        }
      }
      else if (kind == 4 || kind == 5)
      {
        // :69-129, the reinforcement wave. Only a record can take one: the
        // fields it fills (+0x0E/+0x0F, +0x2E, +0x30, +0x38, +0x14..+0x18) are
        // an actor record's, and no wave in a shipped table names a party id.
        const BlockRef found = find(id, true);
        if (!found.valid())
        {
          continue;
        }
        if (found.kind != BlockRef::Kind::Record)
        {
          std::cout << "[battle] trigger kind " << kind << " names party id " << id
                    << "; a wave into a control block is not modelled\n";
          continue;
        }
        const std::uint32_t at = found.record;
        const std::int32_t occupant = entitySlot(at);
        if (entity(occupant) != nullptr && hitPoints(occupant) > 0)
        {
          continue;
        }
        const std::int16_t remaining = read<std::int16_t>(entry + 0x02);
        bool due = false;
        if (remaining == environment.DAT_00354ebe_playerSlot)
        {
          due = true;
        }
        else if (kind == 4 && remaining == 0)
        {
          due = false;
        }
        else if (kind == 5)
        {
          // FUN_00248F18(+0x02): a tag search, -1 below one and -2 for none.
          due = remaining >= 1 && remaining <= 0x7F && pool != nullptr &&
                FUN_00248f18_find_by_tag(*pool, static_cast<std::uint8_t>(remaining)) >= 0;
        }
        else
        {
          due = pool != nullptr && FUN_0023f080_living_enemy_count(*pool) != 0;
        }
        if (!due)
        {
          continue;
        }

        // :89-97. The first visit marks the record mid-spawn and arms the
        // delay; later visits count it down by the frame's ticks.
        if (read<std::uint8_t>(at + actor::kPendingAction0e) != 0x11)
        {
          write<std::uint8_t>(at + actor::kPendingAction0e, 0x11);
          write<std::uint16_t>(at + actor::kYield2e, read<std::uint16_t>(entry + 0x0C));
          continue;
        }
        const std::int16_t delay = read<std::int16_t>(at + actor::kYield2e);
        if (delay > 0)
        {
          write<std::uint16_t>(at + actor::kYield2e,
                               static_cast<std::uint16_t>(static_cast<std::uint16_t>(delay) -
                                                          static_cast<std::uint16_t>(environment.frameTicks)));
          continue;
        }

        // :98-127. Spawn.
        write<std::int16_t>(at + actor::kYield2e, 0);
        setBlockPc(jumpTo);
        std::int32_t slot = -1;
        auto *spawned = environment.FUN_002d6c68_spawn ? environment.FUN_002d6c68_spawn(value, slot) : nullptr;
        if (spawned != nullptr)
        {
          if (kind == 4)
          {
            write<std::int16_t>(entry + 0x02, static_cast<std::int16_t>(remaining - 1));
          }
          constexpr float kfGpffff87a0_nudge = 0.0010000000474974513f; // 0x3A83126F
          write<std::uint8_t>(at + actor::kCurrentAction0f, 0x11);
          write<std::uint8_t>(at + actor::kPendingAction0e, 0x11);
          spawned->staggerTimer12a = 0x78;
          write<std::uint32_t>(at + actor::kScriptPc30,
                               table + static_cast<std::uint32_t>(read<std::int16_t>(entry + 0x08)));
          write<std::uint32_t>(at + actor::kFlags38, 0x21);
          setEntitySlot(at, slot);
          const float x = static_cast<float>(read<std::int16_t>(at + actor::kSpawnX14)) / 10.0f;
          spawned->positionZ24 = static_cast<float>(read<std::int16_t>(at + actor::kSpawnY16)) / 10.0f;
          const float height = static_cast<float>(read<std::int16_t>(at + actor::kSpawnZ18)) / 10.0f;
          spawned->groundHeight4c = height;
          spawned->positionY28 = height;
          spawned->previousGroundHeight50 = height;
          spawned->desiredDeltaX30 = kfGpffff87a0_nudge;
          spawned->byte95 = read<std::uint8_t>(entry + 0x04);
          spawned->halfword08 = static_cast<std::uint16_t>(spawned->halfword08 | 1u);
          spawned->halfword04 = static_cast<std::uint16_t>(spawned->halfword04 | 0x11u);
          spawned->positionX20 = x - kfGpffff87a0_nudge;
        }
        break;
      }
    }

    // :132-134. Leaving early -- a trigger fired -- spends the table.
    if (index != count)
    {
      setBlockField(self, actor::kTriggers34, 4, 0, environment);
    }
  }

  // FUN_0023fd30:57-130. One pass over the actor table doing two independent
  // things per record.
  BattleEncounter::VmStepResult BattleEncounter::FUN_0023fd30_step_actor_scripts(
      const VmEnvironment &environment)
  {
    VmStepResult result;
    if (!available())
    {
      return result;
    }
    const orphen::ported::entity::EntityPool *pool = environment.pool;

    for (std::int32_t index = 0; index < actorCount_; ++index)
    {
      const std::uint32_t at = record(static_cast<std::size_t>(index));

      // :62-64. All three have to hold: an entity, a script, and the bit
      // opcode 18 raised when it installed one.
      if (entitySlot(at) >= 0 && read<std::uint32_t>(at + actor::kScriptPc30) != 0 &&
          (read<std::uint32_t>(at + actor::kFlags38) & 0x20u) != 0)
      {
        VmBlock block;
        block.record = at;
        block.pc = read<std::uint32_t>(at + actor::kScriptPc30);
        block.yield = read<std::int16_t>(at + actor::kYield2e);
        block.triggers = read<std::uint32_t>(at + actor::kTriggers34);

        const bool stepped = stepVmBlock(block, environment, result);
        if (!stepped)
        {
          // The script is left parked on the opcode rather than dropped, so a
          // later frame reports the same halt and nothing is silently skipped.
          if (!actorHalted_)
          {
            actorHalted_ = true;
            actorHaltOpcode_ = result.haltOpcode;
            actorHaltOffset_ = result.haltOffset;
          }
        }

        write<std::uint32_t>(at + actor::kScriptPc30, block.pc);
        write<std::int16_t>(at + actor::kYield2e, block.yield);
        write<std::uint32_t>(at + actor::kTriggers34, block.triggers);

        // FUN_0023fd30:84-86, once the record's own script has yielded.
        if (stepped && block.triggers != 0)
        {
          BlockRef self;
          self.kind = BlockRef::Kind::Record;
          self.record = at;
          FUN_00240870_walk_triggers(self, environment);
        }
      }

      // :92-130, the target validation, which runs whether or not the record
      // has a script. `+0x1F` is the tail of the three-byte preference ring at
      // +0x1D; a positive value names a party member, one-based.
      const std::int16_t target = read<std::int16_t>(at + actor::kTarget2c);
      if (target >= 1)
      {
        const std::int8_t preferred = read<std::int8_t>(at + actor::kRing1d + 2);
        if (preferred < 1)
        {
          // No preference: drop the target once the thing it names is down.
          // Ghidra spells this `(&DAT_0058bfda)[target * 0xEC]`, which is the
          // halfword at pool[target] + 0x12A -- the hit points.
          if (pool == nullptr ||
              static_cast<std::size_t>(target) >= orphen::ported::entity::kEntitySlotCount ||
              static_cast<std::int16_t>(
                  pool->slot(static_cast<std::size_t>(target)).staggerTimer12a) < 1)
          {
            write<std::int16_t>(at + actor::kTarget2c, -1);
          }
        }
        else
        {
          const std::int32_t slot = environment.DAT_0031d7b8_memberEntity
                                        ? environment.DAT_0031d7b8_memberEntity(preferred - 1)
                                        : -1;
          if (!memberIsTargetable(environment, slot))
          {
            write<std::int16_t>(at + actor::kTarget2c, -1);
          }
        }
      }

      if (read<std::int16_t>(at + actor::kTarget2c) < 0)
      {
        // :106-130. Rotate the ring one place -- +0x1D takes +0x1E, +0x1E takes
        // +0x1F, and +0x1F takes the *negated* byte that fell off the front, so
        // a member that has just been tried goes to the back marked used -- and
        // take the first rotation whose member is targetable. Three tries; if
        // none of them lands, pick a member at random.
        int tries = 0;
        bool found = false;
        for (; tries < 3 && !found; ++tries)
        {
          const std::int8_t front = read<std::int8_t>(at + actor::kRing1d);
          write<std::int8_t>(at + actor::kRing1d, read<std::int8_t>(at + actor::kRing1d + 1));
          write<std::int8_t>(at + actor::kRing1d + 1, read<std::int8_t>(at + actor::kRing1d + 2));
          write<std::int8_t>(at + actor::kRing1d + 2, static_cast<std::int8_t>(-front));

          if (front > 0 && front <= environment.sGpffffaf4c_memberCount + 1)
          {
            const std::int32_t slot = environment.DAT_0031d7b8_memberEntity
                                          ? environment.DAT_0031d7b8_memberEntity(front - 1)
                                          : -1;
            if (memberIsTargetable(environment, slot))
            {
              write<std::int16_t>(at + actor::kTarget2c, static_cast<std::int16_t>(slot));
              found = true;
            }
          }
        }

        if (!found && environment.sGpffffaf4c_memberCount > 0)
        {
          const std::uint32_t roll =
              environment.FUN_00216868_random ? environment.FUN_00216868_random() : 0u;
          const std::int32_t member =
              static_cast<std::int32_t>((roll & 0xFFFFu) %
                                        static_cast<std::uint32_t>(
                                            environment.sGpffffaf4c_memberCount));
          const std::int32_t slot = environment.DAT_0031d7b8_memberEntity
                                        ? environment.DAT_0031d7b8_memberEntity(member)
                                        : -1;
          write<std::int16_t>(at + actor::kTarget2c,
                              memberIsTargetable(environment, slot)
                                  ? static_cast<std::int16_t>(slot)
                                  : static_cast<std::int16_t>(-1));
        }
      }
    }
    return result;
  }

  // The test the retarget block applies to a control block's entity, in the
  // original's order: it must exist, it must have hit points (Ghidra reads
  // `psVar3[0x95]` off a *short* pointer, so that is +0x12A, not +0x95), and
  // its type id at +0x00 must not be negative.
  bool BattleEncounter::memberIsTargetable(const VmEnvironment &environment,
                                           std::int32_t slot) const
  {
    if (slot < 0 || environment.pool == nullptr ||
        static_cast<std::size_t>(slot) >= orphen::ported::entity::kEntitySlotCount)
    {
      return false;
    }
    const auto &entity = environment.pool->slot(static_cast<std::size_t>(slot));
    return static_cast<std::int16_t>(entity.staggerTimer12a) > 0 && entity.typeId00 >= 0;
  }


  // FUN_00248f18: the pool slot whose +0x95 carries this id, or -1.
  std::uint32_t BattleEncounter::FUN_0023eba0_find_record(std::uint16_t id,
                                                          bool includeDead) const
  {
    if (actorArray_ == 0)
    {
      return 0;
    }
    const std::int32_t count = DAT_00354eba_actorCount();
    for (std::int32_t index = 0; index < count; ++index)
    {
      const std::uint32_t record =
          actorArray_ + static_cast<std::uint32_t>(index) * kActorRecordStride;
      // An unbound record is skipped unless the caller asked for it. The
      // original still reads its id byte in that case and only the *loop*
      // differs, which is why a dead record can never match by accident.
      if (read<std::int32_t>(record + actor::kEntity08) == 0 && !includeDead)
      {
        continue;
      }
      if (read<std::uint8_t>(record + actor::kId00) == static_cast<std::uint8_t>(id))
      {
        return record;
      }
    }
    return 0;
  }

  std::int32_t BattleEncounter::FUN_00242c40_request_camera(std::int16_t mode,
                                                            std::int16_t delay,
                                                            const VmEnvironment &environment,
                                                            VmStepResult &result) const
  {
    (void)delay;
    if (mode < 1)
    {
      return -2;
    }
    if (environment.scriptVarCount > 25 &&
        static_cast<std::int32_t>(environment.scriptVars[25]) < 1000)
    {
      environment.scriptVars[25] = static_cast<std::uint32_t>(mode);
      result.cameraMode = mode;
      return 1;
    }
    return -1;
  }

  std::int32_t BattleEncounter::FUN_00248f18_find_by_tag(
      const orphen::ported::entity::EntityPool &pool, std::uint8_t id)
  {
    for (std::size_t slot = 0; slot < pool.slotCount(); ++slot)
    {
      if (pool.status(slot) == orphen::ported::entity::SlotStatus::Free)
      {
        continue;
      }
      if (pool.slot(slot).byte95 == id)
      {
        return static_cast<std::int32_t>(slot);
      }
    }
    return -1;
  }

  // FUN_00240D78:76-311, the party half of the order: what a companion's AI
  // script (PTR_DAT_0031D1A8) asks for. All three address the member through
  // its entity's +0x95, `n`, so the member index is `n - 1` and the tables
  // FUN_00240D78 reads are indexed by one or the other exactly as written:
  //
  //   DAT_0031DA6C + m*4    member flags; 0x400 or 0x40 holds the order
  //   DAT_0031DA2E + m*3+i  loadout kind of slot i: 0 a weapon swing, >0, -1
  //                         and < -1 the three spell families
  //   DAT_0031DAD9..DC + m*0xC  one weight per kind, signed bytes
  //   DAT_0031DA65 + n      the slot that was picked
  //   DAT_0031D7BE/BF + m*0x3C  control +0x0E / +0x0F, pending and current
  //   DAT_0031D3A0 + n*0x64 party record +0x3C, the charge timer
  bool BattleEncounter::FUN_00240d78_party_order(std::int8_t sub,
                                                 std::uint32_t pc,
                                                 const orphen::ported::entity::OriginalEntity &entity,
                                                 const VmEnvironment &environment,
                                                 VmStepResult &result)
  {
    const auto tables = [&](std::uint32_t address, int width) -> std::uint32_t {
      return environment.DAT_0031d300_read ? environment.DAT_0031d300_read(address, width) : 0u;
    };
    const auto setTables = [&](std::uint32_t address, int width, std::uint32_t value) {
      if (environment.DAT_0031d300_write)
      {
        environment.DAT_0031d300_write(address, width, value);
      }
    };
    const std::int32_t n = static_cast<std::int8_t>(entity.byte95);
    const std::int32_t m = n - 1;
    const auto u = [](std::int32_t v) { return static_cast<std::uint32_t>(v); };
    const auto current = [&]() -> std::uint8_t {
      return static_cast<std::uint8_t>(tables(u(0x0031D7BF + m * 0x3C), 1));
    };
    const auto order = [&](std::uint8_t action) -> std::int32_t {
      const std::int32_t accepted = FUN_00244248_request_action(environment, n, action, false);
      if (accepted < 0)
      {
        ++result.actionsRefused;
      }
      else
      {
        ++result.actionsRequested;
      }
      return accepted;
    };
    // FUN_002493B8: control +0x2C, the target, with values below -3 negated.
    const auto target = [&]() -> std::int32_t {
      std::int16_t value = static_cast<std::int16_t>(tables(u(0x0031D7A0 + n * 0x3C), 2));
      if (value < -3)
      {
        value = static_cast<std::int16_t>(-value);
      }
      return value;
    };
    const std::uint32_t charge = u(0x0031D3A0 + n * 0x64);
    const auto random16 = [&]() -> std::uint32_t {
      return environment.FUN_00216868_random ? (environment.FUN_00216868_random() & 0xFFFFu) : 0u;
    };

    if (sub == 0x40)
    {
      // :76-78. Either flag holds the script on this order, PC unmoved.
      const std::uint32_t flags = tables(u(0x0031DA6C + m * 4), 4);
      if ((flags & 0x400u) != 0 || (flags & 0x40u) != 0)
      {
        return false;
      }
      // :82. Targets 0 and 1 skip the order. The test is unsigned
      // (`andi 0xFFFF; sltiu 2` at 0x00240EDC), so "no target", -1, reads
      // as 0xFFFF and rolls like any enemy would.
      if (static_cast<std::uint16_t>(target()) < 2)
      {
        return true;
      }
      // :83-89. The swing is two orders: 0x86 closes in, and once it is the
      // current action the same order comes round again as 0x85, the strike.
      if (current() == 0x86)
      {
        return order(0x85) >= 0;
      }

      // :90-115. Count the slots of each kind and take that kind's weight.
      // The weights are signed bytes widened to halfwords.
      std::uint16_t count[4] = {0, 0, 0, 0};
      std::uint16_t weight[4] = {0, 0, 0, 0};
      const auto kindOf = [&](std::int32_t slot) -> std::int8_t {
        return static_cast<std::int8_t>(tables(u(0x0031DA2E + m * 3 + slot), 1));
      };
      for (std::int32_t slot = 0; slot < 3; ++slot)
      {
        const std::int8_t kind = kindOf(slot);
        std::int32_t which = -1;
        if (kind == 0)
        {
          which = 0;
        }
        else if (kind > 0)
        {
          which = 1;
        }
        else if (kind < -1)
        {
          which = 2;
        }
        else
        {
          which = 3;
        }
        ++count[which];
        weight[which] = static_cast<std::uint16_t>(static_cast<std::int16_t>(
            static_cast<std::int8_t>(tables(u(0x0031DAD9 + m * 0x0C + which), 1))));
      }
      const std::uint32_t total =
          (static_cast<std::uint32_t>(weight[0]) + weight[3] + weight[2] + weight[1]) & 0xFFFFu;
      if (total == 0)
      {
        return true;
      }
      const std::uint32_t roll = random16() % total;

      // The n-th slot, in order, whose kind matches -- n rolled out of how many
      // there are.
      const auto pick = [&](std::int32_t which, auto matches) -> std::int32_t {
        std::uint32_t nth = count[which] != 0 ? random16() % count[which] : 0u;
        std::int32_t slot = 0;
        if (!matches(kindOf(0)))
        {
          goto search;
        }
        while (nth != 0)
        {
          --nth;
        search:
          do
          {
            ++slot;
            if (slot > 2)
            {
              return slot;
            }
          } while (!matches(kindOf(slot)));
        }
        return slot;
      };

      if (weight[0] != 0 && roll < weight[0])
      {
        // :269-280. A swing: wind the attack entity up and close in. The PC
        // stays, so the next frame comes back here to turn 0x86 into 0x85.
        const std::int32_t slot = pick(0, [](std::int8_t kind) { return kind == 0; });
        if (environment.DAT_0031da9c_windUpAttack && environment.DAT_0031da9c_windUpAttack(m))
        {
          setTables(u(0x0031DA65 + n), 1, static_cast<std::uint32_t>(slot));
          order(0x86);
          return false;
        }
        return true;
      }
      std::uint8_t action = 0;
      std::int32_t slot = 0;
      if (weight[1] != 0 && roll < static_cast<std::uint32_t>(weight[0]) + weight[1])
      {
        slot = pick(1, [](std::int8_t kind) { return kind > 0; });
        action = 0x8A;
      }
      else if (weight[2] != 0 &&
               roll < static_cast<std::uint32_t>(weight[0]) + weight[1] + weight[2])
      {
        slot = pick(2, [](std::int8_t kind) { return kind < -1; });
        action = 0x8C;
      }
      else if (weight[3] != 0 &&
               roll < static_cast<std::uint32_t>(weight[0]) + weight[3] + weight[2] + weight[1])
      {
        slot = pick(3, [](std::int8_t kind) { return kind == -1; });
        action = 0x8E;
      }
      else
      {
        return true;
      }
      setTables(u(0x0031DA65 + n), 1, static_cast<std::uint32_t>(slot));
      return order(action) >= 0;
    }

    if (sub == 0x10)
    {
      // :289-307. Order the named slot by which of the four button masks its
      // bit is in; the last match wins, and none at all orders 6.
      const std::uint8_t slot = read<std::uint8_t>(pc + 2);
      setTables(u(0x0031DA65 + n), 1, slot);
      const std::uint32_t mask = read<std::uint32_t>(0x0031D168u + static_cast<std::uint32_t>(
                                                                       static_cast<std::int8_t>(slot)) *
                                                                       4u);
      const std::uint32_t masks = u(0x0031DC1C + m * 0x28);
      std::uint8_t action = 6;
      if ((tables(masks, 4) & mask) != 0)
      {
        action = 0x85;
      }
      if ((tables(masks + 8, 4) & mask) != 0)
      {
        action = 0x8A;
      }
      if ((tables(masks + 0x10, 4) & mask) != 0)
      {
        action = 0x8C;
      }
      if ((tables(masks + 0x18, 4) & mask) != 0)
      {
        action = 0x8E;
      }
      return order(action) >= 0;
    }

    // sub == 0x20, :309-329. The release, written straight into the pending
    // byte. A spell family 2 charge past level 4 is cut back to 4 first.
    const std::uint32_t pending = u(0x0031D7BE + m * 0x3C);
    const std::uint8_t now = current();
    if (now == 0x8A)
    {
      setTables(pending, 1, 0x8B);
    }
    else if (now == 0x8C)
    {
      setTables(pending, 1, 0x8D);
      // FUN_00249270(entity, 0x780): the charge in 0x780-tick levels, capped
      // at 0x2580 first.
      std::int16_t level = static_cast<std::int16_t>(tables(charge, 2));
      if (level > 0x2580)
      {
        level = 0x2580;
      }
      if (level / 0x780 > 4)
      {
        setTables(charge, 2, static_cast<std::uint32_t>(4 * 0x780)); // FUN_002492D0
      }
    }
    else if (now == 0x8E)
    {
      setTables(pending, 1, 0x8F);
    }
    else if (now != 0x86 && now != 0x85 && now != 0x84 && now != 0x87)
    {
      setTables(charge, 2, 0); // FUN_00249108
      if (current() != 0x83)
      {
        setTables(pending, 1, 6);
      }
    }
    return true;
  }

  // FUN_00247B68 on party control block `member`: keep +0x2C on the enemy the
  // ring cursor names if it is still a fair target, else walk the ring once
  // round from the cursor for the next one that is. Returns the pool slot
  // aimed at, or -1 when the ring holds nobody.
  std::int32_t BattleEncounter::FUN_00247b68_ring_target(std::int32_t member,
                                                         const VmEnvironment &environment)
  {
    if (!environment.DAT_0031d300_read || !environment.DAT_0031d300_write || environment.pool == nullptr)
    {
      return -1;
    }
    const auto u = [](std::int32_t v) { return static_cast<std::uint32_t>(v); };
    const std::uint32_t block = u(0x0031D7B0 + member * 0x3C);
    const auto byteAt = [&](std::uint32_t offset) {
      return static_cast<std::int8_t>(environment.DAT_0031d300_read(block + offset, 1));
    };
    const auto aim = [&](std::int32_t slot) {
      // +0x2C directly, then FUN_00249388 on the block's own entity -- the
      // same halfword a second time.
      environment.DAT_0031d300_write(block + 0x2C, 2, static_cast<std::uint32_t>(slot));
    };
    // A record that can be fought: an entity, alive, not mid-spawn (0x11 in
    // either action byte).
    const auto fightable = [&](const BlockRef &ref, std::int32_t &slot, bool flag40Blocks) -> bool {
      slot = blockEntity(ref, environment);
      if (slot < 0 || static_cast<std::size_t>(slot) >= orphen::ported::entity::kEntitySlotCount)
      {
        return false;
      }
      const auto &entity = environment.pool->slot(static_cast<std::size_t>(slot));
      return static_cast<std::int16_t>(entity.staggerTimer12a) > 0 && entity.typeId00 != 0 &&
             (!flag40Blocks || (blockField(ref, actor::kFlags38, 4, environment) & 0x40u) == 0) &&
             blockField(ref, actor::kPendingAction0e, 1, environment) != 0x11 &&
             blockField(ref, actor::kCurrentAction0f, 1, environment) != 0x11;
    };

    if (byteAt(0x1D) == 0)
    {
      return -1;
    }
    std::int32_t target = static_cast<std::int16_t>(environment.DAT_0031d300_read(block + 0x2C, 2));
    if (target < 0)
    {
      target = static_cast<std::int16_t>(-target);
    }
    std::int8_t cursor = byteAt(0x1C);
    if (target == 0)
    {
      // `lb a0, 0x1D(s1)` is still in a0: the slot carrying the ring's first id.
      target = FUN_00248f18_find_by_tag(*environment.pool, static_cast<std::uint8_t>(byteAt(0x1D)));
    }

    const BlockRef held = FUN_0023eba0_lookup(static_cast<std::uint8_t>(byteAt(0x1D + cursor)), true,
                                              environment);
    if (held.valid())
    {
      std::int32_t slot = -1;
      if (fightable(held, slot, false) && slot == target &&
          (environment.DAT_0031d300_read(block + 0x38, 4) & 0x200u) == 0)
      {
        aim(target);
        return target;
      }
    }

    for (int tries = 0; tries < 7; ++tries)
    {
      std::int32_t next = cursor + 1;
      if (next > 6)
      {
        next = 0;
      }
      cursor = static_cast<std::int8_t>(next);
      const std::int8_t id = byteAt(0x1D + u(cursor));
      if (id == 0)
      {
        continue;
      }
      const BlockRef ref = FUN_0023eba0_lookup(static_cast<std::uint8_t>(id), true, environment);
      std::int32_t slot = -1;
      if (ref.valid() && fightable(ref, slot, true))
      {
        environment.DAT_0031d300_write(block + 0x1C, 1, static_cast<std::uint8_t>(cursor));
        aim(slot & 0xFF);
        return slot & 0xFF;
      }
    }
    return -1;
  }

  // FUN_002478A8(id, 0, mode, from): an actor record to aim at, starting from
  // the one carrying `id`. Mode 0 takes the first live one in table order from
  // there (the starting record itself first); 1 the lowest hit points, 2 the
  // highest, 3 the nearest to `from`, 4 the farthest. Returns the record index
  // or -1.
  std::int32_t BattleEncounter::FUN_002478a8_pick_record(std::uint8_t id,
                                                        std::int8_t mode,
                                                        const orphen::ported::entity::OriginalEntity &from,
                                                        const VmEnvironment &environment) const
  {
    const std::int32_t count = DAT_00354eba_actorCount();
    const auto entityOf = [&](std::int32_t index) -> const orphen::ported::entity::OriginalEntity * {
      if (index < 0 || index >= count || environment.pool == nullptr)
      {
        return nullptr;
      }
      const std::int32_t slot = entitySlot(record(static_cast<std::size_t>(index)));
      if (slot < 0 || static_cast<std::size_t>(slot) >= orphen::ported::entity::kEntitySlotCount)
      {
        return nullptr;
      }
      return &environment.pool->slot(static_cast<std::size_t>(slot));
    };
    const auto eligible = [&](std::int32_t index) {
      const std::uint32_t at = record(static_cast<std::size_t>(index));
      return (read<std::uint32_t>(at + actor::kFlags38) & 0x40u) == 0 &&
             read<std::uint8_t>(at + actor::kPendingAction0e) != 0x11 &&
             read<std::uint8_t>(at + actor::kCurrentAction0f) != 0x11;
    };

    std::int32_t start = FUN_00247d80_index_of(id);
    std::int32_t step = 0;
    std::int32_t cursor = 0;
    if (start < 0)
    {
      start = count;
      step = 1;
      cursor = start + step;
    }
    else
    {
      step = 1;
      const auto *entity = entityOf(start);
      if (entity != nullptr && static_cast<std::int16_t>(entity->staggerTimer12a) > 0 && eligible(start))
      {
        return start;
      }
      cursor = start + 1;
    }

    std::int32_t best = -1;
    std::int16_t highest = -1;
    std::int16_t lowest = 500;
    float farthest = -1.0f;
    float nearest = 100.0f;
    std::int32_t index = best;
    for (std::int32_t visited = 0; visited < count; ++visited)
    {
      index = cursor;
      if (index >= count)
      {
        index = 0;
      }
      else if (index < 0)
      {
        index = count - 1;
      }
      const auto *entity = entityOf(index);
      if (entity != nullptr && entity->typeId00 != 0 && eligible(index))
      {
        const auto hitPoints = static_cast<std::int16_t>(entity->staggerTimer12a);
        if (mode == 0)
        {
          if (hitPoints > 0)
          {
            return index;
          }
        }
        else if (mode == 2)
        {
          if (highest < hitPoints)
          {
            best = index;
            highest = hitPoints;
          }
        }
        else if (mode == 1)
        {
          if (hitPoints < lowest)
          {
            best = index;
            lowest = hitPoints;
          }
        }
        else if (mode == 4 || mode == 3)
        {
          const float distance = std::hypot(entity->positionX20 - from.positionX20,
                                            entity->positionZ24 - from.positionZ24);
          if (mode == 4 && farthest < distance)
          {
            best = index;
            farthest = distance;
          }
          if (mode == 3 && distance < nearest)
          {
            best = index;
            nearest = distance;
          }
        }
      }
      cursor = index + step;
      index = best;
    }
    return index < 0 ? -1 : index;
  }

  void BattleEncounter::FUN_0023fd30_retarget_party(const VmEnvironment &environment)
  {
    if (!environment.DAT_0031d300_read || !environment.DAT_0031d300_write || environment.pool == nullptr)
    {
      return;
    }
    const auto u = [](std::int32_t v) { return static_cast<std::uint32_t>(v); };
    for (std::int32_t member = 0; member < environment.sGpffffaf4c_memberCount; ++member)
    {
      const std::uint32_t block = u(0x0031D7B0 + member * 0x3C);
      const std::int32_t self = environment.DAT_0031d7b8_memberEntity
                                    ? environment.DAT_0031d7b8_memberEntity(member)
                                    : -1;
      if (self < 0 || static_cast<std::size_t>(self) >= orphen::ported::entity::kEntitySlotCount)
      {
        continue;
      }
      // FUN_002493B8, read before the gate.
      std::int16_t target = static_cast<std::int16_t>(environment.DAT_0031d300_read(block + 0x2C, 2));
      if (target < -3)
      {
        target = static_cast<std::int16_t>(-target);
      }
      const bool autoLead = (environment.DAT_0031d300_read(0x0031D7E8, 4) & 0x100u) != 0;
      if ((member == 0 && !autoLead) || environment.DAT_0031d300_read(block + 0x0F, 1) != 6)
      {
        continue;
      }
      if (!environment.iGpffffaf50_markerMode)
      {
        if (FUN_00247b68_ring_target(member, environment) >= 0)
        {
          continue;
        }
        // (&DAT_0058BF45)[target * 0x1D8]: the +0x95 of whatever is aimed at.
        const std::uint8_t aimedId =
            target >= 0 && static_cast<std::size_t>(target) < orphen::ported::entity::kEntitySlotCount
                ? environment.pool->slot(static_cast<std::size_t>(target)).byte95
                : 0;
        const auto mode = static_cast<std::int8_t>(
            environment.DAT_0031d300_read(u(0x0031DAD8 + member * 0x0C), 1));
        const std::int32_t picked = FUN_002478a8_pick_record(
            aimedId, mode, environment.pool->slot(static_cast<std::size_t>(self)), environment);
        if (picked < 0)
        {
          environment.DAT_0031d300_write(block + 0x2C, 2, 0xFFFFu);
          continue;
        }
        const std::uint32_t at = record(static_cast<std::size_t>(picked));
        if (read<std::uint8_t>(at + actor::kId00) != aimedId)
        {
          environment.DAT_0031d300_write(block + 0x2C, 2,
                                         static_cast<std::uint32_t>(entitySlot(at) & 0xFF));
        }
      }
      else if (environment.FUN_002481f0_cycle)
      {
        const std::int32_t cycled = environment.FUN_002481f0_cycle(target);
        if (cycled == -1)
        {
          environment.DAT_0031d300_write(block + 0x2C, 2, 0xFFFFu);
        }
        else if (cycled != target)
        {
          environment.DAT_0031d300_write(block + 0x2C, 2, static_cast<std::uint32_t>(cycled));
        }
      }
    }
  }

} // namespace orphen::ported::battle
