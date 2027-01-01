// Statement opcode handlers for the SCR VM. Split out of
// scene_command_interpreter.cpp only for file size; they are members of the same
// class because they all share the one stream pointer.
//
// Every handler is named for the original it came from. Opcodes with no
// implementation halt rather than fall through, because their operands would go
// unconsumed and everything after them would decode as nonsense.

#include "ported/script/scene_command_interpreter.h"
#include "ported/scene/save_prompt.h"

#include "ported/camera/original_camera_path.h"
#include "ported/entity/actor_frame_update.h"
#include "ported/entity/entity_collision.h"
#include "ported/entity/original_battle_logo.h"
#include "ported/entity/original_entity_sound.h"
#include "ported/entity/original_hit_test.h"
#include "ported/entity/original_smoke_cloud.h"
#include "ported/entity/player_bandana.h"
#include "ported/script/object_registers.h"

#include <cmath>
#include <iostream>

namespace orphen::ported::script
{
  namespace
  {
    // fGpffff8c2c and fGpffff8c30 in the retail executable: the placement
    // record's signed angle byte becomes angle * (pi/4) + (pi/2).
    // DAT_00352B98. The same 0.08 FUN_00229980 divides the row's +0x14 by on
    // its way to descriptor +0x02, and the unit FUN_0020F510 scales +0x133 by.
    constexpr float kDAT_00352b98_depthBiasUnit = 0.07999999821186066f;
    constexpr float kPlacementAngleStep = 0.785398006439209f;
    constexpr float kPlacementAngleBias = 1.570796012878418f;

    // Opcode 0x52 refuses to spawn this type, and opcode 0x51 skips lookup
    // entries carrying it. It reads as a "marker, not an actor" sentinel.
    constexpr std::uint32_t kNonSpawningTypeId = 0x55;

    // FUN_0025eb48's group-3 branch spawns this type unconditionally.
    constexpr std::int32_t kGroup3TypeId = 0x3A;

    // FUN_0025eb48's group-3 branch biases the record's param byte into the
    // event-flag space: entity +0x198 = param + 0x400.
    constexpr std::uint32_t kChestFlagBase = 0x400;

    // fGpffff8d78 / fGpffff8d7c, both 1/81920. With the nominal 32-tick frame
    // that makes 0xF0's walk 0.01875 world units a frame and 0xF1's run 0.05 --
    // the same order as the player's own 0.045 run scalar.
    constexpr float kNpcPaceScale = 1.220703143189894e-05f;

    // DAT_003525f0 / DAT_003525f4, +/- half a degree: FUN_0023a320 calls a turn
    // finished once the remaining angle is inside this.
    constexpr float kTurnDeadzone = 0.008726644329726696f;

    // FUN_00216690 now lives in object_registers.* because the register writes
    // need it too. Both placement paths apply it and the port previously did not
    // -- invisible to a cos/sin, but it matters to the opcodes that read +0x5C
    // back.
    using orphen::ported::script::FUN_00216690_wrapAngle;

    // ---------------------------------------------------------------------
    // PTR_FUN_0031e730, the table opcode 0xBE indexes.
    //
    // Fifteen native scene hooks compiled into SLUS_200.11 at 0x0031E730, one
    // 32-bit pointer each. s01_e012 reaches exactly one of them -- index 6,
    // argument 0, 243 times -- and that one is the storm.
    // ---------------------------------------------------------------------

    // FUN_002676d8. The storm: it rolls the sea and the camera together, on one
    // shared wave, which is the whole trick and is easy to get half right.
    //
    // Two sines of the tick accumulator DAT_003555B8. The slow one (t/800,
    // amplitude 0.1) goes to *two* places -- the sea's rotation channel 1 and
    // DAT_0035564C -- and the fast one (t/450, amplitude 0.02) goes to the sea's
    // channel 0 alone.
    //
    // DAT_0035564C is `uGpffffb6dc`: gp is 0x00359F70, so gp - 0x492C is
    // 0x00355644 = fGpffffb6d4, and 0x0035564C is 8 past it. That is the third
    // rotation FUN_0020bec8:49 feeds the view matrix -- the **camera roll** --
    // not a spare global. So the camera rolls by exactly the angle the sea
    // rolls by, the two cancel in screen space, and the sea reads as a level
    // surface heaving up and down while the ship swings around it. Port only
    // the sea half and the horizon visibly tilts, which is wrong.
    //
    // Confirmed against two PCSX2 save states taken at the swell's extremes:
    // both read group 17's rotation and DAT_0035564C as the *same* number
    // (0.099748 at the roll's peak, 0.011833 near its zero), and the group's
    // live vertices span z -2.02..1.79 -- so the geometry really is tilted in
    // the original too, and only the camera makes it look level.
    //
    // The group is hard-coded in the original as an offset off DAT_003556e0:
    // +0x7F0 and +0x7F4 are 17 * 0x74 + 0x3C / + 0x40, the first two rotation
    // channels of group 17, and +0x80E is 17 * 0x74 + 0x5A, its dirty byte. In
    // s01_e012 group 17 is 64 flat quads spanning x -18..18, y 21..63 at z = 0
    // -- the ocean -- hinged about (0, 21, -0.16), the near edge's centre.
    //
    // The dirty update is byte-for-byte opcode 0x7D's: `< 2 ? 2 : | 2` on a
    // signed char, so it re-arms a group FUN_00208450 has already settled.
    constexpr std::size_t kStormCollisionGroup = 17;
    constexpr float kTwoPi = 6.283184051513672f;  // DAT_00352d00 / DAT_00352d04

    void FUN_002676d8_roll_sea_and_camera(const ScriptEnvironment &environment)
    {
      const float tick = static_cast<float>(environment.DAT_003555b8_tickCounter);
      // fmodf before sinf, exactly as the original: the argument is reduced
      // against a 2*pi constant rather than left to grow without bound.
      const float slow = std::sin(std::fmod(tick / 800.0f, kTwoPi)) / 10.0f;
      const float fast = std::sin(std::fmod(tick / 450.0f, kTwoPi)) / 50.0f;

      // The original assigns DAT_0035564C first, then the two channels.
      if (environment.set_uGpffffb6dc_roll)
      {
        environment.set_uGpffffb6dc_roll(slow);
      }
      if (!environment.FUN_00260738_move_collision_group)
      {
        return;
      }
      // +0x3C is channel 0 and takes the fast, shallow wave; +0x40 is channel 1
      // and takes the slow, deep one. Both are assignments, not accumulations.
      environment.FUN_00260738_move_collision_group(kStormCollisionGroup, 0, fast, true);
      environment.FUN_00260738_move_collision_group(kStormCollisionGroup, 1, slow, true);
    }
  } // namespace

  void SceneCommandInterpreter::noteOpcode(std::uint16_t opcode, OpcodeSupport support)
  {
    trace_.recordOpcode(opcode, streamOffset_ ? streamOffset_ - 1 : 0, support);
  }

  std::uint32_t SceneCommandInterpreter::consumeOnly(std::uint16_t opcode,
                                                     int expressionCount,
                                                     std::size_t inlineBytes)
  {
    for (int index = 0; index < expressionCount; ++index)
    {
      FUN_0025c258_evaluate();
    }
    for (std::size_t index = 0; index < inlineBytes; ++index)
    {
      readU8();
    }
    (void)opcode;
    return 0;
  }

  std::uint32_t SceneCommandInterpreter::haltUnimplemented(std::uint16_t opcode)
  {
    halted_ = true;
    haltedOnUnimplemented_ = true;
    haltOpcode_ = opcode;
    // The opcode byte has already been consumed by the dispatch loop.
    haltOffset_ = streamOffset_ ? streamOffset_ - 1 : 0;
    return 0;
  }

  bool SceneCommandInterpreter::decodePathWaypoints(
      std::uint32_t blobOffset, std::vector<orphen::ported::psm2::Vec3> &waypoints)
  {
    if (static_cast<std::size_t>(blobOffset) + 4 > blob_.size())
    {
      return false;
    }
    std::uint32_t count = 0;
    std::memcpy(&count, blob_.data() + blobOffset, sizeof(count));
    // FUN_00266a78 refuses more than 16 points, and a bad offset reads as a
    // huge count, so this is a validity test as much as a clamp.
    if (count == 0 || count > orphen::ported::camera::kMaxSplinePoints)
    {
      return false;
    }

    // FUN_0025d618 saves DAT_00355cd0, aims it just past the count, evaluates,
    // and restores it. Same dance, with the interpreter's own cursor.
    const std::uint32_t savedOffset = streamOffset_;
    streamOffset_ = blobOffset + 4;

    waypoints.clear();
    waypoints.reserve(count);
    bool ok = true;
    for (std::uint32_t index = 0; index < count && ok; ++index)
    {
      float component[3] = {0.0f, 0.0f, 0.0f};
      for (float &value : component)
      {
        const std::uint32_t raw = FUN_0025c258_evaluate();
        if (halted_)
        {
          ok = false;
          break;
        }
        // The evaluator already applies the 0x0F literal's *100. FUN_0025d618
        // divides by 100 and FUN_002443f8 by 1000; doing it in one step keeps
        // the integer truncation out, which the original only has because it
        // stores through an int array in between.
        value = static_cast<float>(static_cast<std::int32_t>(raw)) / kScriptCoordinateScale;
      }
      if (ok)
      {
        waypoints.push_back({component[0], component[1], component[2]});
      }
    }

    streamOffset_ = savedOffset;
    return ok;
  }

  orphen::ported::entity::OriginalEntity *SceneCommandInterpreter::resolveEntity(std::uint32_t index)
  {
    if (environment_.entityPool == nullptr)
    {
      return nullptr;
    }
    if (index == orphen::ported::entity::kCurrentEntityIndex)
    {
      return currentEntity_ < orphen::ported::entity::kEntitySlotCount
                 ? &environment_.entityPool->slot(currentEntity_)
                 : nullptr;
    }
    if (index >= orphen::ported::entity::kEntitySlotCount)
    {
      return nullptr;
    }
    currentEntity_ = index;
    return &environment_.entityPool->slot(index);
  }

  // FUN_0025D6C0 with the **caller's saved current entity** as the 0x100
  // fallback, which is how every original that takes a selector spells it:
  //
  //     uVar1 = DAT_00355044;          // saved before anything is evaluated
  //     FUN_0025c258(&selector);
  //     FUN_0025c258(&operand);        // may itself select something else
  //     FUN_0025d6c0(selector, uVar1); // 0x100 means uVar1, not "whatever is
  //                                    // current now"
  //
  // An operand expression can contain a statement opcode that re-selects, and
  // several do. s14_e001's victory pose is the case that exposed it: opcode
  // 0x55 places the close-up rig at three 0x53 reads of the *player's*
  // position, and each 0x53 selects the player. Resolving 0x100 afterwards put
  // the rig's pose on pool slot 0 and left the rig at the origin, off camera,
  // with no Orphen anywhere in the shot.
  orphen::ported::entity::OriginalEntity *
  SceneCommandInterpreter::resolveEntityFrom(std::uint32_t index, std::size_t savedCurrent)
  {
    if (index != orphen::ported::entity::kCurrentEntityIndex)
    {
      return resolveEntity(index);
    }
    if (environment_.entityPool == nullptr ||
        savedCurrent >= orphen::ported::entity::kEntitySlotCount)
    {
      return nullptr;
    }
    currentEntity_ = savedCurrent;
    return &environment_.entityPool->slot(savedCurrent);
  }

  // 0x01 (FUN_0025bdd0): take the branch when the expression is zero, otherwise
  // step over the four-byte offset.
  void SceneCommandInterpreter::FUN_0025bdd0_conditional_jump()
  {
    const std::uint32_t condition = FUN_0025c258_evaluate();
    if (condition == 0)
    {
      FUN_0025c220_relativeJump();
    }
    else
    {
      streamOffset_ += 4;
      if (streamOffset_ > blob_.size())
      {
        halted_ = true;
        overran_ = true;
      }
    }
  }

  // 0x02 (FUN_0025be10): switch. Evaluate the selector, read a case count byte,
  // align to 4, then scan (key, target) pairs. On a match the pointer lands on
  // that pair's target; with no match it lands past the table, on the default.
  // Either way the relative jump is taken from wherever it ended up.
  void SceneCommandInterpreter::FUN_0025be10_switch_dispatch()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::uint8_t caseCount = readU8();
    alignStreamTo4();
    if (halted_)
    {
      return;
    }

    for (std::uint8_t index = 0; index < caseCount; ++index)
    {
      if (!canRead(8))
      {
        halted_ = true;
        overran_ = true;
        return;
      }
      const std::uint32_t key = static_cast<std::uint32_t>(blob_[streamOffset_]) |
                                (static_cast<std::uint32_t>(blob_[streamOffset_ + 1]) << 8) |
                                (static_cast<std::uint32_t>(blob_[streamOffset_ + 2]) << 16) |
                                (static_cast<std::uint32_t>(blob_[streamOffset_ + 3]) << 24);
      if (key == selector)
      {
        streamOffset_ += 4; // point at this case's target
        FUN_0025c220_relativeJump();
        return;
      }
      streamOffset_ += 8;
    }

    FUN_0025c220_relativeJump(); // the default target sits past the pairs
  }

  // 0x4D (FUN_0025e628): count byte, then that many raw dwords, each an entity
  // type id handed to FUN_002661f8 -> FUN_002661a8, which resolves the type's
  // model record and loads its model and texture. Negative ids are skipped by
  // the original's walker and are skipped here too.
  void SceneCommandInterpreter::FUN_0025e628_process_resource_ids()
  {
    const std::uint8_t count = readU8();
    for (std::uint8_t index = 0; index < count && !halted_; ++index)
    {
      const std::uint32_t resourceId = FUN_0025c1d0_readStreamU32();
      const std::int16_t narrowed = static_cast<std::int16_t>(resourceId & 0xFFFF);
      if (narrowed > 0)
      {
        trace_.recordPreloadedResource(static_cast<std::uint16_t>(narrowed));
        if (environment_.FUN_002661a8_preload_model)
        {
          environment_.FUN_002661a8_preload_model(static_cast<std::uint16_t>(narrowed));
        }
      }
    }
  }

  // 0x4E (FUN_0025e730): expression, raw dword, expression. Stored as a 12-byte
  // entry [value1][value3][value2] in the 16-entry table opcode 0x51 reads.
  void SceneCommandInterpreter::FUN_0025e730_push_lookup_entry()
  {
    const std::uint32_t value1 = FUN_0025c258_evaluate();
    const std::uint32_t value3 = FUN_0025c1d0_readStreamU32();
    const std::uint32_t value2 = FUN_0025c258_evaluate();

    SceneScriptState &state = *environment_.state;
    if (state.DAT_0035504c_lookupCount < SceneScriptState::kLookupCapacity)
    {
      state.DAT_00571d00_lookup[state.DAT_0035504c_lookupCount] =
          SceneScriptState::LookupEntry{value1, value3, value2};
      ++state.DAT_0035504c_lookupCount;
    }
    // The original prints an overflow warning and drops the entry.
  }

  void SceneCommandInterpreter::placeFromRecord(std::size_t slot,
                                                std::size_t recordIndex,
                                                const orphen::ported::psm2::ObjectPlacementRecord &record,
                                                SpawnRecord &spawnRecord)
  {
    auto &entity = environment_.entityPool->slot(slot);

    // FUN_002662e0: +0x20/+0x24/+0x28, with z mirrored into +0x4C.
    entity.positionX20 = record.position.x;
    entity.positionZ24 = record.position.y;
    entity.positionY28 = record.position.z;
    entity.groundHeight4c = record.position.z;
    entity.facingRadians5c =
        FUN_00216690_wrapAngle(static_cast<float>(record.angle) * kPlacementAngleStep + kPlacementAngleBias);

    // Both spawn paths record which placement record built the entity:
    // FUN_0025e7c0 at *(int *)(pw + 0x4c) and FUN_0025eb48 at the same offset,
    // over an undefined2 * -- byte 0x98. Opcode 0x5A searches on it.
    entity.placementRecordIndex98 = static_cast<std::int32_t>(recordIndex);

    if (environment_.terrainHeight)
    {
      // The record's own z is where this thing was authored to stand, so it is
      // the band to look in. **FUN_0025e7c0 does not sample terrain here** --
      // it writes the record's z into +0x28 and +0x4C and stops -- so this only
      // exists to tell the report whether the placement landed on anything. Its
      // tail does sample, but only for a row whose +0x00 carries bit 0x8000;
      // see FUN_0025e7c0_apply_object_record.
      //
      // It used to write the sample into +0x4C as well, contradicting the line
      // above. s01_e012's hanging lanterns are what showed it: 25 of them at
      // z = 0, and the one at (4, -1.4) sits over a shelf top -- primitive
      // #2223, an upward face at z = 0.25 that the scan legitimately accepts --
      // so that one alone was lifted a quarter unit and hung visibly too high.
      // The save state settles it: every lantern has +0x4C = 0.000 on hardware,
      // and +0x4C equals the spawn z for every other placed prop as well.
      const auto height = environment_.terrainHeight(record.position.x, record.position.y,
                                                     record.position.z,
                                                     record.position.z + entity.height58);
      spawnRecord.grounded = height.has_value();
    }

    spawnRecord.slot = slot;
    spawnRecord.allocated = true;
    spawnRecord.descriptorResolved = entity.modelIndex >= 0;
    spawnRecord.positioned = true;
    spawnRecord.x = entity.positionX20;
    spawnRecord.y = entity.positionZ24;
    spawnRecord.z = entity.positionY28;
  }

  // FUN_0025E7C0:81-119, the tail every placement it spawns runs through. The
  // row is FUN_0025BA98's -- SCR.BIN 0xBD, the same blob FUN_00229980 already
  // synthesised this entity's descriptor from -- so the body measurements below
  // are a second write of numbers the entity already has. The rest is new: hit
  // points, attack, defence and five flag bits that live nowhere else.
  //
  // Only `FUN_002F0608` skips it, by returning 1.
  void SceneCommandInterpreter::FUN_0025e7c0_apply_object_record(
      orphen::ported::entity::OriginalEntity &entity,
      const orphen::ported::resource::StatRecord &record)
  {
    // :83-90. Body and depth bias. FUN_00229980's synthesis reads +0x0C, +0x10
    // and +0x14 out of this same row, so these agree by construction.
    entity.radius54 = record.radius0c;
    // BISECT
    entity.height58 = record.height10;
    entity.hitVolumeHeight120 = record.height10;
    entity.depthBias133 =
        static_cast<std::int8_t>(static_cast<int>(record.float14 / kDAT_00352b98_depthBiasUnit));

    // :91-99. The four stat bytes, each sign-extended into a halfword the way
    // the original's `(short)cStack_xx` does. +0x06 lands in **both** the live
    // hit points and the maximum, so a prop's HP bar is full the moment it
    // spawns.
    const auto byte06 = static_cast<std::int16_t>(static_cast<std::int8_t>(record.byte06));
    entity.staggerTimer12a = static_cast<std::uint16_t>(byte06);
    entity.maxHitPoints128 = static_cast<std::uint16_t>(byte06);
    entity.attackPower12c =
        static_cast<std::uint16_t>(static_cast<std::int16_t>(static_cast<std::int8_t>(record.byte07)));
    entity.defence12e =
        static_cast<std::uint16_t>(static_cast<std::int16_t>(static_cast<std::int8_t>(record.byte08)));
    entity.objectByte132 = record.byte09;
    if (record.byte09 != 0)
    {
      entity.descriptorFlags02 = static_cast<std::uint16_t>(entity.descriptorFlags02 | 0x100u);
    }

    // :100-118. Four bits of the row's own +0x00. 0x4000 and 0x8000 are the two
    // FUN_00229980 already reads; 0x2000 and 0x1000 are read only here.
    const auto flags = static_cast<std::uint16_t>(record.halfword00);
    if ((flags & 0x2000u) != 0)
    {
      entity.descriptorFlags02 = static_cast<std::uint16_t>(entity.descriptorFlags02 | 0x10u);
    }
    if ((flags & 0x4000u) == 0)
    {
      entity.previousPoseColumnAe = entity.animationA0;
    }
    else
    {
      entity.flags06 = 0;
    }
    if ((flags & 0x8000u) != 0)
    {
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFF7u);
      // FUN_00227798(+0x20, +0x24, +0x28): the body-less point query, staged
      // with the same z for feet and head. **This is the one placement that
      // does sample terrain** -- every other prop keeps the record's authored
      // z, which is what the comment in placeFromRecord is about. A miss leaves
      // +0x4C alone; the original's return in that case is not modelled, and no
      // scene in the port reaches this branch yet.
      if (environment_.terrainHeight)
      {
        const auto height = environment_.terrainHeight(entity.positionX20, entity.positionZ24,
                                                       entity.positionY28, entity.positionY28);
        if (height.has_value())
        {
          entity.groundHeight4c = *height;
        }
      }
    }
    if ((flags & 0x1000u) != 0)
    {
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 1u);
    }
  }

  // 0x4F (FUN_0025e7c0): walk the map's object placement table and instantiate
  // every record in groups 0, 4 and 5. The record's +0x0E id is one-based and
  // maps into the *map-streamed* descriptor bands rather than the executable's
  // static tables:
  //
  //   group 0 -> (id - 1) + 0x272
  //   group 4 -> (id - 1) + 0x373
  //   group 5 -> (id - 1) + 0x474
  //
  // Those descriptors ship with the map, so the port cannot resolve them out of
  // SLUS_200.11 and the entity keeps default collision dimensions. That is
  // recorded rather than papered over.
  void SceneCommandInterpreter::FUN_0025e7c0_process_placements()
  {
    if (environment_.map == nullptr || environment_.entityPool == nullptr)
    {
      return;
    }

    const auto &placements = environment_.map->DAT_003556e8_objectPlacements;
    for (std::size_t recordIndex = 0; recordIndex < placements.size(); ++recordIndex)
    {
      const auto &record = placements[recordIndex];
      const std::int8_t group = record.group;
      if (group != 0 && group != 4 && group != 5)
      {
        continue;
      }

      const std::int32_t index = static_cast<std::int32_t>(record.id) - 1;
      if (index < 0)
      {
        continue;
      }

      std::int32_t typeId = index + 0x272;
      if (group == 4)
      {
        typeId = index + 0x373;
      }
      else if (group == 5)
      {
        typeId = index + 0x474;
      }

      SpawnRecord &spawnRecord = trace_.beginSpawn();
      spawnRecord.scriptOffset = streamOffset_;
      spawnRecord.typeId = typeId;

      const std::size_t slot =
          environment_.entityPool->FUN_00265e28_allocate_and_initialize(typeId, *environment_.descriptors);
      if (slot >= orphen::ported::entity::kEntitySlotCount)
      {
        continue;
      }
      currentEntity_ = slot;
      placeFromRecord(slot, recordIndex, record, spawnRecord);

      // :62-79. **A placement whose +0x0F byte is negative is a tagged object.**
      // The byte negated is the entity's +0x95, which is the battle actor-record
      // id it answers to, and the entity is spawned hidden (+0x08 bit 0) with
      // +0x02 bit 0x4000 and +0x04 bit 0 raised.
      //
      // s01_e012's seven `group 0 id 34` markers carry 0xFF..0xF9, so they take
      // +0x95 = 1..7 and stay invisible: they are the party's standing marks,
      // not props. The EE dump agrees exactly -- its slots 20 and 22 read
      // +0x02 = 0x4080, +0x04 = 0x00D9, +0x08 = 0x0011 and +0x95 = 3 and 5,
      // against +0x02 = 0x0080, +0x04 = 0x00D8, +0x95 = 0 on every untagged
      // prop beside them.
      auto &entity = environment_.entityPool->slot(slot);
      const auto tag = static_cast<std::int8_t>(record.param);
      if (tag < 0)
      {
        entity.byte95 = static_cast<std::uint8_t>(-tag);
        entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 1u);
        entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 | 1u);
        entity.descriptorFlags02 = static_cast<std::uint16_t>(entity.descriptorFlags02 | 0x4000u);

        // :70-77. In a section-14 scene the tag is live: one hit point, bind
        // into the actor table under that id, and unhide. This is the whole
        // reason s14_e012's Darkness Element can be locked onto -- placement
        // #104 is 0xB0, so it answers to record id 0x50, the one entry in the
        // encounter table that no enemy claims.
        if (environment_.DAT_003555d3_groupEScene)
        {
          entity.staggerTimer12a = 1;
          if (environment_.FUN_0023f8b8_bind_battle_actor)
          {
            environment_.FUN_0023f8b8_bind_battle_actor(slot);
          }
          entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 & 0xFFFEu);

          // FUN_002F0608 retypes it into the 0x6C..0x74 element band and
          // returns 1, which is what skips the tail below. See
          // original_element_object.h.
          if (environment_.uGpffffadf4_objectStats != nullptr &&
              environment_.DAT_0058b970_elementDamage != nullptr)
          {
            const auto row = environment_.uGpffffadf4_objectStats->FUN_0025ba98_record(
                environment_.DAT_00355208_mapPropBank, entity.typeId00);
            if (row.has_value() &&
                orphen::ported::entity::FUN_002f0608_element_object(
                    entity, *row, *environment_.DAT_0058b970_elementDamage))
            {
              spawnRecord.typeId = entity.typeId00;
              continue;
            }
          }
        }
      }

      // :81-119. The shared tail. FUN_002F0608 is the only way past it.
      if (environment_.uGpffffadf4_objectStats != nullptr)
      {
        const auto row = environment_.uGpffffadf4_objectStats->FUN_0025ba98_record(
            environment_.DAT_00355208_mapPropBank, entity.typeId00);
        if (row.has_value())
        {
          FUN_0025e7c0_apply_object_record(entity, *row);
        }
      }
    }
  }

  // 0x61 (FUN_0025f4b8): mask expression, then a raw selector byte; returns
  // whether any masked bit is set in one of two words.
  //
  // The three globals it reads are fields of pool slot 0, not standalone state:
  // DAT_0058bebc is 0x58BEB0 + 0x0C, DAT_0058bf1c is +0x6C and DAT_0058bf20 is
  // +0x70 -- all on the lead player. analyzed/ops/0x61_*.c describes them as
  // cached controller state, which is a guess; the addresses say otherwise.
  //
  // Selector bit 7 picks +0x70 over +0x6C. Bits 0..6, if any are set, gate the
  // whole test on +0x0C bit 0. +0x0C bit 0x100 disables it outright.
  std::uint32_t SceneCommandInterpreter::FUN_0025f4b8_test_lead_flag_word()
  {
    const std::uint32_t callOffset = streamOffset_;
    const std::uint32_t mask = FUN_0025c258_evaluate();
    const std::uint8_t selector = readU8();
    if (halted_ || environment_.entityPool == nullptr)
    {
      return 0;
    }

    const auto &lead = environment_.entityPool->leadPlayer();
    const std::uint32_t gate = lead.collisionFlags0c;
    const std::uint32_t word = (selector & 0x80u) != 0 ? lead.flagWord70 : lead.flagWord6c;

    bool passed = false;
    if ((gate & 0x100u) == 0 && ((selector & 0x7Fu) == 0 || (gate & 1u) != 0))
    {
      passed = (word & mask) != 0;
    }

    // Every call site is recorded with its mask, because a panel's flag cannot
    // be learned any other way: the branch stays untaken until the player is
    // standing on the surface that carries it.
    trace_.recordTerrainTrigger(callOffset, mask, selector, word, passed);
    return passed ? 1u : 0u;
  }

  bool SceneCommandInterpreter::warpPending() const
  {
    return environment_.iGpffffb27c_changePending && environment_.iGpffffb27c_changePending();
  }

  // FUN_00260D30:22-26 and FUN_00260E30:25-29. DAT_0058BF1C is the lead's
  // +0x6C, the terrain word under it; flag 0x10000 waives "on the ground".
  bool SceneCommandInterpreter::leadStandsOnWarpFloor(std::uint32_t mask,
                                                      std::uint32_t flags) const
  {
    if (environment_.entityPool == nullptr)
    {
      return false;
    }
    const auto &lead = environment_.entityPool->leadPlayer();
    return (lead.flagWord6c & mask) != 0 &&
           ((flags & 0x10000u) != 0 || (lead.collisionFlags0c & 1u) != 0);
  }

  // Flag 2: the fade-out is armed and the lead goes to state 10, which takes
  // the pad away while the screen darkens. Flag 0x200000 calls FUN_0025D610,
  // which is an empty function.
  void SceneCommandInterpreter::beginWarpFade(std::uint32_t flags)
  {
    if ((flags & 2u) == 0)
    {
      return;
    }
    if (environment_.DAT_00571dc0_screenFade != nullptr)
    {
      environment_.DAT_00571dc0_screenFade->FUN_0025d1c0_arm(true, 0xC, 0x000000);
    }
    if (environment_.entityPool != nullptr)
    {
      environment_.entityPool->leadPlayer().state60 = 10;
    }
  }

  // 0x62 (FUN_0025f548): find an occupied pool slot by its `+0x95` tag.
  //
  //   FUN_0025c258(acStack_20);
  //   puVar3 = &DAT_0058d120; pcVar4 = &DAT_005a96ba; iVar1 = 0xf5; iVar2 = 0x50;
  //   while (*pcVar4 == '\0' || *(char *)(puVar3 + 0x95) != acStack_20[0]) {
  //     iVar2 += 8; puVar3 += 0xec; --iVar1; ++pcVar4;
  //     if (iVar1 == -1) return 0;
  //   }
  //   return iVar2 >> 3;
  //
  // `analyzed/ops/0x62_*.c` reads this as a second, separate entity pool. It is
  // not. `DAT_0058beb0` + 10 * 0x1D8 is `0x58D120` exactly, and the eight
  // FUN_00265ec0 calls in FUN_0022a418 walk `0x58c260`..`0x58cf48` at the same
  // 0x1D8 stride to land right in front of it -- this is slot 10 of the one
  // pool, and `DAT_005a96ba` is its occupancy array. The same file also reads
  // the return as an index in 80..324 by dropping the `>> 3`: the counter runs
  // in eighths so that `0x50 >> 3` is 10, and what comes back is an ordinary
  // pool slot index that 0x58 will select on.
  //
  // The comparison is `char` on both sides in the original, so only the low byte
  // of the expression takes part. A tag of 0 can never match, because a slot
  // holding 0 is indistinguishable from the miss return.
  std::uint32_t SceneCommandInterpreter::FUN_0025f548_find_entity_by_tag()
  {
    const std::uint32_t tag = FUN_0025c258_evaluate();
    if (halted_ || environment_.entityPool == nullptr)
    {
      return 0;
    }

    const auto &pool = *environment_.entityPool;
    const auto wanted = static_cast<std::int8_t>(tag & 0xFFu);
    for (std::size_t slot = orphen::ported::entity::kFirstScriptSlot; slot < pool.slotCount(); ++slot)
    {
      if (pool.status(slot) == orphen::ported::entity::SlotStatus::Free)
      {
        continue;
      }
      if (static_cast<std::int8_t>(pool.slot(slot).byte95) == wanted)
      {
        return static_cast<std::uint32_t>(slot);
      }
    }
    return 0;
  }

  // 0xE7 / 0xE8 (FUN_00265290): read or write `DAT_00355064`.
  //
  //   if (DAT_00355cd8 == 0xe8) { FUN_0025c258(v); DAT_00355064 = (ushort)v[0]; }
  //   else                        v[0] = (uint)DAT_00355064;
  //   return v[0];
  //
  // So 0xE8 takes an expression and 0xE7 takes none, and both return the value
  // that ended up in the word. It is stored and returned as a **halfword**.
  //
  // `DAT_00355064` is `uGpffffb0f4`: 0x00359F70 - 0x355064 = 0x4F0C, and gp
  // 0xffffb0f4 is -0x4F0C. That makes this pair a direct handle on **the
  // scheduler's second gate** -- the one a record with bit 15 set in its gate
  // waits on -- rather than some unrelated global, which is what
  // `analyzed/ops/0xE7_0xE8_*.c` reads it as. A scene can therefore open its own
  // gates rather than waiting for the dialogue driver to do it: s14_e045's
  // opening body ends `0x125 cue 621; 0xE8 1; 0x9E -1`, which drops the 0x6000
  // the init raised and leaves bit 0 up for whatever waits on it next.
  std::uint32_t SceneCommandInterpreter::FUN_00265290_get_or_set_gate_mask()
  {
    const std::uint16_t opcode = currentOpcode_;
    if (opcode != 0xE8)
    {
      return environment_.state->uGpffffb0f4_gateMask & 0xFFFFu;
    }

    const std::uint32_t value = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    environment_.state->uGpffffb0f4_gateMask = value & 0xFFFFu;
    return value & 0xFFFFu;
  }

  // 0xE5 (FUN_002651a0): load a background model into one of the four slots.
  //
  //   uVar1 = *DAT_00355cd0; DAT_00355cd0 += 1;   /* an undefined2 * */
  //   FUN_0025c258(auStack_30);
  //   FUN_0022cd88(uVar1, auStack_30[0]);
  //
  // Ghidra's `+ 1` on a halfword pointer is two stream bytes, and the
  // disassembly at 0x002651B4 spells it out: `lbu`, `lbu`, `sll 8`, `or`, then
  // `sll 16` / `sra 16`. So the id is **two inline bytes, little-endian,
  // sign-extended**, and the slot is the one expression that follows.
  //
  // analyzed/ filed this as "emit_audio_pair_with_inline_byte" and it has
  // nothing to do with audio; see analyzed/ops/0xE5_load_backdrop_model.c.
  std::uint32_t SceneCommandInterpreter::FUN_002651a0_load_background_model()
  {
    if (!canRead(2))
    {
      halted_ = true;
      return 0;
    }
    const std::uint8_t low = readU8();
    const std::uint8_t high = readU8();
    const std::int16_t resourceId =
        static_cast<std::int16_t>(static_cast<std::uint16_t>(low | (high << 8)));

    const std::uint32_t slot = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    if (environment_.FUN_0022cd88_load_background_model)
    {
      environment_.FUN_0022cd88_load_background_model(resourceId,
                                                      static_cast<std::int32_t>(slot));
    }
    return 0;
  }

  // 0xE6 (FUN_00265200): the shade byte and Z rotation of one background slot.
  //
  // Three expressions into one stack frame -- `&iStack_20`, `| 4`, `| 8` -- so
  // slot, shade and angle in that order. The middle one is read back as an
  // `undefined1`, which on a little-endian store is the **low byte** of the
  // word the evaluator wrote.
  //
  //   if (3 < slot) FUN_0026bfc0(0x34d3d0);      /* diagnose and keep going */
  //   (&DAT_00345a38)[slot * 0x24] = shade;
  //   *(float *)(&DAT_00345a34 + slot * 0x24) = (float)angle / DAT_00352cd4;
  //
  // Note the original does not *stop* on a bad slot, it only prints -- but it
  // then indexes with it anyway. The port refuses instead, because a descriptor
  // array here is a bounded std::array rather than the middle of BSS.
  //
  // DAT_00352cd4 is 100000, the same divisor every coordinate operand uses.
  std::uint32_t SceneCommandInterpreter::FUN_00265200_set_background_slot()
  {
    const std::uint32_t slot = FUN_0025c258_evaluate();
    const std::uint32_t shade = FUN_0025c258_evaluate();
    const float angleZ = scaledOperand();
    if (halted_)
    {
      return 0;
    }
    if (slot > 3)
    {
      return 0;
    }
    if (environment_.FUN_00265200_set_background_slot)
    {
      environment_.FUN_00265200_set_background_slot(
          static_cast<std::int32_t>(slot), static_cast<std::uint8_t>(shade & 0xFFu), angleZ);
    }
    return 0;
  }

  // 0x3C (FUN_0025daf8): `FUN_0025c258(&gp0xffffb298)` and nothing else --
  // evaluate one expression straight into a global.
  //
  // gp 0xffffb298 against the 0x00359F70 base is **0x00355208**, the map-prop
  // bank. Ghidra renders the same address as `iGpffffb298` in FUN_00229980 and
  // FUN_0025ba98 and as `DAT_00355208` in FUN_0022a418 and FUN_0025e7c0, which
  // is what hid it: `analyzed/opcode_dispatch_tables.md` calls this an "entity
  // descriptor counter" on the strength of the gp name alone. It is the bank
  // FUN_00229980 resolves type ids 0x272..0x371 against.
  //
  // Which makes this opcode the other half of the group-0xE handoff. FUN_0022a418
  // seeds DAT_00355208 from DAT_003551f4, and opcode 0x8E never writes
  // DAT_003551f4 -- so a scene arrived at through 0x8E inherits the *departing*
  // stage's bank and would resolve every streamed prop against the wrong one.
  // 0x3C is how such a scene names its own: it is the first statement of
  // s14_e045's init, at 0x17a3, and it asks for bank 10.
  // FUN_0025DA48, the BCD pack both coordinate reads go through:
  // `(v & 0xff) % 10 | (v & 0xff) / 10 << 4`. It is a *pack*, not a conversion
  // to a number -- section 14 comes back as 0x14, so a script literal like
  // s01_e014's `0x113` reads as section 01, entry 13 and the comparison is done
  // in the digits the game prints.
  namespace
  {
    std::uint32_t FUN_0025da48_bcd(std::int32_t value)
    {
      const std::uint32_t byte = static_cast<std::uint32_t>(value) & 0xFFu;
      return (byte % 10u) | ((byte / 10u) << 4);
    }
  } // namespace

  // 0x3A (FUN_0025DAB8): the scene the player came *from*, as
  // `bcd(section) * 0x100 + bcd(entry)`. No operands. FUN_0022B2C0 stored the
  // pair on the way out and the load did not disturb it, so a destination
  // script can branch on its own approach -- which is exactly what s01_e014's
  // start entry does, with a 0x02 switch whose one case is 0x0113.
  std::uint32_t SceneCommandInterpreter::FUN_0025dab8_backup_map_coordinates()
  {
    return FUN_0025da48_bcd(environment_.uGpffffae10_backupSection) * 0x100u +
           FUN_0025da48_bcd(environment_.uGpffffae14_backupEntry);
  }

  // 0x3B (FUN_0025DA78): the same read against the scene that is loaded.
  std::uint32_t SceneCommandInterpreter::FUN_0025da78_map_coordinates()
  {
    return FUN_0025da48_bcd(environment_.iGpffffb284_mapSection) * 0x100u +
           FUN_0025da48_bcd(environment_.uGpffffb280_mapEntry);
  }

  std::uint32_t SceneCommandInterpreter::FUN_0025daf8_set_map_prop_bank()
  {
    const std::uint32_t bank = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    // FUN_0025BA98 reads the same global, and the placements that follow in this
    // very init take their body sizes through it.
    environment_.DAT_00355208_mapPropBank = static_cast<int>(static_cast<std::int32_t>(bank));
    if (environment_.FUN_0025daf8_set_map_prop_bank)
    {
      environment_.FUN_0025daf8_set_map_prop_bank(static_cast<std::int32_t>(bank));
    }
    return 0;
  }

  // 0x9D (FUN_00261cb8): install an object script into a slot. The operand is a
  // raw dword offset from the script base, which the original turns into an
  // absolute pointer; the port keeps it as a blob offset. Note the bound is
  // 0x40, so 0x9D cannot reach the lead-bound slot -- that is 0xA8's job.
  std::uint32_t SceneCommandInterpreter::FUN_00261cb8_install_slot()
  {
    const std::uint32_t slot = FUN_0025c258_evaluate();
    const std::uint32_t offset = FUN_0025c1d0_readStreamU32();
    if (halted_)
    {
      return 0;
    }
    if (slot >= SceneScriptState::kLeadSlot)
    {
      // The original reports a fatal diagnostic and stops. A slot index this far
      // out means the stream is not where we think it is.
      return haltUnimplemented(currentOpcode_);
    }
    environment_.state->DAT_00355cf4_objectScriptSlots[slot] = offset;
    return 0;
  }

  // 0x9E (FUN_00261d18): clear a slot. A negative selector means "the slot I am
  // running in", which is how a one-shot object script retires itself. The bound
  // here is 0x41, so unlike 0x9D this one can clear the lead slot.
  std::uint32_t SceneCommandInterpreter::FUN_00261d18_clear_slot()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }

    SceneScriptState &state = *environment_.state;
    std::uint32_t slot = selector;
    if (static_cast<std::int32_t>(selector) < 0)
    {
      if (state.DAT_00355cf8_currentSlot < 0)
      {
        return haltUnimplemented(currentOpcode_);
      }
      slot = static_cast<std::uint32_t>(state.DAT_00355cf8_currentSlot);
    }
    else if (selector > SceneScriptState::kLeadSlot)
    {
      return haltUnimplemented(currentOpcode_);
    }

    if (slot < SceneScriptState::kObjectScriptSlots)
    {
      state.DAT_00355cf4_objectScriptSlots[slot] = 0;
    }
    return 0;
  }

  // 0x9F (FUN_00261d88): is a slot occupied? The index is a raw stream byte, not
  // an expression -- one of the few opcodes that mixes the two.
  std::uint32_t SceneCommandInterpreter::FUN_00261d88_slot_occupied()
  {
    const std::uint8_t slot = readU8();
    if (halted_)
    {
      return 0;
    }
    if (slot > SceneScriptState::kLeadSlot)
    {
      return haltUnimplemented(currentOpcode_);
    }
    return environment_.state->DAT_00355cf4_objectScriptSlots[slot] != 0 ? 1u : 0u;
  }

  // 0xA0 (FUN_00261de0): the first free general slot, or -1 when all 62 are
  // taken. Only searches 0x00..0x3D; the late slots and the lead slot are not
  // allocatable.
  std::uint32_t SceneCommandInterpreter::FUN_00261de0_find_free_slot()
  {
    return static_cast<std::uint32_t>(environment_.state->findFreeObjectScriptSlot());
  }

  // 0xA1 (FUN_00261e30), 0xA2 (FUN_00261ea8), 0xA3 (FUN_00261f08): arm, disarm
  // and read one of FUN_0025ce30's four channels.
  //
  // All three take the channel as an expression and reduce it modulo 4 with the
  // MIPS signed-division idiom, which truncates toward zero; for the
  // non-negative values scenes actually use that is a plain `% 4`. 0xA1 then
  // reads an *inline* u32 -- the stream offset -- not an expression.
  std::uint32_t SceneCommandInterpreter::FUN_00261e30_arm_event_channel()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    const std::uint32_t streamOffset = FUN_0025c1d0_readStreamU32();
    if (halted_)
    {
      return 0;
    }

    const std::size_t channel = selector % SceneScriptState::kEventChannelCount;
    auto &state = *environment_.state;
    state.DAT_00571e40_eventChannels[channel].cursor = streamOffset;
    state.DAT_00571e40_eventChannels[channel].timer = 0;

    trace_.recordEventStreamArmed(ScriptTrace::EventStreamArmed{
        trace_.frame(), static_cast<std::uint8_t>(channel), streamOffset});
    return 0;
  }

  std::uint32_t SceneCommandInterpreter::FUN_00261ea8_clear_event_channel()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    const std::size_t channel = selector % SceneScriptState::kEventChannelCount;
    environment_.state->DAT_00571e40_eventChannels[channel].cursor = 0;
    return 0;
  }

  std::uint32_t SceneCommandInterpreter::FUN_00261f08_read_event_channel()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    const std::size_t channel = selector % SceneScriptState::kEventChannelCount;
    return environment_.state->DAT_00571e40_eventChannels[channel].consumed;
  }

  // 0xA8 (FUN_00262f38): install the lead-bound slot and put the lead player
  // into the state that runs it.
  std::uint32_t SceneCommandInterpreter::FUN_00262f38_install_lead_slot()
  {
    const std::uint32_t offset = FUN_0025c1d0_readStreamU32();
    if (halted_)
    {
      return 0;
    }
    environment_.state->DAT_00355cf4_objectScriptSlots[SceneScriptState::kLeadSlot] = offset;
    if (environment_.entityPool != nullptr)
    {
      orphen::ported::entity::FUN_00225bf0_set_state_and_animation(
          environment_.entityPool->leadPlayer(), 10, 1);
    }
    return 0;
  }

  // 0xA9 (FUN_00262f80): x, y expressions and an inline walk/run byte. Walks
  // the lead one frame toward (x, y) and returns 1 once it is closer than a
  // frame's step, without snapping onto the point. The step is
  // iGpffffb64c * 64 * DAT_00352C9C walking, * 128 * DAT_00352C98 running --
  // both 1/81920 in the retail ELF -- and it lands in +0x30/+0x34 for
  // FUN_002261E0 to spend. +0xA0 is written bare, no FUN_00225bf0: 0xB walk,
  // 0xE run, 1 on arrival.
  std::uint32_t SceneCommandInterpreter::FUN_00262f80_step_lead_toward()
  {
    const float targetX = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    const float targetZ = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    const std::uint8_t run = readU8();
    if (halted_ || environment_.entityPool == nullptr)
    {
      return 0;
    }
    constexpr float kDAT_00352c98_runScale = 1.0f / 81920.0f;
    constexpr float kDAT_00352c9c_walkScale = 1.0f / 81920.0f;
    constexpr std::uint16_t kWalkAnimation = 0x0B;
    constexpr std::uint16_t kRunAnimation = 0x0E;
    constexpr std::uint16_t kIdleAnimation = 1;

    auto &lead = environment_.entityPool->leadPlayer();
    const float deltaX = targetX - lead.positionX20;
    const float deltaZ = targetZ - lead.positionZ24;
    const float step = static_cast<float>(environment_.frameTicks) *
                       (run == 0 ? 64.0f * kDAT_00352c9c_walkScale : 128.0f * kDAT_00352c98_runScale);
    lead.animationA0 = run == 0 ? kWalkAnimation : kRunAnimation;

    // FUN_00216608.
    if (std::sqrt(deltaX * deltaX + deltaZ * deltaZ) < step)
    {
      lead.animationA0 = kIdleAnimation;
      return 1;
    }

    // :41-44, a footstep on a keyframe carrying 0x100 while +0x04 & 0x81000 is
    // all set -- FUN_00256ff8's gate without its dust.
    if ((lead.flagsAa & 0x100) != 0 && (lead.halfword04 & 0x1000) != 0 && (lead.flags06 & 8) != 0 &&
        environment_.FUN_00267d38_play_at_entity)
    {
      const auto &sampleGround = environment_.FUN_00227070_sample_ground;
      const std::optional<std::uint32_t> terrain = orphen::ported::entity::FUN_00255d88_terrain_word(
          lead, environment_.map,
          [&sampleGround](float x, float y, float z)
          {
            // +0x04 bit 2 makes FUN_00227070 the single-point FUN_00227798.
            const auto sample = sampleGround ? sampleGround(x, y, z, 0.0f, 0.0f, 2u, 0u) : std::nullopt;
            return sample.has_value() ? static_cast<std::int16_t>(sample->packedPrimitive) : std::int16_t{-1};
          });
      environment_.FUN_00267d38_play_at_entity(
          orphen::ported::entity::FUN_00255d88_surface_cue(
              lead.typeId00, terrain, lead.interactTarget68 >= 0,
              run == 0 ? orphen::ported::entity::SurfaceSoundKind::Walk
                       : orphen::ported::entity::SurfaceSoundKind::Run),
          0);
    }

    // FUN_00305408 / FUN_00305130 / FUN_00305218.
    lead.facingRadians5c = std::atan2(deltaZ, deltaX);
    lead.desiredDeltaX30 += step * std::cos(lead.facingRadians5c);
    lead.desiredDeltaZ34 += step * std::sin(lead.facingRadians5c);
    return 0;
  }

  // 0xAA (FUN_00263118): cancel lead motion and clear the lead-bound slot. The
  // motion cancel is FUN_00252d88, which the port has not ported; clearing the
  // slot is the part that matters here and the part that is observable.
  std::uint32_t SceneCommandInterpreter::FUN_00263118_clear_lead_slot()
  {
    environment_.state->DAT_00355cf4_objectScriptSlots[SceneScriptState::kLeadSlot] = 0;
    return 0;
  }

  // 0x96 (FUN_002618c0): three expressions packed into uGpffffb6fc as 0xRRGGBB.
  void SceneCommandInterpreter::FUN_002618c0_set_global_rgb()
  {
    const std::uint32_t red = FUN_0025c258_evaluate();
    const std::uint32_t green = FUN_0025c258_evaluate();
    const std::uint32_t blue = FUN_0025c258_evaluate();
    environment_.state->uGpffffb6fc_globalRgb = (red << 16) | (green << 8) | blue;
  }

  // 0x97 (FUN_00261910): a direction vector then a colour. The vector is scaled
  // the same way world coordinates are; the colour packs like 0x96.
  void SceneCommandInterpreter::FUN_00261910_set_vector_with_rgb()
  {
    for (int axis = 0; axis < 3; ++axis)
    {
      environment_.state->DAT_003439c8_vector[axis] =
          static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    }
    const std::uint32_t red = FUN_0025c258_evaluate();
    const std::uint32_t green = FUN_0025c258_evaluate();
    const std::uint32_t blue = FUN_0025c258_evaluate();
    environment_.state->uGpffffb700_vectorRgb = (red << 16) | (green << 8) | blue;

    // FUN_00216510(0x3439c8): normalise in place through VU0 macro mode, and
    // leave a zero vector alone rather than dividing by zero. This is not
    // cosmetic -- VU1 dots the vector against unit normals expecting a unit
    // length, and s01_e024's script writes (1, 0, -1), which the save state
    // shows in VU memory as (0.7071, 0, -0.7071).
    float *vector = environment_.state->DAT_003439c8_vector;
    const float lengthSquared =
        vector[0] * vector[0] + vector[1] * vector[1] + vector[2] * vector[2];
    if (lengthSquared > 0.0f)
    {
      const float scale = 1.0f / std::sqrt(lengthSquared);
      vector[0] *= scale;
      vector[1] *= scale;
      vector[2] *= scale;
    }
  }

  // 0x99 (FUN_00261af0): three expressions over fGpffff8cd8 (0x00352C48,
  // 100000.0, the coordinate scale) into DAT_00343A08..10. No normalising.
  // The sun's offset from the lead, for FUN_002025E0's lens flare.
  void SceneCommandInterpreter::FUN_00261af0_set_sun_offset()
  {
    for (int axis = 0; axis < 3; ++axis)
    {
      environment_.state->DAT_00343a08_sunOffset[axis] =
          static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    }
  }

  // 0x9A (FUN_00261b80): eight expressions in stream order -- track index, the
  // three channels of the start colour, the three of the end colour, then the
  // duration in frames. The original packs each triple as
  // `c2 << 16 | c1 << 8 | c0` before handing it to FUN_0025d408, which splits
  // it straight back apart; the packing is preserved here only because the
  // channel *order* rides on it, and FUN_0025d590 indexes the bytes positionally.
  void SceneCommandInterpreter::FUN_00261b80_arm_fade_track()
  {
    const std::uint32_t track = FUN_0025c258_evaluate();
    std::uint32_t start[3]{};
    std::uint32_t end[3]{};
    for (std::uint32_t &channel : start)
    {
      channel = FUN_0025c258_evaluate() & 0xFFu;
    }
    for (std::uint32_t &channel : end)
    {
      channel = FUN_0025c258_evaluate() & 0xFFu;
    }
    const std::int32_t duration = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_)
    {
      return;
    }

    // The original reports ER_PARAM above 15 and then indexes anyway.
    environment_.state->DAT_00572078_fadeTracks.FUN_0025d408_arm(
        track,
        (start[2] << 16) | (start[1] << 8) | start[0],
        (end[2] << 16) | (end[1] << 8) | end[0],
        duration);

    trace_.noteFadeTrackArmed(track, duration);
  }

  // 0xBF / 0xC0 (FUN_00263f28): r, g, b, radius. The opcode picks the
  // allocator -- 0xC0 scans from slot 0, 0xBF from slot 3 -- and the shared
  // body then writes the colour and the radius, but *only* if a slot was free.
  // A full table returns -1 and drops the light silently, which is why the
  // return value is the script's handle for every later 0xC2..0xC7.
  std::int32_t SceneCommandInterpreter::FUN_00263f28_allocate_light()
  {
    // The opcode has to be captured before any operand is evaluated.
    const std::uint16_t allocateOpcode = currentOpcode_;
    const std::uint32_t red = FUN_0025c258_evaluate();
    const std::uint32_t green = FUN_0025c258_evaluate();
    const std::uint32_t blue = FUN_0025c258_evaluate();
    const std::int32_t rawRadius = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_)
    {
      return -1;
    }

    auto &table = environment_.state->DAT_00343888_lights;
    const std::int32_t slot = allocateOpcode == 0xBF ? table.FUN_00266008_allocateFromThree()
                                                     : table.FUN_00266050_allocateFromZero();
    if (slot < 0)
    {
      return -1;
    }

    auto &light = table.slot(static_cast<std::uint32_t>(slot));
    light.red = static_cast<std::uint8_t>(red);
    light.green = static_cast<std::uint8_t>(green);
    light.blue = static_cast<std::uint8_t>(blue);
    light.radius = static_cast<float>(rawRadius) / kScriptCoordinateScale;
    table.noteRadius(static_cast<std::uint32_t>(slot), light.radius);
    return slot;
  }

  // 0x36 / 0x38 (FUN_0025d768): read one word of the 128-entry work array, or
  // one byte of the flag array. The original range-checks and reports
  // ER_PARAM; the port clamps and returns zero instead of aborting the process.
  std::uint32_t SceneCommandInterpreter::FUN_0025d768_read_work_or_flag()
  {
    // Capture the opcode *before* evaluating any operand. An operand expression
    // can contain another statement opcode -- work reads (0x36) are the common
    // case -- and evaluating it overwrites currentOpcode_ / DAT_00355cd8. Every
    // original that branches on its own opcode saves it in its first instruction
    // for exactly this reason. Reading it afterwards made this handler fall
    // through its switch and silently do nothing.
    const std::uint16_t opcode = currentOpcode_;
    const std::uint32_t index = FUN_0025c258_evaluate();
    SceneScriptState &state = *environment_.state;

    if (opcode == 0x36)
    {
      return index < SceneScriptState::kWorkWordCount ? state.DAT_00355060_work[index] : 0u;
    }

    const std::size_t bucket = static_cast<std::size_t>(static_cast<std::int32_t>(index)) >> 3;
    return bucket < SceneScriptState::kFlagBucketCount ? state.DAT_00342b70_flags[bucket] : 0u;
  }

  // 0x37 / 0x39 (FUN_0025d818): index expression, value expression, then a raw
  // sub-opcode byte in 0x25..0x2F selecting the assignment. Returns the result,
  // which scripts read back inside expressions.
  std::uint32_t SceneCommandInterpreter::FUN_0025d818_write_work_or_flag()
  {
    const bool targetsWork = (currentOpcode_ == 0x37);
    const std::uint32_t index = FUN_0025c258_evaluate();
    const std::uint32_t operand = FUN_0025c258_evaluate();
    const std::uint8_t operation = readU8();
    if (halted_)
    {
      return 0;
    }

    SceneScriptState &state = *environment_.state;
    const std::size_t bucket = static_cast<std::size_t>(static_cast<std::int32_t>(index)) >> 3;

    std::uint32_t value = 0;
    if (targetsWork)
    {
      value = index < SceneScriptState::kWorkWordCount ? state.DAT_00355060_work[index] : 0u;
    }
    else
    {
      value = bucket < SceneScriptState::kFlagBucketCount ? state.DAT_00342b70_flags[bucket] : 0u;
    }

    switch (operation)
    {
    case 0x25: value = operand; break;
    case 0x26: value = value * operand; break;
    case 0x27:
      if (operand == 0)
      {
        halted_ = true;
        overran_ = true;
        return 0;
      }
      value = static_cast<std::uint32_t>(static_cast<std::int32_t>(value) / static_cast<std::int32_t>(operand));
      break;
    case 0x28:
      if (operand == 0)
      {
        halted_ = true;
        overran_ = true;
        return 0;
      }
      value = static_cast<std::uint32_t>(static_cast<std::int32_t>(value) % static_cast<std::int32_t>(operand));
      break;
    case 0x29: value = value + operand; break;
    case 0x2A: value = value - operand; break;
    case 0x2B: value = value & operand; break;
    case 0x2C: value = value ^ operand; break;
    case 0x2D: value = value | operand; break;
    case 0x2E: value = value + 1; break;
    case 0x2F: value = value - 1; break;
    default:
      // The original reports an unknown-operation warning and leaves the target
      // untouched. Halt instead: an unknown sub-opcode means the stream is not
      // where we think it is.
      return haltUnimplemented(currentOpcode_);
    }

    if (targetsWork)
    {
      if (index < SceneScriptState::kWorkWordCount)
      {
        state.DAT_00355060_work[index] = value;
      }
    }
    else if (bucket < SceneScriptState::kFlagBucketCount)
    {
      state.DAT_00342b70_flags[bucket] = static_cast<std::uint8_t>(value);
    }

    return value;
  }

  // 0x3D..0x40 (FUN_0025e560): the event-flag query / set / clear / toggle.
  //
  // **These are not resource queries.** The port read them that way -- always
  // answering "not loaded" and writing nothing -- which meant every gate in
  // every scene saw a cleared flag and no script could ever latch its own
  // progress. It is why s01_e012's opening stalled on record 2 of its cutscene
  // stream waiting for flag 3, and it would have blocked every later scene the
  // same way.
  //
  // The mode is the opcode byte itself, which FUN_0025e560 reads back off the
  // stream as a character:
  //
  //   0x3D '='  query only
  //   0x3E '>'  set        (FUN_002663a0)
  //   0x3F '?'  clear      (FUN_002663d8)
  //   0x40 '@'  toggle     (FUN_00266418)
  //
  // All four return the flag's value **as it was before the write**, so a script
  // can test and latch in one instruction.
  std::uint32_t SceneCommandInterpreter::FUN_0025e560_event_flag()
  {
    const std::uint16_t opcode = currentOpcode_;
    const std::uint32_t flagId = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }

    auto &state = *environment_.state;
    const bool before = state.FUN_00266368_eventFlag(flagId);
    if (trace_.tracingCurrentOpcode())
    {
      std::cout << "[scr]   flag id " << flagId << " (0x" << std::hex << flagId << std::dec
                << ") was " << (before ? 1 : 0) << "\n";
    }

    switch (opcode)
    {
    case 0x3E:
      state.FUN_002663a0_setEventFlag(flagId);
      break;
    case 0x3F:
      state.FUN_002663d8_clearEventFlag(flagId);
      break;
    case 0x40:
      state.FUN_00266418_toggleEventFlag(flagId);
      break;
    default:
      break;
    }

    if (opcode != 0x3D)
    {
      const bool after = state.FUN_00266368_eventFlag(flagId);
      if (after != before)
      {
        trace_.recordEventFlagChange(ScriptTrace::EventFlagChange{
            trace_.frame(), flagId, streamOffset_, after});
      }
    }
    return before ? 1u : 0u;
  }

  // 0x77..0x7C (FUN_00260360): three expressions -- an object selector, a
  // register index, and a value -- then a read-modify-write on that object's
  // register bank. 0x77 assigns; 0x78..0x7C are AND, OR, XOR, ADD, SUB.
  //
  // FUN_0025d6c0 does the object selection and FUN_0025c548 / FUN_0025c8f8 the
  // register access. The port models the banks directly; what a given register
  // index means to the rest of the engine is not yet known, so nothing outside
  // the script reads them back.
  std::uint32_t SceneCommandInterpreter::FUN_00260360_modify_object_register()
  {
    // Capture the opcode *before* evaluating any operand. An operand expression
    // can contain another statement opcode -- work reads (0x36) are the common
    // case -- and evaluating it overwrites currentOpcode_ / DAT_00355cd8. Every
    // original that branches on its own opcode saves it in its first instruction
    // for exactly this reason. Reading it afterwards made this handler fall
    // through its switch and silently do nothing.
    const std::uint16_t opcode = currentOpcode_;
    const std::size_t savedCurrent = currentEntity_;
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::uint32_t registerIndex = FUN_0025c258_evaluate();
    const std::uint32_t operand = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }

    // FUN_0025d6c0 selects the object the register writes go through. Index
    // 0x100 keeps whatever was current **when the opcode started** -- see
    // resolveEntityFrom; the original saves DAT_00355044 in its first
    // instruction for exactly this reason.
    std::size_t bank = SceneScriptState::kObjectRegisterBanks - 1;
    resolveEntityFrom(selector, savedCurrent);
    if (currentEntity_ < orphen::ported::entity::kEntitySlotCount)
    {
      bank = currentEntity_;
    }

    // The read-modify-write opcodes need the current value first, and every one
    // of them reads through FUN_0025c548 -- the same field, not a shadow copy.
    auto *entity = currentEntity_ < orphen::ported::entity::kEntitySlotCount && environment_.entityPool != nullptr
                       ? &environment_.entityPool->slot(currentEntity_)
                       : nullptr;

    std::uint32_t current = 0;
    const bool modelled = entity != nullptr &&
                          FUN_0025c548_read_object_register(*entity, registerIndex, current);
    if (!modelled)
    {
      current = environment_.state->objectRegister(bank, registerIndex);
    }

    std::uint32_t result = current;
    switch (opcode)
    {
    case 0x77: result = operand; break;
    case 0x78: result = current & operand; break;
    case 0x79: result = current | operand; break;
    case 0x7A: result = current ^ operand; break;
    case 0x7B: result = static_cast<std::uint32_t>(static_cast<std::int32_t>(current) + static_cast<std::int32_t>(operand)); break;
    case 0x7C: result = static_cast<std::uint32_t>(static_cast<std::int32_t>(current) - static_cast<std::int32_t>(operand)); break;
    default: return 0;
    }

    // Write to the entity field when the port models it, and to the side array
    // otherwise. The unmodelled case is counted rather than dropped quietly, so
    // --scr-report names the field a scene actually wanted.
    trace_.recordObjectRegisterAccess(registerIndex, true);
    trace_.recordObjectRegisterValue(
        registerIndex,
        currentEntity_ < orphen::ported::entity::kEntitySlotCount ? static_cast<std::int32_t>(currentEntity_) : -1,
        result);
    if (trace_.tracingCurrentOpcode())
    {
      // Which slot, which register and which value -- the three things the
      // opcode line alone does not say, and the only way to tell a hide from
      // a facing change without stepping a debugger.
      std::cout << "[scr]   reg 0x" << std::hex << registerIndex << " slot "
                << (currentEntity_ < orphen::ported::entity::kEntitySlotCount
                        ? static_cast<int>(currentEntity_)
                        : -1)
                << ": 0x" << current << " -> 0x" << result << std::dec << '\n';
    }
    if (entity == nullptr || !FUN_0025c8f8_write_object_register(*entity, registerIndex, result))
    {
      environment_.state->objectRegister(bank, registerIndex) = result;
      if (objectRegisterFieldName(registerIndex) != nullptr)
      {
        trace_.recordUnmodelledObjectRegister(registerIndex, entity == nullptr);
      }
    }
    // FUN_0025c8f8's case 0x21: the lead's step-down limit goes to every other
    // bound party member too.
    else if (registerIndex == 0x21 && currentEntity_ == 0)
    {
      const int leadClass = orphen::ported::entity::FUN_002298d0_character_class(entity->typeId00);
      for (int index = 0; index < static_cast<int>(SceneScriptState::kPartySlotCount); ++index)
      {
        const std::uint16_t member = environment_.state->DAT_00343692_partySlots[index];
        if (index != leadClass && member < orphen::ported::entity::kEntitySlotCount)
        {
          environment_.entityPool->slot(member).maxStepDown7c = entity->maxStepDown7c;
        }
      }
    }
    return result;
  }

  // 0x76 (FUN_00260318): the read half of the object register family -- select
  // an object, then return one of its registers. Ghidra types it void because
  // the value comes back from a tail call into FUN_0025c548 in $v0.
  std::uint32_t SceneCommandInterpreter::FUN_00260318_read_object_register()
  {
    const std::size_t savedCurrent = currentEntity_;
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::uint32_t registerIndex = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }

    std::size_t bank = SceneScriptState::kObjectRegisterBanks - 1;
    resolveEntityFrom(selector, savedCurrent);
    if (currentEntity_ < orphen::ported::entity::kEntitySlotCount)
    {
      bank = currentEntity_;
    }

    trace_.recordObjectRegisterAccess(registerIndex, false);
    if (currentEntity_ < orphen::ported::entity::kEntitySlotCount && environment_.entityPool != nullptr)
    {
      std::uint32_t value = 0;
      if (FUN_0025c548_read_object_register(environment_.entityPool->slot(currentEntity_), registerIndex, value))
      {
        trace_.recordObjectRegisterValue(registerIndex, static_cast<std::int32_t>(currentEntity_), value);
        return value;
      }
    }
    // An index with no case at all reads 0 in the original too, so only a real
    // gap -- a named field the port has not modelled -- counts against us.
    if (objectRegisterFieldName(registerIndex) != nullptr)
    {
      trace_.recordUnmodelledObjectRegister(registerIndex, currentEntity_ >= orphen::ported::entity::kEntitySlotCount);
    }
    return environment_.state->objectRegister(bank, registerIndex);
  }

  // 0x70 (FUN_00260038): the angle from an object to the lead player, in script
  // units. One expression operand selects the object; FUN_0023a480 is
  // atan2(leadZ - objectZ, leadX - objectX) and the result is scaled by
  // fGpffff8c84 (100000.0) and truncated, the same scale everything else on this
  // path uses.
  //
  // Header word 3 -- the interaction hook -- reaches this immediately, which is
  // how a party member turns to face you when you talk to it.
  std::uint32_t SceneCommandInterpreter::FUN_00260038_angle_to_lead()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    if (halted_ || environment_.entityPool == nullptr)
    {
      return 0;
    }

    const auto *object = resolveEntity(selector);
    if (object == nullptr)
    {
      return 0;
    }

    const auto &lead = environment_.entityPool->leadPlayer();
    const float angle = std::atan2(lead.positionZ24 - object->positionZ24,
                                   lead.positionX20 - object->positionX20);
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(angle * kScriptCoordinateScale));
  }

  // 0x71 (FUN_00260080): 0x70's distance. FUN_0023A418 is
  // sqrt(dx^2 + dz^2) over +0x20 / +0x24 -- height does not count -- scaled by
  // DAT_00352BF8, 100000. (Ghidra decompiles it to an empty function.)
  std::uint32_t SceneCommandInterpreter::FUN_00260080_distance_to_lead()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    if (halted_ || environment_.entityPool == nullptr)
    {
      return 0;
    }
    const auto *object = resolveEntity(selector);
    if (object == nullptr)
    {
      return 0;
    }
    const auto &lead = environment_.entityPool->leadPlayer();
    const float dx = object->positionX20 - lead.positionX20;
    const float dz = object->positionZ24 - lead.positionZ24;
    return static_cast<std::uint32_t>(
        static_cast<std::int32_t>(std::sqrt(dx * dx + dz * dz) * kScriptCoordinateScale));
  }

  // 0x6D (FUN_0025fd10): take away or give back player control. One signed byte
  // operand. This is the outcome s01_e024's mask-0x1 floor panel reaches, at
  // script offset 0x495 -- the panel takes control away, and whatever the panel
  // is for then runs with the player parked.
  //
  //   <= 0  lead into state 10 / animation 1 (the locked pose), plus, for
  //         operands below -2, a battle-party handoff this port has no model
  //         for, and for -1 / -2, the cinematic bars.
  //   == 1  release: FUN_00252d88 puts the lead back to idle, and the bars
  //         start coming down.
  //
  // The port drives the state write and the release. What it cannot yet do is
  // *hold* the lock: the lead's state table entry 10 (0x00254cf0) is not ported,
  // so OriginalPlayerController's update falls into the grounded state and
  // resets +0x60 to 0 on the very next frame. So the write lands and is
  // immediately undone. That is a missing state handler, not a missing opcode,
  // and it is reported as such rather than papered over.
  std::uint32_t SceneCommandInterpreter::FUN_0025fd10_set_player_lock()
  {
    const auto mode = static_cast<std::int8_t>(readU8());
    if (halted_ || environment_.entityPool == nullptr)
    {
      return 0;
    }

    auto &lead = environment_.entityPool->leadPlayer();
    auto &bandana = environment_.entityPool->slot(orphen::ported::entity::kBandanaSlot);

    // `DAT_0058C610`, `DAT_0058C614` and `DAT_0058C618` are not globals of their
    // own: 0x0058BEB0 + 4 * 0x1D8 is 0x0058C610, so they are **pool slot 4's**
    // +0x00, +0x04 and +0x08 -- the player's bandana. That is how this opcode
    // hides it, and nothing else in the scene does. Confirmed against a save
    // state taken during the close-up: slot 4 reads +0x04 = 0x4019 and
    // +0x08 = 0x0031, exactly the two bits set below.
    const bool leadIsPlayer =
        orphen::ported::entity::FUN_002298d0_character_class(lead.typeId00) == 0;
    const bool bandanaPresent = bandana.typeId00 > 0;

    // FUN_0025fd10's first statement, before any branch.
    lead.halfword08 = static_cast<std::uint16_t>(lead.halfword08 & 0xFFFEu);

    if (mode < 1)
    {
      orphen::ported::entity::FUN_00225bf0_set_state_and_animation(lead, 10, 1);
      if (mode < -2)
      {
        lead.halfword08 = static_cast<std::uint16_t>(lead.halfword08 | 1u);
        if (leadIsPlayer && bandanaPresent)
        {
          bandana.halfword04 = static_cast<std::uint16_t>(bandana.halfword04 | 0x4000u);
          bandana.halfword08 = static_cast<std::uint16_t>(bandana.halfword08 | 1u);
        }
      }
      else if (mode < 0)
      {
        // :21-28. iGpffffb0e4 and uGpffffbd8c are the cinematic bars: -1 slides
        // them in from nothing, -2 starts with them already closed. This is the
        // only thing in the executable that raises either, and it also moves
        // the subtitles clear of the bottom bar -- see FUN_00238a08:36-45,
        // which DialogueWindow::setMovieMode carries.
        //
        // cGpffffb6e4 is the field camera's "look" toggle, which the port's
        // FUN_00216aa0 does not model; the bars do not depend on it.
        if (environment_.DAT_00355054_letterbox != nullptr)
        {
          environment_.DAT_00355054_letterbox->FUN_0025fd10_open(mode == -2);
        }
      }
    }
    else if (mode == 1)
    {
      // FUN_00252d88: back to the idle state and animation. The original gates
      // both this and the bandana restore on the lead actually sitting in state
      // 10, so a release that arrives without a matching lock does nothing.
      if (lead.state60 == 10)
      {
        orphen::ported::entity::FUN_00225bf0_set_state_and_animation(lead, 0, 1);
        if (leadIsPlayer && bandanaPresent)
        {
          bandana.halfword04 = static_cast<std::uint16_t>(bandana.halfword04 & 0xBFFFu);
          bandana.halfword08 = static_cast<std::uint16_t>(bandana.halfword08 & 0xFFFEu);
        }
      }
      // :44-46, outside that gate: the bars come down whether or not the lead
      // was still locked.
      if (environment_.DAT_00355054_letterbox != nullptr)
      {
        environment_.DAT_00355054_letterbox->FUN_0025fd10_close();
      }
    }
    trace_.recordPlayerLock(mode);
    return 0;
  }

  // 0xE1 (FUN_00265000): put up the save prompt. No operands at all. This is
  // what s01_e024's mask-0x2 floor panel reaches, at script offset 0x4ce, and
  // what s03_e001 runs once its opening cutscene is over.
  //
  // The opcode table calls this "boot_party_for_battle", and that name is wrong.
  // Confirmed against the game: the mask-0x2 quad at (-6.00, -11.25) is the
  // *save point* -- standing on it brings up the save dialog. DAT_00354d2c is
  // the frame mode, and 0x10 is PTR_FUN_00318A88's save-prompt slot; see
  // ported/scene/save_prompt.h.
  //
  // Raises event flag 0x8EE -- FUN_002663A0, the setter; the port used to clear
  // it, and the prompt's handler reads it as "first frame, reset the cursor".
  // Then the mode, the lead into state 10 / animation 1, and every party member
  // whose type is 0x37 into state 1 / animation 0 with +0x62 = 8. Last,
  // FUN_002686A0: the pad latches and FUN_0023BAE8's action ring.
  std::uint32_t SceneCommandInterpreter::FUN_00265000_boot_party_for_battle()
  {
    if (halted_ || environment_.state == nullptr)
    {
      return 0;
    }

    environment_.state->FUN_002663a0_setEventFlag(orphen::ported::scene::kSavePromptOpenFlag);
    if (environment_.entityPool != nullptr)
    {
      auto &pool = *environment_.entityPool;
      orphen::ported::entity::FUN_00225bf0_set_state_and_animation(pool.leadPlayer(), 10, 1);
      // FUN_00265000:14-22, the seven slots at DAT_00343692 in order.
      for (std::size_t party = 0; party < SceneScriptState::kPartySlotCount; ++party)
      {
        const std::int16_t slot =
            static_cast<std::int16_t>(environment_.state->DAT_00343692_partySlots[party]);
        if (slot == 0 || slot >= 0x100)
        {
          continue;
        }
        auto &member = pool.slot(static_cast<std::size_t>(slot));
        if (member.typeId00 != 0x37)
        {
          continue;
        }
        orphen::ported::entity::FUN_00225bf0_set_state_and_animation(member, 1, 0);
        member.fadeRamp62 = 8;
      }
    }
    if (environment_.FUN_00265000_raise_save_prompt)
    {
      environment_.FUN_00265000_raise_save_prompt();
    }
    trace_.recordBattleBoot();
    return 0;
  }

  // 0x85 / 0x87 (FUN_00260c20): raise a dialogue/message event. Two expression
  // operands -- an event id and a three-bit colour selector -- which the handler
  // expands to a packed RGB, each channel 0x00 or 0xFF, before calling
  // FUN_0025d1c0(buffer, eventId, rgb). 0x85 uses buffer 1, 0x87 buffer 0.
  //
  // This is the second half of s01_e024's mask-0x1 floor panel: 0x6D parks the
  // player, then this raises the message. FUN_0025d1c0 is the same primitive the
  // chest-opening player state 0xC calls, so it is the engine's general "put
  // something on screen and wait" entry.
  //
  // The port has no dialogue system, so the request is recorded with its
  // operands and execution continues. Both operands are consumed exactly as the
  // original consumes them, which is what makes continuing safe.
  std::uint32_t SceneCommandInterpreter::FUN_00260c20_dispatch_rgb_event()
  {
    // See FUN_00260360: the opcode has to be read before any operand is
    // evaluated, because an operand expression can contain another opcode.
    const std::uint16_t fadeOpcode = currentOpcode_;
    const std::uint32_t fadeRate = FUN_0025c258_evaluate();
    const std::uint32_t colourSelector = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }

    const std::uint32_t red = (colourSelector & 1u) != 0 ? 0xFFu : 0u;
    const std::uint32_t green = (colourSelector & 2u) != 0 ? 0xFFu : 0u;
    const std::uint32_t blue = (colourSelector & 4u) != 0 ? 0xFFu : 0u;
    const std::uint32_t packedRgb = (green << 16) | (blue << 8) | red;

    const std::uint32_t bank = fadeOpcode == 0x85 ? 1u : 0u;
    if (environment_.DAT_00571dc0_screenFade != nullptr)
    {
      environment_.DAT_00571dc0_screenFade->FUN_0025d1c0_arm(bank != 0,
                                                             static_cast<std::uint16_t>(fadeRate),
                                                             packedRgb);
    }
    trace_.recordFadeArmed(bank, fadeRate, packedRgb);
    return 0;
  }

  // 0x86 (FUN_00260ca0): step the fullscreen fade and return whether it has
  // finished. A tail call into FUN_0025d238 with no operands. The scene's
  // transition branch spins on this until it reports done, so a port that
  // stubbed it would loop forever on the panel.
  std::uint32_t SceneCommandInterpreter::FUN_00260ca0_advance_fade()
  {
    if (halted_ || environment_.DAT_00571dc0_screenFade == nullptr)
    {
      return 0;
    }
    return environment_.DAT_00571dc0_screenFade->FUN_0025d238_step_fade_out(environment_.frameTicks)
               ? 1u
               : 0u;
  }

  // 0xC8 (FUN_00264448) and 0xC9 (FUN_00264470): the screen smear's alpha, and
  // for 0xC9 the five shorts that stretch, spin and shift the copy of the
  // previous frame FUN_00201a38 draws back over this one.
  //
  //   FUN_00264448:  DAT_00355661 = expr
  //   FUN_00264470:  DAT_00355661 = expr, then five more into
  //                  (&DAT_00343878)[0..4] -- offsetX, offsetY, scaleX,
  //                  scaleY, rotation
  //
  // Both take the *low byte* of the alpha expression: the original stores
  // through an `undefined1` and DAT_00355661 is one byte wide. The transform
  // shorts are stored through an `undefined2` array, so those keep 16 bits.
  //
  // 0xC8 is the one scripts drive per frame; s01_e012 snaps it to 0x7E and
  // then feeds it a 0x90/0x91/0x92 parameter ramp decaying to zero, which is
  // the fade out. 0xC9 is how a caller that wants a zoom or a spin rather than
  // a plain ghost sets the shape up first.
  std::uint32_t SceneCommandInterpreter::FUN_00264448_set_frame_feedback()
  {
    // Read before any operand: an operand expression can contain another
    // opcode and overwrite currentOpcode_.
    const bool withTransform = currentOpcode_ == 0xC9;

    const std::uint32_t alpha = FUN_0025c258_evaluate();
    std::int16_t transform[5] = {0, 0, 0, 0, 0};
    if (withTransform)
    {
      for (std::int16_t &value : transform)
      {
        value = static_cast<std::int16_t>(FUN_0025c258_evaluate());
      }
    }
    if (halted_ || environment_.DAT_00343878_frameFeedback == nullptr)
    {
      return 0;
    }

    const auto alphaByte = static_cast<std::uint8_t>(alpha & 0xFFu);
    if (withTransform)
    {
      environment_.DAT_00343878_frameFeedback->FUN_00264470_set_alpha_and_transform(
          alphaByte, transform[0], transform[1], transform[2], transform[3], transform[4]);
    }
    else
    {
      environment_.DAT_00343878_frameFeedback->FUN_00264448_set_alpha(alphaByte);
    }
    trace_.recordFrameFeedback(alphaByte, withTransform, transform);
    return 0;
  }

  // 0xBC (FUN_00263e30): give the party one of item `index`, capped at 99, and
  // return whether it still had room. This is how every spell is learned.
  std::uint32_t SceneCommandInterpreter::FUN_00263e30_give_item()
  {
    const std::uint32_t index = FUN_0025c258_evaluate();
    if (halted_ || index >= SceneScriptState::kItemCountTableSize)
    {
      return 0;
    }
    std::uint8_t &counter = environment_.state->DAT_003437b8_itemCounts[index];
    const std::uint8_t previous = counter;
    if (previous < 99)
    {
      counter = static_cast<std::uint8_t>(previous + 1);
    }
    return previous < 99 ? 1u : 0u;
  }

  // 0xBE (FUN_00263ee0): two expressions -- an index into PTR_FUN_0031e730 and
  // one argument -- then an indirect call through that table.
  //
  // Indices 1, 6, 9, 10 and 12 are modelled. 6 is s01_e012's storm, 243 calls
  // with argument 0; 1 is the camera submode setter s05_e018 uses for its
  // overhead view; 10 is the arrival a dozen start entries use to carry the
  // view through a door (s09_e014 from s09_e011), and 9 is its other half; 12
  // seeds the screen smear's ramp, in s14_e026 and s14_e031. The remaining
  // entries are read and recorded so --scr-report
  // names what a scene asked for rather than silently dropping it.
  std::uint32_t SceneCommandInterpreter::FUN_00263ee0_call_function_table_entry()
  {
    // Which index it is only becomes known after both operands are evaluated,
    // and evaluating them moves the stream -- so the offset the trace wants is
    // taken here and handed to recordOpcode directly. noteOpcode would read
    // streamOffset_ at the wrong end and move --scr-report's `first=`.
    const std::uint32_t entryOffset = streamOffset_ ? streamOffset_ - 1 : 0;
    const std::uint32_t index = FUN_0025c258_evaluate();
    const std::uint32_t argument = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    const bool modelled = index == 1 || index == 6 || index == 9 || index == 10 || index == 12;
    trace_.recordOpcode(0xBE, entryOffset,
                        modelled ? OpcodeSupport::Modelled : OpcodeSupport::OperandsOnly);
    if (index == 1 && environment_.FUN_00267288_set_camera_submode)
    {
      environment_.FUN_00267288_set_camera_submode(static_cast<std::uint8_t>(argument));
    }
    else if (index == 6)
    {
      FUN_002676d8_roll_sea_and_camera(environment_);
    }
    else if (index == 9 && environment_.FUN_002678d8_keep_view_angles)
    {
      environment_.FUN_002678d8_keep_view_angles();
    }
    else if (index == 10 && environment_.FUN_00267928_restore_view_angles)
    {
      environment_.FUN_00267928_restore_view_angles(static_cast<std::int32_t>(argument));
    }
    else if (index == 12 && environment_.DAT_00343878_frameFeedback != nullptr)
    {
      environment_.DAT_00343878_frameFeedback->seed_DAT_00354b88_currentAlpha(
          static_cast<std::int16_t>(argument));
    }
    return 0;
  }

  // 0xB9 / 0xBA (FUN_00263d10, FUN_00263d60): three expressions packed 0xRRGGBB
  // into one of two global colour registers, exactly like 0x96.
  void SceneCommandInterpreter::FUN_00263d10_set_global_color()
  {
    // Capture the opcode *before* evaluating any operand. An operand expression
    // can contain another statement opcode -- work reads (0x36) are the common
    // case -- and evaluating it overwrites currentOpcode_ / DAT_00355cd8. Every
    // original that branches on its own opcode saves it in its first instruction
    // for exactly this reason. Reading it afterwards made this handler fall
    // through its switch and silently do nothing.
    const std::uint16_t opcode = currentOpcode_;
    const std::uint32_t red = FUN_0025c258_evaluate();
    const std::uint32_t green = FUN_0025c258_evaluate();
    const std::uint32_t blue = FUN_0025c258_evaluate();
    const std::uint32_t packed = (red << 16) | (green << 8) | blue;
    if (opcode == 0xB9)
    {
      environment_.state->uGpffffb704_color1 = packed;
    }
    else
    {
      environment_.state->uGpffffb708_color2 = packed;
    }
  }

  // 0xBB (FUN_00263db0): a near and far fade radius, on the same 100000 scale as
  // world coordinates. The original warns when the near radius is under 2.0.
  void SceneCommandInterpreter::FUN_00263db0_set_fade_radius_pair()
  {
    const float nearRadius =
        static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    const float farRadius =
        static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    environment_.state->fGpffffb70c_fadeNear = nearRadius;
    environment_.state->fGpffffb710_fadeFar = farRadius;
  }

  // 0xB8 (FUN_00263cb8): camera follow distance, on the same 100000 scale as
  // world coordinates. The original also derives fGpffffb6bc as distance - 5.
  // Recorded only: the ported field camera owns its own distance and taking a
  // script value into it without the rest of the script camera would be worse
  // than leaving it alone.
  void SceneCommandInterpreter::FUN_00263cb8_set_camera_distance()
  {
    const float distance =
        static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    environment_.state->DAT_0032538c_cameraDistance = distance;
  }

  // 0x45 (FUN_0025dfc8): one expression into FUN_00217e18, which drops an
  // installed script camera. A non-zero argument restores the saved pose; zero
  // instead seeds DAT_0058c0ea with 0x1e, a countdown the port does not carry.
  //
  // Both branches are inside `if (cGpffffb6e1 != 0)`, so this does nothing at
  // all unless a script camera is actually installed -- which is why s01_e012's
  // per-frame entry can reach it on frame 2 without a camera ever having been
  // set up.
  std::uint32_t SceneCommandInterpreter::FUN_0025dfc8_release_camera()
  {
    const std::uint32_t restore = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    if (environment_.FUN_00217e18_release_camera)
    {
      environment_.FUN_00217e18_release_camera(restore != 0);
    }
    return 0;
  }

  // 0x46 (FUN_0025dff0): the cut, as opposed to 0x41/0x43's move. Six
  // expressions -- an eye triplet then a look-at triplet -- each divided by
  // fGpffff8c04 and handed straight to FUN_00217d70.
  //
  // The original writes the six through the PS2 scratchpad (`DAT_70000000`,
  // bumped by 8 quadwords and put back), which is allocation, not meaning: the
  // two triplets are 0xC apart and go out as `FUN_00217d70(p[0], p[1], p[2],
  // p[3], p[4], p[5])`.
  //
  // fGpffff8c04 is a *different* global from fGpffff8c00, which 0x43 divides by,
  // and both hold 100000.0 in the retail ELF -- as do fGpffff8bfc, fGpffff8c08
  // and the two the object registers use. Same reading as
  // `object_registers.h`'s note: separate globals, one value, so
  // kScriptCoordinateScale covers them all.
  //
  // s14_e045 uses it at 0x3718 to place its opening shot, and because
  // FUN_00217d70 only installs when nothing else has the camera, that shot
  // survives until an 0x45 gives it back.
  std::uint32_t SceneCommandInterpreter::FUN_0025dff0_set_manual_camera()
  {
    float component[6]{};
    for (float &value : component)
    {
      value = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) /
              kScriptCoordinateScale;
    }
    if (halted_)
    {
      return 0;
    }
    if (environment_.FUN_00217d70_set_manual_camera)
    {
      environment_.FUN_00217d70_set_manual_camera({component[0], component[1], component[2]},
                                                  {component[3], component[4], component[5]});
    }
    return 0;
  }

  // 0xB7 (FUN_00263c58): three expressions, then select and write two fields.
  //
  // The original evaluates all three into one 12-byte stack block *before* it
  // selects, and the selector is the first of them; FUN_0025d6c0's 0x100 case
  // restores the selection that was current on entry, which is what the saved
  // iGpffffb0d4 is for. The port's resolveEntity already has that rule.
  //
  // +0x130 is the party/party-slot short the chest cutscene's item path also
  // uses, and +0x198 is the same word opcode 0x51 fills with an event flag id
  // for a treasure chest. s01_e012's init writes both on five cast members.
  void SceneCommandInterpreter::FUN_00263c58_set_entity_short_and_word()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::uint32_t shortValue = FUN_0025c258_evaluate();
    const std::uint32_t wordValue = FUN_0025c258_evaluate();
    if (halted_)
    {
      return;
    }

    orphen::ported::entity::OriginalEntity *entity = resolveEntity(selector);
    if (entity == nullptr)
    {
      return;
    }
    entity->recordId130 = static_cast<std::int16_t>(shortValue);
    entity->eventFlagId198 = wordValue;
  }

  // 0xB1 (FUN_00263878): selector and bone. FUN_0020d9c8 drops the bone's
  // override flag at +0x168, and +0x08 bit 0x10 makes the next pose sample snap
  // to the animation instead of easing out of the override.
  void SceneCommandInterpreter::FUN_00263878_clear_bone_override()
  {
    const std::size_t savedCurrent = currentEntity_;
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::uint32_t bone = FUN_0025c258_evaluate();
    if (halted_)
    {
      return;
    }
    orphen::ported::entity::OriginalEntity *entity = resolveEntityFrom(selector, savedCurrent);
    if (entity == nullptr || currentEntity_ >= orphen::ported::entity::kEntitySlotCount)
    {
      return;
    }
    if (environment_.FUN_0020d9c8_clear_bone_override)
    {
      environment_.FUN_0020d9c8_clear_bone_override(currentEntity_, bone);
    }
    entity->halfword08 = static_cast<std::uint16_t>(entity->halfword08 | 0x0010u);
  }

  // 0xB2..0xB4 share one shape: sample the bone's pose at frame 0 of +0xA0 into
  // a zeroed seven-float buffer, overwrite some fields with script values over
  // 100000.0, and install it through FUN_0020d8c0 with a duration of 0 -- held
  // until 0xB1 clears it. The zeroing matters: when FUN_0020da68 bails (no
  // model, no animation) the override carries a scale of 0.
  void SceneCommandInterpreter::setBonePoseFields(std::uint32_t selector,
                                                  std::size_t savedCurrent,
                                                  std::uint32_t bone,
                                                  std::size_t firstField,
                                                  std::span<const std::int32_t> values,
                                                  float scale)
  {
    orphen::ported::entity::OriginalEntity *entity = resolveEntityFrom(selector, savedCurrent);
    if (entity == nullptr || currentEntity_ >= orphen::ported::entity::kEntitySlotCount ||
        !environment_.FUN_0020d8c0_set_bone_override)
    {
      return;
    }
    std::array<float, 7> pose{};
    if (environment_.FUN_0020da68_sample_bone_pose)
    {
      if (const auto sampled =
              environment_.FUN_0020da68_sample_bone_pose(currentEntity_, bone, entity->animationA0))
      {
        pose = *sampled;
      }
    }
    for (std::size_t index = 0; index < values.size(); ++index)
    {
      // The original's buffer is eight floats on the stack; field 7 is written
      // and never passed on, so dropping it here is the same outcome.
      if (firstField + index < pose.size())
      {
        pose[firstField + index] = static_cast<float>(values[index]) / scale;
      }
    }
    environment_.FUN_0020d8c0_set_bone_override(currentEntity_, bone, pose, 0);
  }

  // 0xB2 (FUN_002638d8): selector, bone, scale. fGpffff8d34 is 100000.0.
  void SceneCommandInterpreter::FUN_002638d8_set_bone_scale()
  {
    const std::size_t savedCurrent = currentEntity_;
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::uint32_t bone = FUN_0025c258_evaluate();
    const std::int32_t value = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_)
    {
      return;
    }
    setBonePoseFields(selector, savedCurrent, bone, 6, std::span<const std::int32_t>(&value, 1),
                      100000.0f);
  }

  // 0xB3 (FUN_00263978): selector, bone, then translation x, y, z.
  // fGpffff8d38 is 100000.0.
  void SceneCommandInterpreter::FUN_00263978_set_bone_translation()
  {
    const std::size_t savedCurrent = currentEntity_;
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::uint32_t bone = FUN_0025c258_evaluate();
    std::array<std::int32_t, 3> values{};
    for (auto &value : values)
    {
      value = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    }
    if (halted_)
    {
      return;
    }
    setBonePoseFields(selector, savedCurrent, bone, 3, values, 100000.0f);
  }

  // 0xB4 (FUN_00263a58): selector, bone, an inline field byte, then the value.
  // Fields 0..2 are rotation in radians, 3..5 translation, 6 scale.
  // fGpffff8d3c is 100000.0.
  void SceneCommandInterpreter::FUN_00263a58_set_bone_pose_field()
  {
    const std::size_t savedCurrent = currentEntity_;
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::uint32_t bone = FUN_0025c258_evaluate();
    const std::uint8_t field = readU8();
    const std::int32_t value = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_)
    {
      return;
    }
    setBonePoseFields(selector, savedCurrent, bone, field, std::span<const std::int32_t>(&value, 1),
                      100000.0f);
  }

  // 0x149 (FUN_00265790): one expression, low byte to DAT_00355656.
  //
  // Nothing in the retail executable reads it back -- FUN_0022a418 zeroes it at
  // scene load and this is the only other writer -- so the store *is* the whole
  // behaviour. It is kept rather than skipped because the value is scene state a
  // later slice may find a consumer for, and because storing it costs nothing.
  std::uint32_t SceneCommandInterpreter::FUN_00265790_set_global_byte()
  {
    const std::uint32_t value = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    environment_.state->DAT_00355656_sceneByte = static_cast<std::uint8_t>(value);
    return 0;
  }

  // 0x63 (FUN_0025f5d8): attach one entity to another, and place it.
  //
  // The analyzed file calls this "tracking", which undersells it. The two
  // fields it writes are +0x192 and +0x194 -- the bone-attachment pair
  // FUN_0020cdc0 branches on, the same one the player's bandana rides. So this
  // is the script's way of parenting a prop to a character: a lantern to a
  // hand, a hat to a head.
  //
  // Seven expressions, in the original's stack order:
  //   0  tracker selector   -- who is attached *to* (0x100 keeps the selection)
  //   1  bone byte          -- lands at +0x194; negative means position-only
  //   2  target selector    -- who gets attached (0x100 means the current one)
  //   3  animation id       -- lands at +0xA0
  //   4,5,6  x, y, z        -- scaled by DAT_00352bd8, which is 100000.0
  //
  // The subtlety worth spelling out: `written` is the *target*, but +0x192 is
  // filled from FUN_0025f120 -- the index of whatever is selected at that
  // moment, which the branch above has just pointed at the tracker. So the
  // selector order reads backwards from the assignment order, and getting it
  // the wrong way round parents the character to the prop.
  void SceneCommandInterpreter::FUN_0025f5d8_attach_and_place_entity()
  {
    const std::size_t savedEntity = currentEntity_;

    const std::uint32_t trackerSelector = FUN_0025c258_evaluate();
    const std::uint32_t boneByte = FUN_0025c258_evaluate();
    const std::uint32_t targetSelector = FUN_0025c258_evaluate();
    const std::uint32_t animation = FUN_0025c258_evaluate();
    const float x = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    const float y = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    const float z = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    if (halted_)
    {
      return;
    }

    constexpr std::uint32_t kKeepSelection = orphen::ported::entity::kCurrentEntityIndex;
    std::size_t writtenSlot = orphen::ported::entity::kEntitySlotCount;

    if (trackerSelector == kKeepSelection)
    {
      if (targetSelector == kKeepSelection)
      {
        // Both sides say "whatever is selected"; the original restores the
        // selection and returns without writing anything.
        currentEntity_ = savedEntity;
        return;
      }
      writtenSlot = targetSelector;
      currentEntity_ = savedEntity;
    }
    else
    {
      writtenSlot = (targetSelector == kKeepSelection) ? savedEntity : targetSelector;
      currentEntity_ = trackerSelector;
    }

    if (environment_.entityPool == nullptr ||
        writtenSlot >= orphen::ported::entity::kEntitySlotCount)
    {
      return;
    }
    auto &written = environment_.entityPool->slot(writtenSlot);

    written.animationA0 = static_cast<std::uint16_t>(animation);
    // FUN_0025f120 reads the selection the branch above just set.
    written.parentSlot192 = static_cast<std::int16_t>(
        currentEntity_ < orphen::ported::entity::kEntitySlotCount
            ? static_cast<std::int32_t>(currentEntity_)
            : static_cast<std::int32_t>(kKeepSelection));
    written.attachBone194 = static_cast<std::int8_t>(boneByte);

    // FUN_002662e0, the same writer opcodes 0x54/0x55 use.
    written.positionX20 = x;
    written.positionZ24 = y;
    written.positionY28 = z;
    written.groundHeight4c = z;
  }

  // 0x66 (FUN_0025f950): turn an entity into a script-driven NPC.
  //
  // One expression (the selector) and then an *inline* u32 id -- not an
  // expression, so the operand widths differ and the order matters.
  //
  // Type 0x38 is the shape the choreography opcodes (0xE9..0xF5) drive. The
  // conversion stashes the entity's real type at +0x1CE so the class lookup can
  // still find it, parks the id at +0x130, raises +0x02 bit 0x4000 -- the same
  // bit the chest cutscene's item entity needs to keep the type dispatcher off
  // it -- and clears the whole NPC scratch block so the first movement opcode
  // starts from a known state.
  //
  // The original treats an already-0x37 entity as fatal. The port reports it and
  // carries on: a hard stop here would take the whole scene down over one actor.
  void SceneCommandInterpreter::FUN_0025f950_convert_to_npc()
  {
    const std::size_t savedEntity = currentEntity_;
    const std::uint32_t selector = FUN_0025c258_evaluate();
    if (halted_)
    {
      return;
    }
    const std::uint32_t recordId = FUN_0025c1d0_readStreamU32();
    if (halted_)
    {
      return;
    }

    orphen::ported::entity::OriginalEntity *entity =
        (selector == orphen::ported::entity::kCurrentEntityIndex)
            ? (savedEntity < orphen::ported::entity::kEntitySlotCount
                   ? &environment_.entityPool->slot(savedEntity)
                   : nullptr)
            : resolveEntity(selector);
    if (entity == nullptr)
    {
      return;
    }
    if (selector == orphen::ported::entity::kCurrentEntityIndex)
    {
      currentEntity_ = savedEntity;
    }

    entity->descriptorFlags02 |= 0x4000u;
    entity->recordId130 = static_cast<std::int16_t>(recordId);
    if (entity->typeId00 != 0x38)
    {
      entity->originalType1ce = entity->typeId00;
    }

    entity->stepCounter1bc = 0;
    entity->lastMoveOpcode1be = 0;
    entity->attackChance1c0 = 0; // +0x1C0, shared with the enemy reading
    entity->alertState1c4 = 0;   // +0x1C4
    entity->repathTimer1c6 = 0;  // +0x1C6
    entity->enemyFlags1c8 = 0;   // +0x1C8
    entity->npcWord1ca = 0;
    entity->interactPulse1cc = 0;
    entity->typeId00 = 0x38;
  }

  // 0xB0 (FUN_00263630): hand control to another character.
  //
  // One expression, the entity selector. The lead player is not a role the
  // engine can point at someone else -- it *is* pool slot 0 -- so taking
  // control of Sephy means trading the two slots' contents outright:
  //
  //   FUN_00265ec0(slot 4);                       // the bandana goes first
  //   FUN_00267da0(stack, lead, 0x1d8);
  //   FUN_00267da0(lead, selected, 0x1d8);
  //   FUN_00267da0(selected, stack, 0x1d8);
  //
  // and then patching both halves so each behaves as what it now is:
  //
  //   selected (the old lead)          lead (the new one)
  //   +0x02 = 0x4004                   +0x02 = 1
  //   +0x04 = (| 0x80) & 0xDFEE        +0x04 = (| 0x3000) & 0xFFEE
  //   +0x08 = (| 0x12) & 0xFFFB        +0x08 |= 0x14
  //   +0xA0 = 1                        +0x74..+0x83 = selected's, i.e. the
  //   +0x60 = 0 (class < 7 only)       old lead's own terrain masks, step-down
  //                                    and slope limit: those stay with the slot
  //
  // The party roster follows: the new lead's record +0x0A (DAT_00343692) goes
  // to 0 and its flag 0x501 + class is **set**; the displaced one's goes to
  // 0x100 and its flag is **cleared**. FUN_002663a0 sets and FUN_002663d8
  // clears -- analyzed/ops/0xB0 had them the other way round.
  //
  // The early-out is a *type* comparison, not a pointer one:
  //
  //   0x2636a8  lh v1, -0x4150(0x590000)   ; lead +0x00
  //   0x2636b0  lh a0, 0x0(a1)             ; selected +0x00
  //   0x2636b4  bne a0, v1, ...
  //
  // so selecting another entity of the lead's own type is also refused.
  //
  // The last three calls are FUN_00251e40 on the lead, FUN_00251e40 on the
  // selected entity and FUN_00251dc0 on the lead. The first two rebuild the
  // bandana on whichever of them is Orphen -- which after a swap away from him
  // is the selected slot -- and the third loads the new lead's hit points,
  // attack and defence from its party record.
  std::uint32_t SceneCommandInterpreter::FUN_00263630_swap_lead_with_selected()
  {
    const std::size_t savedEntity = currentEntity_;
    const std::uint32_t selector = FUN_0025c258_evaluate();
    if (halted_ || environment_.entityPool == nullptr || environment_.state == nullptr)
    {
      return 0;
    }
    orphen::ported::entity::OriginalEntity *resolved = resolveEntityFrom(selector, savedEntity);
    if (resolved == nullptr || currentEntity_ >= orphen::ported::entity::kEntitySlotCount)
    {
      return 0;
    }
    const std::size_t selectedSlot = currentEntity_;
    auto &pool = *environment_.entityPool;
    auto &state = *environment_.state;

    // A script-driven NPC (opcode 0x66) gets its real type back first.
    if (resolved->typeId00 == 0x38)
    {
      resolved->typeId00 = resolved->originalType1ce;
    }
    if (orphen::ported::entity::FUN_002298d0_character_class(resolved->typeId00) > 6)
    {
      // FUN_0026bfc0(0x34d280): an assert that prints and carries on.
      std::cerr << "[scr] 0xB0: selected slot " << selectedSlot << " type 0x" << std::hex
                << resolved->typeId00 << std::dec << " is not a party character\n";
    }
    if (resolved->typeId00 == pool.leadPlayer().typeId00)
    {
      return 0;
    }

    if (environment_.FUN_00265ec0_destroy_entity)
    {
      environment_.FUN_00265ec0_destroy_entity(orphen::ported::entity::kBandanaSlot);
    }
    pool.swapSlots(0, selectedSlot);

    auto &lead = pool.leadPlayer();
    auto &selected = pool.slot(selectedSlot);

    selected.descriptorFlags02 = 0x4004;
    selected.halfword08 = static_cast<std::uint16_t>((selected.halfword08 | 0x12u) & 0xFFFBu);
    selected.halfword04 = static_cast<std::uint16_t>((selected.halfword04 | 0x80u) & 0xDFEEu);
    selected.animationA0 = 1;
    lead.rejectTerrainMask74 = selected.rejectTerrainMask74;
    lead.requiredTerrainMask78 = selected.requiredTerrainMask78;
    lead.maxStepDown7c = selected.maxStepDown7c;
    lead.slopeLimit80 = selected.slopeLimit80;
    lead.halfword04 = static_cast<std::uint16_t>((lead.halfword04 | 0x3000u) & 0xFFEEu);
    lead.halfword08 = static_cast<std::uint16_t>(lead.halfword08 | 0x14u);
    lead.descriptorFlags02 = 1;

    // The roster. An out-of-range class indexes past the seven records in the
    // original; the port refuses, the same way 0xAF does.
    const int leadClass = orphen::ported::entity::FUN_002298d0_character_class(lead.typeId00);
    if (leadClass < static_cast<int>(SceneScriptState::kPartySlotCount))
    {
      state.DAT_00343692_partySlots[leadClass] = 0;
      state.FUN_002663a0_setEventFlag(static_cast<std::uint32_t>(leadClass) + 0x501);
    }
    const int selectedClass = orphen::ported::entity::FUN_002298d0_character_class(selected.typeId00);
    if (selectedClass < 7)
    {
      state.DAT_00343692_partySlots[selectedClass] = 0x100;
      selected.state60 = 0;
      state.FUN_002663d8_clearEventFlag(static_cast<std::uint32_t>(selectedClass) + 0x501);
    }

    // Party slot 6 is type 0x16, which keeps a pointer to the class 1 member
    // (type 3) at +0x19C. `lhu` then `sltiu 0x100`, so 0x100 and the 0xFFFF
    // sentinel both skip.
    const std::uint16_t escortSlot = state.DAT_00343692_partySlots[6];
    if (state.FUN_00266368_eventFlag(0x507) && escortSlot < 0x100)
    {
      auto &escort = pool.slot(escortSlot);
      if (orphen::ported::entity::FUN_002298d0_character_class(lead.typeId00) == 1)
      {
        escort.class1Slot19c = 0;
      }
      else if (orphen::ported::entity::FUN_002298d0_character_class(selected.typeId00) == 1)
      {
        escort.class1Slot19c = static_cast<std::int16_t>(selectedSlot);
      }
    }

    if (environment_.FUN_00251e40_attach_bandana)
    {
      environment_.FUN_00251e40_attach_bandana(0);
      environment_.FUN_00251e40_attach_bandana(selectedSlot);
    }
    state.FUN_00251dc0_load_player_stats(lead);
    return 1;
  }

  // 0x44 (FUN_0025dd60, shared with 0x42): advance the scripted camera move.
  //
  // One expression, the duration in frames. Returns 1 once elapsed has reached
  // it and 0 while it is still running, so a script slot polls this every frame
  // and branches on the answer -- which is how a camera move "waits" in a VM
  // with no yield.
  //
  // The elapsed accumulator is in *ticks* and the comparison shifts it down by
  // five to frames, so `duration << 5` is the same units. Both branches hand
  // FUN_00218158 the frame count and the duration; the disassembly at 0x25dd78
  // shows a1 loaded from the duration slot and never clobbered, which is the
  // argument Ghidra drops.
  //
  // The two opcodes differ only in which interpolator they call, and
  // FUN_0025dd60 picks with `sVar1 = sGpffffbd68` -- captured in its *first*
  // instruction, before FUN_0025c258 evaluates the duration, because an operand
  // expression can contain another opcode. 0x42 calls FUN_00217f38, which is
  // FUN_00218158 minus the FUN_00266988 roll/zoom sample and its two publishes,
  // so a 0x42 move leaves the projection alone.
  std::uint32_t SceneCommandInterpreter::FUN_0025dd60_step_camera_path()
  {
    const std::uint16_t opcode = currentOpcode_;
    const std::uint32_t durationFrames = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }

    auto &state = *environment_.state;
    if (state.uGpffffbd78_pathElapsed >= (durationFrames << 5))
    {
      return 1;
    }

    const auto &step = opcode == 0x42 ? environment_.FUN_00217f38_step_camera_path
                                      : environment_.FUN_00218158_step_camera_path;
    if (step)
    {
      step(static_cast<int>(state.uGpffffbd78_pathElapsed >> 5), static_cast<int>(durationFrames));
    }
    state.uGpffffbd78_pathElapsed += environment_.frameTicks;
    return 0;
  }

  // 0x8E (FUN_002610a8): **leave for another scene.** One expression.
  //
  //   FUN_00267da0(0x31e668, 0x58bed0, 0xc);   // the lead's +0x20..+0x28
  //   DAT_003551f8 = param;
  //   DAT_003551ec = 0x20001;
  //
  // `0x58bed0` is pool slot 0's position, so the copy records where the lead
  // stood when it left, and the two globals name the destination. **Nothing
  // loads here.** `DAT_003551ec` is a request the frame loop spends:
  // FUN_002239c8:22 tests it at the top of the next frame and runs FUN_0022a418
  // if it is set, which is what makes the load happen after the current frame's
  // scripts have finished rather than underneath them.
  //
  // FUN_0022a418:49 reads bit `0x20000` as "this is a group-0xE scene", which
  // sets `DAT_003555d3` and makes `DAT_003551f8` -- not `DAT_003551f0` -- the
  // index. Bit 0 asks for the lead to be placed at `DAT_00325340`, the spawn
  // FUN_0025b600 takes out of the arriving scene's own script header. So
  // `0x20001` means "group 0xE, entry `param`, spawn where that scene says".
  //
  // It is the last statement of `s01_e012`'s doorway cutscene, at `0xab41`, in
  // subproc `0x1187` (body `0xaafc`). That body opens by spinning on `0x86`
  // until the fullscreen fade has bottomed out, then releases the player
  // (`0x6D 1`), drops the camera, sets flag `0x523` -- the one-shot that stops
  // the doorway arming a second time -- and asks to leave for group 0xE entry
  // 1, which is `s14_e001`.
  std::uint32_t SceneCommandInterpreter::FUN_002610a8_request_scene_change()
  {
    const std::int32_t destination = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_)
    {
      return 0;
    }
    trace_.recordSceneChange(destination);
    if (environment_.FUN_002610a8_request_scene_change)
    {
      environment_.FUN_002610a8_request_scene_change(destination);
    }
    return 0;
  }

  // 0x13F (FUN_002604a8): publish a type-0x28 rig's two child entities into two
  // work slots. Three expressions -- the selector and the two work indices.
  //
  //   FUN_0025d6c0(sel, cur);
  //   if (*cur == 0x28) {
  //     cur[+0x94] = 0;  FUN_002d2f40(cur);
  //     work[e1] = poolIndexOf(cur[+0x19C]);
  //     work[e2] = poolIndexOf(cur[+0x198]);
  //   } else FUN_0026bfc0("...");          // an assert, not a fallback
  //
  // (The `* -0x5f75270d >> 3` is the compiler's divide by the 0x1D8 slot
  // stride.) `FUN_002d2f40` is what fills those two fields: it allocates types
  // `0x27`, `0x26` and `0x19` through FUN_00265e28 and hangs them off each other
  // by bone role -- `0x26` on this entity's role-1 bone, then `0x19` on the
  // `0x26`'s role-2 bone with the index *negated* (FUN_0020cdc0's middle,
  // non-rigid branch) and `0x27` on its role-1 -- parking the three at `+0x198`,
  // `+0x19C` and `+0x1A0`.
  //
  // Note the `cur[+0x94] = 0` in front of the call: the opcode *forces* a
  // rebuild rather than reusing whatever the actor loop already made.
  //
  // The else branch is FUN_0026bfc0, an assert, not a fallback -- so a selector
  // that is not a type 0x28 leaves both work slots alone, which is what the port
  // does too.
  std::uint32_t SceneCommandInterpreter::FUN_002604a8_publish_rig_children()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::uint32_t bodySlotIndex = FUN_0025c258_evaluate();
    const std::uint32_t headSlotIndex = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    auto *entity = resolveEntity(selector);
    if (entity == nullptr || entity->typeId00 != 0x28 ||
        !environment_.FUN_002d2f40_build_closeup_rig)
    {
      return 0;
    }

    entity->spawnParam94 = 0;
    const auto rig = environment_.FUN_002d2f40_build_closeup_rig(currentEntity_);
    if (!rig.has_value())
    {
      return 0;
    }
    // work[e1] takes +0x19C (the 0x26 body) and work[e2] takes +0x198 (the 0x27
    // head) -- the order the original writes them in, which is not the order it
    // reads the two operands.
    if (bodySlotIndex < SceneScriptState::kWorkWordCount)
    {
      environment_.state->DAT_00355060_work[bodySlotIndex] = static_cast<std::uint32_t>(rig->first);
    }
    if (headSlotIndex < SceneScriptState::kWorkWordCount)
    {
      environment_.state->DAT_00355060_work[headSlotIndex] = static_cast<std::uint32_t>(rig->second);
    }
    return 0;
  }

  // 0x56 (FUN_0025efa8): set an entity's size. Two expressions -- selector, then
  // the scale as an integer over fGpffff8c44 = 100000.0, the same divisor every
  // other coordinate operand uses.
  //
  // The work is FUN_00229ef0, and it re-derives the collision box from the
  // *descriptor* rather than scaling whatever is currently there, so repeated
  // calls do not compound:
  //
  //   desc = FUN_00229980(entity, entity->type, 0);
  //   +0x14C = +0x150 = scale;
  //   +0x11C = +0x54  = scale * desc[+0x08];        // radius
  //   +0x120 = +0x58  = scale * desc[+0x0C];        // height
  //   +0x140 = (scale * desc[+0x08]) * 1.5 + 0.3;   // fGpffff8564
  //   +0x144 = -0.2;                                 // uGpffff856c
  //   +0x148 = (scale * desc[+0x0C]) * 1.1 + 0.2;   // fGpffff8560 / fGpffff8568
  //
  // +0x140/+0x144/+0x148 are the draw cull box: FUN_0020c810:48 takes
  // `max(+0x144, +0x140)` and tests it against the view bounds. The port does no
  // entity culling, so those three are computed nowhere and named here instead
  // of being invented into a field nothing reads.
  //
  // s01_e012's doorway scene halts here without it -- subproc 4192 (`0xa03c`)
  // reaches `0x56` at `0xa10a` on its first frame, so the whole of stream
  // `0xd780` never starts.
  std::uint32_t SceneCommandInterpreter::FUN_0025efa8_set_entity_scale()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::int32_t rawScale = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_)
    {
      return 0;
    }
    auto *entity = resolveEntity(selector);
    if (entity == nullptr)
    {
      return 0;
    }

    const float scale = static_cast<float>(rawScale) / kScriptCoordinateScale;
    entity->scale14c = scale;
    entity->scaleZ150 = scale;
    entity->drawReachWritten = false;

    // FUN_00229980 on the entity's *effective* type -- a 0x66-converted actor
    // keeps its real one at +0x1CE, which is the type its descriptor is under.
    if (environment_.descriptors != nullptr)
    {
      const auto descriptor = environment_.descriptors->FUN_00229980_resolve(
          static_cast<std::uint32_t>(entity->effectiveTypeId()));
      if (descriptor.has_value())
      {
        entity->radius54 = scale * descriptor->radius0x08;
        entity->height58 = scale * descriptor->height0x0c;
      }
    }
    return 0;
  }

  // 0x57 (FUN_0025f010): how far an entity counts as reaching when it is tested
  // for being on screen, apart from how big it is. Three expressions: the
  // selector, a factor on its size, and a floor. A factor of 0 puts the size
  // back to 1.0 instead (FUN_00229EF0). +0x148, the height, is written too, but
  // the test does not read it.
  std::uint32_t SceneCommandInterpreter::FUN_0025f010_set_draw_reach()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const auto rawFactor = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    const auto rawFloor = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_)
    {
      return 0;
    }
    auto *entity = resolveEntity(selector);
    if (entity == nullptr)
    {
      return 0;
    }
    if (rawFactor == 0)
    {
      orphen::ported::entity::FUN_00229ef0_set_scale(*entity, 1.0f, environment_.descriptors);
      return 0;
    }
    constexpr float kFGpffff8c4c_reachMargin = 0.30000001192092896f;
    entity->drawReachWritten = true;
    entity->drawReach140 =
        entity->radius54 * (static_cast<float>(rawFactor) / kScriptCoordinateScale) + kFGpffff8c4c_reachMargin;
    entity->drawReach144 = static_cast<float>(rawFloor) / kScriptCoordinateScale;
    return 0;
  }

  // 0x64 (FUN_0025f700): **detach an entity from the bone it is riding**, baking
  // its world position first. One expression, the entity selector.
  //
  //   FUN_0025d6c0(sel, DAT_00355044);          // select
  //   sVar1 = cur[+0x192];                       // parent slot
  //   if (sVar1 >= 0) {
  //     if ((char)cur[+0x194] >= 0) {            // and a real bone
  //       FUN_0020dc88(&pool[sVar1], cur[+0x194], cur + 0x20, out);
  //       memcpy(cur + 0x20, out, 12);           // local -> world, in place
  //       cur[+0x4C] = FUN_00227798(cur[+0x20], cur[+0x24], cur[+0x28]);
  //     }
  //     cur[+0x192] = 0xFFFF;                    // detached
  //   }
  //
  // The bake matters because an attached entity's +0x20..+0x28 is a *bone-local*
  // offset, not a world position -- FUN_0020cdc0 branches on +0x192 for exactly
  // that reason. Clearing +0x192 without resolving it first drops the object at
  // whatever small offset it was carrying, next to the world origin.
  //
  // s01_e012 uses it at the end of subproc 3507 (`0x8ebf`), the doorway scene:
  // the body raises work[2]'s +0x28 by 0.08 a frame until it passes 3.0, then
  // hands the object over with this and retires. The rise is written with 0x54
  // from the entity's own 0x53 reads, so it is climbing in bone space until the
  // frame it is let go.
  std::uint32_t SceneCommandInterpreter::FUN_0025f700_detach_from_bone()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    auto *entity = resolveEntity(selector);
    if (entity == nullptr || entity->parentSlot192 < 0)
    {
      return 0;
    }

    // `-1 < *(char *)(cur + 0x194)`: a negative bone is the attached-but-not-
    // rigid case FUN_0020cdc0's middle branch handles, and it is not baked.
    if (entity->attachBone194 >= 0 && environment_.FUN_0020dc88_bone_point)
    {
      const auto world = environment_.FUN_0020dc88_bone_point(
          static_cast<std::size_t>(entity->parentSlot192),
          static_cast<int>(entity->attachBone194),
          orphen::ported::psm2::Vec3{entity->positionX20, entity->positionZ24, entity->positionY28});
      if (world.has_value())
      {
        entity->positionX20 = world->x;
        entity->positionZ24 = world->y;
        entity->positionY28 = world->z;
      }

      // FUN_00227798 with the same z in both body slots, which is the hook's
      // shape already. The original stores the answer unconditionally; a miss
      // there is the 128.0 sentinel, and the port's nullopt is the same miss.
      if (environment_.terrainHeight)
      {
        const auto height = environment_.terrainHeight(
            entity->positionX20, entity->positionZ24, entity->positionY28, entity->positionY28);
        // 128.0 is what FUN_00227840 leaves in the workspace when nothing is
        // found, and FUN_00227798 hands that straight back.
        constexpr float kNoGroundHeight = 128.0f;
        entity->groundHeight4c = height.value_or(kNoGroundHeight);
      }
    }

    entity->parentSlot192 = -1;
    return 0;
  }

  // 0x89 (FUN_00260ce0): drive the full-screen overlay directly.
  //
  // Two expressions. The original packs them as `expr0 | (expr1 << 24)` and
  // hands that to FUN_0025d0e0 with `(char)expr1` as the second argument -- so
  // expr0 is the colour, expr1 is the alpha, and expr1 also picks the GS blend
  // word (`0x44180` when non-zero, `0x40180` when zero). That is the same sink
  // the two fade ramps feed through, which is why this shares ScreenFade's
  // overlay rather than owning a second one; in the original they are literally
  // the same screen-sized sprite, rebuilt per call.
  //
  // s01_e012's flood transition is a body that runs `0x89 RGB(255,255,255), 255`
  // every frame until event flag 0x132 opens -- a held white-out over the map
  // swap, not a ramp.
  std::uint32_t SceneCommandInterpreter::FUN_00260ce0_set_overlay_colour()
  {
    const std::uint32_t colour = FUN_0025c258_evaluate();
    const std::uint32_t alpha = FUN_0025c258_evaluate();
    if (halted_ || environment_.DAT_00571dc0_screenFade == nullptr)
    {
      return 0;
    }
    environment_.DAT_00571dc0_screenFade->FUN_0025d0e0_set_overlay(
        colour & 0x00FFFFFFu, static_cast<std::uint8_t>(alpha));
    return 0;
  }

  // 0xA7 (FUN_00261fd8): retag every map primitive whose surface word matches a
  // mask, by overwriting the **top nibble** of that word:
  //
  //   for (i = 0; i < iGpffffb718; ++i)
  //     if (rec[i].+0x04 & mask)
  //       rec[i].+0x04 = (rec[i].+0x04 & 0x0FFFFFFF) | (value << 28);
  //
  // `iGpffffb740` is the base of the 0x78 records -- the same array
  // FUN_00227840 scans -- and `+0x04` is the port's DRecord78::terrainFlags, the
  // word the ground query tests against an entity's reject mask and the one
  // FUN_00253080 reads the surface *class* out of (`& 0xF0000000`, with `0xD`
  // being the drift surface). So this is a bulk surface-material change, and in
  // s01_e012 it is how the hold becomes the flooded hold.
  std::uint32_t SceneCommandInterpreter::FUN_00261fd8_retag_map_primitives()
  {
    const std::uint32_t mask = FUN_0025c258_evaluate();
    const std::uint32_t topNibble = FUN_0025c258_evaluate();
    if (halted_ || !environment_.FUN_00261fd8_retag_primitives)
    {
      return 0;
    }
    environment_.FUN_00261fd8_retag_primitives(mask, topNibble);
    return 0;
  }

  // FUN_002589c0: release the entity bound to a party slot.
  //
  // The dispatch table calls the two opcodes that reach this "speak_for_party_slot"
  // and "speak_and_flag_party_slot", and analyzed/ops/0xAD_speak_for_party_slot.c
  // names this function `entity_speak`. **It has nothing to do with speech.**
  // It turns a type 0x37 follower back into whatever it was before opcode 0xAC
  // bound it, drops the bone attachments it was holding, empties the slot and
  // clears the slot's event flag. It is a party member leaving the group.
  //
  // Not modelled here: FUN_00251db8, the follower re-sort.
  void SceneCommandInterpreter::FUN_002589c0_release_party_slot(std::size_t slot)
  {
    auto &state = *environment_.state;
    if (slot >= SceneScriptState::kPartySlotCount)
    {
      return;
    }

    const std::uint16_t poolIndex = state.DAT_00343692_partySlots[slot];
    if (poolIndex != 0 && poolIndex < 0x100 && environment_.entityPool != nullptr)
    {
      auto &entity = environment_.entityPool->slot(poolIndex);
      if (entity.typeId00 == 0x37)
      {
        entity.state60 = 0;
        entity.animationA0 = 0;
        entity.typeId00 = entity.partyOriginalType1a0;
        entity.descriptorFlags02 &= static_cast<std::uint16_t>(0xFFFDu);
        entity.halfword04 &= static_cast<std::uint16_t>(0xDFEEu);

        // FUN_00267e78(entity + 0x198, 0x40): the whole follower block goes
        // back to zero, so nothing it was carrying survives into whatever the
        // entity becomes next.
        entity.pathNode198 = nullptr;
        entity.followTargetX1b0 = 0.0f;
        entity.followTargetZ1b4 = 0.0f;
        entity.followTargetY1b8 = 0.0f;
        entity.followFormationAngle1bc = 0.0f;
        entity.followPathNode1c0 = -1;
        entity.followSpot1c6 = 0;
        entity.followPartySlot1c7 = 0;
        entity.followBumpCount1c8 = 0;
        entity.followStuckCount1c9 = 0;
        entity.followBlocked1ca = 0;
        entity.partyOriginalType1a0 = 0;
        entity.followSpeedBase1a2 = 0;
        entity.desiredFacing1a8 = 0.0f;
        entity.desiredHeight1ac = 0.0f;
        entity.hitFlash1c2 = 0;

        // **And the two bone overrides the look-at was holding.** Without
        // these the torso stays wherever FUN_00257c78 last twisted it, and the
        // animation the cutscene plays next cannot move it: FUN_0020d9d8's
        // filter takes the override over the sampled pose while +0x168 + bone
        // is non-zero. That is what pinned Magnus upright through the flooding
        // shot in s01_e012 -- the release put him back under script control
        // with his bust bone still aimed at Orphen.
        if (environment_.FUN_0020d9c8_release_look_bones)
        {
          environment_.FUN_0020d9c8_release_look_bones(static_cast<std::size_t>(poolIndex));
        }
      }
    }

    state.DAT_00343692_partySlots[slot] = 0x100;
    state.FUN_002663d8_clearEventFlag(static_cast<std::uint32_t>(slot) + 0x501);
    if (slot == 1)
    {
      // Slot 1 carries a second flag and a second table entry. Both are cleared
      // together everywhere they are touched.
      state.FUN_002663d8_clearEventFlag(0x507);
    }
  }

  // FUN_0023a518: copy a party record's body onto the entity bound to it.
  //
  //   entity +0x54 = +0x11C = record +0x0C   collision radius
  //   entity +0x58 = +0x120 = record +0x10   body height
  //   entity +0x12A = +0x128 = (char)record +0x06
  //   entity +0x12C = (char)record +0x07,  +0x12E = (char)record +0x08
  //
  // The port's entity carries +0x54, +0x58 and +0x12A. The rest -- the unscaled
  // pair FUN_00229ef0 rescales from, and two more stat halfwords -- has no
  // reader on this side yet.
  void SceneCommandInterpreter::FUN_0023a518_apply_party_record(
      orphen::ported::entity::OriginalEntity &entity,
      const orphen::ported::resource::StatRecord &record)
  {
    // All seven writes. The hit volume at +0x11C/+0x120 is a second copy of the
    // body measurements, and +0x128/+0x12C/+0x12E are the max, the attack and
    // the defence -- every one of them sign-extended from a byte.
    // All seven writes. The hit volume at +0x11C/+0x120 is a second copy of the
    // body measurements, and +0x128/+0x12C/+0x12E are the max, the attack and
    // the defence -- every one of them sign-extended from a byte.
    entity.radius54 = record.radius0c;
    entity.hitVolumeRadius11c = record.radius0c;
    entity.height58 = record.height10;
    entity.hitVolumeHeight120 = record.height10;
    const auto hitPoints = static_cast<std::int16_t>(static_cast<std::int8_t>(record.byte06));
    entity.staggerTimer12a = static_cast<std::uint16_t>(hitPoints);
    entity.maxHitPoints128 = static_cast<std::uint16_t>(hitPoints);
    entity.attackPower12c = static_cast<std::uint16_t>(
        static_cast<std::int16_t>(static_cast<std::int8_t>(record.byte07)));
    entity.defence12e = static_cast<std::uint16_t>(
        static_cast<std::int16_t>(static_cast<std::int8_t>(record.byte08)));
  }

  // 0xAC (FUN_002631f0): bind an entity into a party slot, or clear one.
  //
  // Four expressions. The first is the slot (0..6); **the entity is the third,
  // not the fourth** -- the original evaluates four expressions but reads the
  // entity back from `sp+8`, and the fourth lands in a stack word nothing looks
  // at again. Taking the fourth picked up 180, which is not a pool index, so
  // every bind in s01_e012 resolved to nothing and no follower was ever created.
  // (180 is not a coincidence: it is what the handler stores into +0x1A2 further
  // down, so the script is pushing a speed the opcode stopped reading.)
  //
  // The whole thing is a no-op when the slot's own flag (0x501 + slot) is
  // already set, and it refuses to bind once three slots are taken -- the party
  // size cap lives in the flags, not in a counter.
  //
  // A negative entity marks the slot *deliberately empty*: the flag is *set*
  // (FUN_002663a0, not FUN_002663d8) and the table entry goes to -1, so a later
  // 0xAC on the same slot takes the already-bound path above and leaves it
  // alone. Releasing for real is 0xAD/0xAE's job, and that is what writes 0x100.
  //
  // Otherwise the entity's real type is parked at +0x1A0 and it becomes a type
  // 0x37 follower, which is why effectiveTypeId() has to alias 0x37 the same way
  // it aliases 0x38.
  // 0xAF (FUN_002635c0): select a party member as the current entity.
  //
  //   FUN_0025c258(&idx);
  //   if (6 < idx) FUN_0026bfc0("...");
  //   DAT_00355044 = &DAT_0058beb0 + ((short *)&DAT_00343692)[idx * 0x14] * 0xec;
  //
  // DAT_00343692 is the roster's +0x0A halfword at a stride of 0x28, i.e. the
  // pool slot the party member is bound to -- the same array opcode 0xAC fills.
  // DAT_00355044 is uGpffffb0d4 (0x00359F70 - 0x4F2C), the selection every
  // object-method opcode reads, so this is `selectEntity` and nothing more.
  //
  // s14_e012 runs it six times, for indices 0..5, at blob 0x04f7..0x06aa -- the
  // statement the port used to halt on. The assert above 6 is a developer
  // check; an out-of-range index in the original still indexes the array.
  //
  // **It has a value.** 0x00263614 loads the roster halfword with `lh` into
  // $v0 and nothing overwrites it before the return, so the opcode evaluates to
  // the bound pool slot, sign-extended: 0xFFFF reads as -1. Every battle
  // scene's preamble asks `-1 == select_party(n)` to find a deliberately empty
  // slot and bind its own placeholder companion there; returning 0 made that
  // test always false, so s14_e005's Magnus and Sephy stayed unbound
  // placeholders (types -4/-5), never fought, and the lead died alone.
  std::uint32_t SceneCommandInterpreter::FUN_002635c0_select_party_member()
  {
    const std::int32_t index = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_ || environment_.state == nullptr)
    {
      return 0;
    }
    if (index < 0 || static_cast<std::size_t>(index) >= SceneScriptState::kPartySlotCount)
    {
      return 0;
    }
    const std::uint16_t poolSlot = environment_.state->DAT_00343692_partySlots[index];
    const auto value = static_cast<std::uint32_t>(
        static_cast<std::int32_t>(static_cast<std::int16_t>(poolSlot)));
    // 0x100 and 0xFFFF are the two "not in the party" sentinels opcode 0xAC
    // leaves behind; both would index outside the pool.
    if (poolSlot >= orphen::ported::entity::kEntitySlotCount)
    {
      selectEntity(kNoEntity);
      return value;
    }
    selectEntity(poolSlot);
    return value;
  }

  std::uint32_t SceneCommandInterpreter::FUN_002631f0_bind_party_slot()
  {
    const std::uint32_t slot = FUN_0025c258_evaluate();
    FUN_0025c258_evaluate();
    const std::int32_t entitySelector = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    FUN_0025c258_evaluate();
    if (halted_ || environment_.entityPool == nullptr)
    {
      return 0;
    }
    auto &state = *environment_.state;
    if (slot >= SceneScriptState::kPartySlotCount)
    {
      return 0;
    }

    const std::uint32_t slotFlag = static_cast<std::uint32_t>(slot) + 0x501;
    if (state.FUN_00266368_eventFlag(slotFlag))
    {
      // Already bound. The original only tidies the "released" sentinel.
      if (state.DAT_00343692_partySlots[slot] == 0x100)
      {
        state.DAT_00343692_partySlots[slot] = 0xFFFF;
      }
      return 0;
    }

    // FUN_0025d6c0 runs *before* the cap test in the original, so even a
    // rejected bind leaves the selection on the named entity.
    auto *entity = resolveEntity(static_cast<std::uint32_t>(entitySelector));

    // Skipping index 6 is the original's own exception, so the seventh slot
    // does not count against the cap.
    int bound = 0;
    for (std::size_t index = 0; index < SceneScriptState::kPartySlotCount; ++index)
    {
      if (index != 6 && state.FUN_00266368_eventFlag(static_cast<std::uint32_t>(index) + 0x501))
      {
        ++bound;
      }
    }
    if (bound >= 3)
    {
      return 0;
    }

    if (entitySelector < 0)
    {
      state.FUN_002663a0_setEventFlag(slotFlag);
      state.DAT_00343692_partySlots[slot] = 0xFFFF;
      return 0;
    }

    if (entity == nullptr)
    {
      return 0;
    }

    // +0x1C6: which of three collision lanes this follower paths in. The lowest
    // index no already-bound follower is using, or 3 when all three are taken.
    std::int8_t spot = 0;
    for (;;)
    {
      bool taken = false;
      for (std::size_t index = 0; index < SceneScriptState::kPartySlotCount; ++index)
      {
        const std::int16_t other = static_cast<std::int16_t>(state.DAT_00343692_partySlots[index]);
        // The original's guard is `!= 0 && < 0x100`, which lets the -1 sentinel
        // through and reads a slot one stride *before* the pool. That read
        // lands on zeroed memory and never matches, so the port bounds the
        // index rather than reproducing an out-of-bounds load.
        if (other <= 0 ||
            static_cast<std::size_t>(other) >= orphen::ported::entity::kEntitySlotCount)
        {
          continue;
        }
        if (environment_.entityPool->slot(static_cast<std::size_t>(other)).followSpot1c6 == spot)
        {
          taken = true;
          break;
        }
      }
      if (!taken)
      {
        break;
      }
      ++spot;
      if (spot >= 3)
      {
        spot = 3;
        break;
      }
    }

    entity->partyOriginalType1a0 =
        (entity->typeId00 == 0x38) ? entity->originalType1ce : entity->typeId00;
    entity->followSpot1c6 = spot;
    entity->followSpeedBase1a2 = 180;
    entity->followPartySlot1c7 = static_cast<std::int8_t>(slot);
    entity->rejectTerrainMask74 |= 0x0D000000u;
    entity->typeId00 = 0x37;
    entity->descriptorFlags02 = static_cast<std::uint16_t>((entity->descriptorFlags02 & 0xBFFFu) | 0x1002u);
    entity->halfword04 = static_cast<std::uint16_t>((entity->halfword04 & 0xFFEEu) | 0x2000u);
    entity->state60 = 0;

    if (state.partyRecordsLoaded)
    {
      FUN_0023a518_apply_party_record(*entity, state.DAT_00343688_partyRecords[slot]);
    }

    state.DAT_00343692_partySlots[slot] = static_cast<std::uint16_t>(currentEntity_);
    state.FUN_002663a0_setEventFlag(slotFlag);
    return 0;
  }

  // 0xAD (FUN_00263498) and 0xAE (FUN_00263518): release a party slot. 0xAE
  // takes a second expression and, when it is non-zero, also parks the released
  // entity in state 1.
  std::uint32_t SceneCommandInterpreter::FUN_00263498_release_party_slot()
  {
    const bool withState = (currentOpcode_ == 0xAE);

    const std::uint32_t slot = FUN_0025c258_evaluate();
    std::uint32_t setState = 0;
    if (withState)
    {
      setState = FUN_0025c258_evaluate();
    }
    if (halted_)
    {
      return 0;
    }
    if (slot >= SceneScriptState::kPartySlotCount)
    {
      // The original treats this as fatal. Reporting and carrying on keeps one
      // bad actor from taking the scene down.
      return 0;
    }

    const std::uint16_t poolIndex = environment_.state->DAT_00343692_partySlots[slot];
    FUN_002589c0_release_party_slot(slot);

    if (withState && setState != 0 && poolIndex != 0 && poolIndex < 0x100 &&
        environment_.entityPool != nullptr)
    {
      environment_.entityPool->slot(poolIndex).state60 = 1;
    }
    return 0;
  }

  // 0x140 / 0x141 (FUN_00260578): spawn a prop and hang it off a character.
  //
  // This is how a cutscene puts something in someone's hand. It allocates an
  // entity, parents it to the selected character's bone, and **writes the new
  // pool index into script work memory** -- that last part is the reason this
  // has to be modelled rather than consumed. The scene reads those work slots
  // back later to destroy the props again (s01_e012's handoff runs 0x5C over
  // work[10..12]); leaving them zero would send the destroy at slot 0, the lead
  // player.
  //
  // Operand counts differ between the two: 0x141 reads the bone index as its
  // second expression, 0x140 instead looks up bone role 6 on the parent.
  //
  //   selector, [bone], hideCount, typeId, workSlot
  //
  // The trailing FUN_0020dc38 loop hides `hideCount` of the parent's own bones
  // from the bone the prop took over, which is the visual half of the swap. It
  // is not decoration: this is the mechanism behind every talking head in the
  // game. s01_e012 runs it four times -- Orphen's head onto his bone 32 with
  // five bones hidden (32..36, confirmed against eeMemory.bin's entity +0x168),
  // a second layer onto the head's own bone 1, and one each for two party
  // members -- and the replacement head is what carries the mouth and eye
  // animation. Skip the hide and the character's original head draws inside the
  // new one; skip the attach and the new one sits at the world origin.
  std::uint32_t SceneCommandInterpreter::FUN_00260578_spawn_attached_prop()
  {
    const bool boneFromStream = (currentOpcode_ == 0x141);
    const std::size_t savedEntity = currentEntity_;

    const std::uint32_t selector = FUN_0025c258_evaluate();
    std::uint32_t bone = 0;
    if (boneFromStream)
    {
      bone = FUN_0025c258_evaluate();
    }
    const std::uint32_t hideCount = FUN_0025c258_evaluate();
    const std::uint32_t typeId = FUN_0025c258_evaluate();
    const std::uint32_t workSlot = FUN_0025c258_evaluate();
    if (halted_ || environment_.entityPool == nullptr || environment_.descriptors == nullptr)
    {
      return 0;
    }

    // FUN_0025d6c0: pick the parent, falling back to the current selection.
    if (selector != orphen::ported::entity::kCurrentEntityIndex)
    {
      if (selector >= orphen::ported::entity::kEntitySlotCount)
      {
        return 0;
      }
      currentEntity_ = selector;
    }
    else
    {
      currentEntity_ = savedEntity;
    }
    if (currentEntity_ >= orphen::ported::entity::kEntitySlotCount)
    {
      return 0;
    }
    const std::size_t parentSlot = currentEntity_;

    // FUN_0020dd78(DAT_00355044, 6). The original does this after the allocation
    // succeeds, but it only reads the parent, which nothing between here and
    // there touches.
    if (!boneFromStream && environment_.FUN_0020dd78_bone_for_role)
    {
      bone = static_cast<std::uint32_t>(environment_.FUN_0020dd78_bone_for_role(parentSlot, 6));
    }

    SpawnRecord &spawnRecord = trace_.beginSpawn();
    spawnRecord.scriptOffset = streamOffset_;
    spawnRecord.typeId = static_cast<std::int32_t>(static_cast<std::uint16_t>(typeId));

    const std::size_t slot = environment_.entityPool->FUN_00265e28_allocate_and_initialize(
        static_cast<std::int32_t>(static_cast<std::uint16_t>(typeId)), *environment_.descriptors);
    if (slot >= orphen::ported::entity::kEntitySlotCount)
    {
      return 0;
    }
    spawnRecord.slot = slot;
    spawnRecord.allocated = true;
    spawnRecord.descriptorResolved = environment_.entityPool->slot(slot).modelIndex >= 0;

    auto &prop = environment_.entityPool->slot(slot);
    prop.parentSlot192 = static_cast<std::int16_t>(parentSlot);
    prop.halfword04 = 0x19;
    prop.attachBone194 = static_cast<std::int8_t>(bone);
    prop.halfword08 = 0;

    if (workSlot < SceneScriptState::kWorkWordCount)
    {
      environment_.state->DAT_00355060_work[workSlot] = static_cast<std::uint32_t>(slot);
    }

    // The FUN_0020dc38 loop. The original decrements before it tests, so a
    // hideCount of N hides exactly N bones starting at the attach bone, and a
    // hideCount of 0 hides none.
    if (environment_.FUN_0020dc38_hide_bones && hideCount > 0)
    {
      environment_.FUN_0020dc38_hide_bones(parentSlot, static_cast<int>(bone),
                                           static_cast<int>(hideCount));
    }
    return 0;
  }

  // ---- 0xE9..0xF5, the choreography family ---------------------------------
  //
  // This is how a cutscene walks a character across a room. The VM has no
  // yield, so none of these can block; instead each one **advances the focus
  // entity's +0x1BC step counter when it completes** and returns true on that
  // frame. A cutscene body then reads +0x1BC (opcode 0xED) and switches on it,
  // so the counter is the program counter of the choreography and the body is
  // re-entered from the top every frame until the whole sequence is done.
  //
  // +0x1BE holds which of these ran last. A move that finds a different opcode
  // there knows it has just been entered and does its one-time setup -- stamp
  // the animation, latch the duration, compute the target angle -- and a move
  // that finds its own opcode is continuing. On completion it is cleared, which
  // re-arms the setup for whatever runs next.
  //
  // None of it needs the non-player physics step: FUN_002658c0 computes its own
  // per-frame displacement and writes straight into +0x20 / +0x24.

  // 0xEB (FUN_00265840): one expression, the pool index to focus.
  std::uint32_t SceneCommandInterpreter::FUN_00265840_set_focus()
  {
    const std::uint32_t index = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    environment_.state->puGpffffb0d8_focusEntity = index;
    return 0;
  }

  orphen::ported::entity::OriginalEntity *SceneCommandInterpreter::focusEntity()
  {
    const std::size_t slot = environment_.state->puGpffffb0d8_focusEntity;
    if (environment_.entityPool == nullptr || slot >= orphen::ported::entity::kEntitySlotCount)
    {
      return nullptr;
    }
    return &environment_.entityPool->slot(slot);
  }

  // 0xEC (FUN_00265880): one expression, written to the step counter and
  // handed back. A body uses it to jump its own sequence to a given step.
  std::uint32_t SceneCommandInterpreter::FUN_00265880_set_step()
  {
    const std::uint32_t value = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    if (auto *focus = focusEntity(); focus != nullptr)
    {
      focus->stepCounter1bc = static_cast<std::uint8_t>(value);
    }
    return value;
  }

  // 0xED (FUN_002658b0): no operands, returns the step counter.
  std::uint32_t SceneCommandInterpreter::FUN_002658b0_get_step()
  {
    const auto *focus = const_cast<SceneCommandInterpreter *>(this)->focusEntity();
    return focus != nullptr ? focus->stepCounter1bc : 0u;
  }

  // 0xE9 (FUN_00265d88): read and clear +0x1CC, the "was interacted with" pulse.
  std::uint32_t SceneCommandInterpreter::FUN_00265d88_consume_interact()
  {
    auto *focus = focusEntity();
    if (focus == nullptr)
    {
      return 0;
    }
    const std::uint32_t value = focus->interactPulse1cc;
    focus->interactPulse1cc = 0;
    return value;
  }

  // 0xEA (FUN_00265818): the focus entity's pool index. The original recovers it
  // by dividing the pointer difference by 0x1D8; the port already has it.
  std::uint32_t SceneCommandInterpreter::FUN_00265818_focus_index()
  {
    return static_cast<std::uint32_t>(environment_.state->puGpffffb0d8_focusEntity);
  }

  // 0xEE / 0xEF / 0xF0 / 0xF1 (FUN_002658c0): walk the focus toward a target XY.
  //
  // The operand list differs per opcode and the differences are the whole point:
  //
  //   0xEE  animation, speed, x, y
  //   0xEF  speed, x, y            -- and it does *not* touch the facing, so it
  //                                   is the "keep looking where you are" walk
  //   0xF0  x, y                   -- animation 4, walk pace
  //   0xF1  x, y                   -- run pace, and the animation depends on the
  //                                   character class behind a type 0x38 role
  std::uint32_t SceneCommandInterpreter::FUN_002658c0_step_toward_xy()
  {
    const std::uint16_t opcode = currentOpcode_;

    std::int32_t animation = 0;
    float step = 0.0f;
    const float ticks = static_cast<float>(environment_.frameTicks);

    if (opcode == 0xF0 || opcode == 0xF1)
    {
      if (opcode == 0xF0)
      {
        animation = 4;
        step = ticks * 48.0f * kNpcPaceScale;
      }
      else
      {
        const auto *focus = focusEntity();
        // FUN_002298d0's type 0x38 alias: the class comes from the real type.
        // The test is on the *class* the lookup returns, not on the type id --
        // `lVar5 = FUN_002298d0(sVar7); iStack_80 = 0xe; if (6 < lVar5) ...`.
        const std::int16_t type = focus != nullptr ? focus->effectiveTypeId() : 0;
        const int characterClass = orphen::ported::entity::FUN_002298d0_character_class(type);
        animation = (characterClass > 6) ? 8 : 14;
        step = ticks * 128.0f * kNpcPaceScale;
      }
    }
    else
    {
      if (opcode == 0xEE)
      {
        animation = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      }
      const std::int32_t speed = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      step = (static_cast<float>(speed) / kScriptCoordinateScale) * ticks * 0.03125f;
    }
    const std::int32_t targetX = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    const std::int32_t targetY = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_)
    {
      return 0;
    }

    auto *focus = focusEntity();
    if (focus == nullptr)
    {
      return 0;
    }

    if (focus->lastMoveOpcode1be != static_cast<std::int16_t>(opcode))
    {
      focus->lastMoveOpcode1be = static_cast<std::int16_t>(opcode);
      if (opcode != 0xEF && animation >= 0 && focus->animationA0 != animation)
      {
        focus->animationA0 = static_cast<std::uint16_t>(animation);
      }
    }

    const float deltaX = static_cast<float>(targetX) / kScriptCoordinateScale - focus->positionX20;
    const float deltaY = static_cast<float>(targetY) / kScriptCoordinateScale - focus->positionZ24;
    const float facing = std::atan2(deltaY, deltaX);
    const float distance = std::sqrt(deltaX * deltaX + deltaY * deltaY);

    std::uint32_t arrived = 0;
    float move = step;
    if (distance < step)
    {
      arrived = 1;
      ++focus->stepCounter1bc;
      focus->lastMoveOpcode1be = 0;
      move = distance;
    }
    else if (opcode != 0xEF)
    {
      focus->facingRadians5c = facing;
    }

    // **A request, not a teleport.** The original accumulates into +0x30/+0x34
    // -- `psGpffffb0d8[0x18]` and `[0x1a]` over a short pointer -- and leaves it
    // to the physics pass to spend. Writing +0x20/+0x24 here instead skips
    // collision and the ground follow entirely, and it moves the actor a frame
    // early relative to everything that reads its position.
    //
    // It also only works at all because FUN_00239ce0 leaves these alone: the
    // scene tick runs before the actor loop, so the request has to survive it.
    focus->desiredDeltaX30 += move * std::cos(facing);
    focus->desiredDeltaZ34 += move * std::sin(facing);
    return arrived;
  }

  // 0xF2 (FUN_00265b90): hold an animation for a frame count. Two expressions,
  // the animation and the duration; the duration counts down in +0x1C0.
  std::uint32_t SceneCommandInterpreter::FUN_00265b90_anim_for_duration()
  {
    const std::uint16_t opcode = currentOpcode_;
    const std::int32_t animation = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    const std::uint32_t duration = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    auto *focus = focusEntity();
    if (focus == nullptr)
    {
      return 1;
    }

    if (focus->lastMoveOpcode1be != static_cast<std::int16_t>(opcode))
    {
      focus->lastMoveOpcode1be = static_cast<std::int16_t>(opcode);
      focus->attackChance1c0 = static_cast<std::int16_t>(duration); // +0x1C0
      if (animation >= 0 && focus->animationA0 != animation)
      {
        focus->animationA0 = static_cast<std::uint16_t>(animation);
      }
    }

    const bool finished = static_cast<std::int16_t>(focus->attackChance1c0 - 1) < 1;
    focus->attackChance1c0 = static_cast<std::int16_t>(focus->attackChance1c0 - 1);
    if (finished)
    {
      ++focus->stepCounter1bc;
      focus->lastMoveOpcode1be = 0;
    }
    return finished ? 1u : 0u;
  }

  // 0xF3 (FUN_00265c30): play an animation and wait for it to finish. One
  // expression. The completion test is +0x06 bit 0, which FUN_00225c90 raises
  // once the timeline sits on its last keyframe.
  std::uint32_t SceneCommandInterpreter::FUN_00265c30_anim_until_done()
  {
    const std::uint16_t opcode = currentOpcode_;
    const std::int32_t animation = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_)
    {
      return 0;
    }
    auto *focus = focusEntity();
    if (focus == nullptr)
    {
      return 1;
    }

    if (focus->lastMoveOpcode1be != static_cast<std::int16_t>(opcode))
    {
      focus->lastMoveOpcode1be = static_cast<std::int16_t>(opcode);
      if (animation >= 0 && focus->animationA0 != animation)
      {
        focus->animationA0 = static_cast<std::uint16_t>(animation);
      }
    }

    const bool finished = (focus->flags06 & 1u) != 0;
    if (finished)
    {
      ++focus->stepCounter1bc;
      focus->lastMoveOpcode1be = 0;
    }
    return finished ? 1u : 0u;
  }

  // 0xF4 (FUN_00265cb0): turn the focus toward an angle at a rate. Two
  // expressions, both scaled by 100000. FUN_0023a320 clamps the wrapped
  // difference to the rate and returns zero inside a half-degree deadzone,
  // which is what "arrived" means here.
  std::uint32_t SceneCommandInterpreter::FUN_00265cb0_rotate_toward()
  {
    const std::uint16_t opcode = currentOpcode_;
    const std::int32_t targetRaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    const std::int32_t rateRaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_)
    {
      return 0;
    }
    auto *focus = focusEntity();
    if (focus == nullptr)
    {
      return 1;
    }

    if (focus->lastMoveOpcode1be != static_cast<std::int16_t>(opcode))
    {
      focus->lastMoveOpcode1be = static_cast<std::int16_t>(opcode);
      focus->npcTurnRate1c4 = static_cast<float>(rateRaw) / kScriptCoordinateScale;
      focus->npcTargetAngle1c8 =
          FUN_00216690_wrapAngle(static_cast<float>(targetRaw) / kScriptCoordinateScale);
    }

    // FUN_0023a320(current, target, rate).
    const float difference = FUN_00216690_wrapAngle(focus->npcTargetAngle1c8 - focus->facingRadians5c);
    float stepAngle = 0.0f;
    if (difference > kTurnDeadzone)
    {
      stepAngle = std::min(difference, focus->npcTurnRate1c4);
    }
    else if (difference < -kTurnDeadzone)
    {
      stepAngle = std::max(difference, -focus->npcTurnRate1c4);
    }

    if (stepAngle == 0.0f)
    {
      ++focus->stepCounter1bc;
      focus->lastMoveOpcode1be = 0;
      return 1;
    }
    focus->facingRadians5c += stepAngle;
    return 0;
  }

  // 0xF5 (FUN_00265d98): a type 0x38 in state 0x38 is put back into whatever
  // state +0x1CE remembers. The port's +0x1CE holds the original *type*, which
  // is the same halfword the original reads here.
  std::uint32_t SceneCommandInterpreter::FUN_00265d98_promote_state()
  {
    auto *focus = focusEntity();
    if (focus == nullptr)
    {
      return 0;
    }
    if (focus->state60 == 0x38)
    {
      focus->state60 = static_cast<std::uint16_t>(focus->originalType1ce);
    }
    return 0;
  }

  // 0x53 (FUN_0025ee08): selector and axis, returning one component of an
  // entity's position scaled back up. 0/1/2 pick +0x20, +0x24, +0x28; anything
  // else returns zero rather than reading past the triple.
  std::uint32_t SceneCommandInterpreter::FUN_0025ee08_read_position()
  {
    const std::size_t savedCurrent = currentEntity_;
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::uint32_t axis = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    resolveEntityFrom(selector, savedCurrent);
    if (currentEntity_ >= orphen::ported::entity::kEntitySlotCount || environment_.entityPool == nullptr)
    {
      return 0;
    }
    const auto &entity = environment_.entityPool->slot(currentEntity_);
    float component = 0.0f;
    switch (axis)
    {
    case 0: component = entity.positionX20; break;
    case 1: component = entity.positionZ24; break;
    case 2: component = entity.positionY28; break;
    default: return 0;
    }
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(component * kScriptCoordinateScale));
  }

  // 0x74 / 0x75 (FUN_002601f8): the distance and the angle between two
  // entities. Two expressions, each either a pool index or 0x100 for "the one
  // already selected", and the selection rules are not symmetric:
  //
  //   A < 0x100   -- `to` is pool[A]; `from` is pool[B], or the current
  //                  selection when B is 0x100
  //   A == 0x100  -- `to` is the current selection (which A itself sets), and B
  //                  must be a real index
  //
  // 0x74 measures |B - A| and 0x75 is atan2 of the same difference, both over
  // +0x20 / +0x24 only -- these are flat, ground-plane queries, not 3D.
  //
  // Ghidra prints FUN_0023a4e8 with one argument; it takes two, the second
  // already being in the register. Reading it as one-argument would measure a
  // distance from the origin.
  std::uint32_t SceneCommandInterpreter::FUN_002601f8_entity_distance_or_angle()
  {
    const std::uint16_t opcode = currentOpcode_;
    const std::uint32_t selectorA = FUN_0025c258_evaluate();
    const std::uint32_t selectorB = FUN_0025c258_evaluate();
    if (halted_ || environment_.entityPool == nullptr)
    {
      return 0;
    }

    constexpr std::uint32_t kKeepSelection = orphen::ported::entity::kCurrentEntityIndex;
    const orphen::ported::entity::OriginalEntity *from = nullptr;
    const orphen::ported::entity::OriginalEntity *to = nullptr;

    if (selectorA < orphen::ported::entity::kEntitySlotCount)
    {
      to = &environment_.entityPool->slot(selectorA);
      if (selectorB < orphen::ported::entity::kEntitySlotCount)
      {
        from = &environment_.entityPool->slot(selectorB);
      }
      else
      {
        from = resolveEntity(selectorB);
      }
    }
    else
    {
      to = resolveEntity(selectorA);
      if (selectorB >= orphen::ported::entity::kEntitySlotCount)
      {
        // The original calls this fatal. Answering zero keeps the scene alive.
        return 0;
      }
      from = &environment_.entityPool->slot(selectorB);
    }
    if (from == nullptr || to == nullptr)
    {
      return 0;
    }

    const float deltaX = from->positionX20 - to->positionX20;
    const float deltaZ = from->positionZ24 - to->positionZ24;
    const float value = (opcode == 0x74) ? std::sqrt(deltaX * deltaX + deltaZ * deltaZ)
                                         : std::atan2(deltaZ, deltaX);
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(value * kScriptCoordinateScale));
  }

  // 0x41 (FUN_0025db20): the two-curve camera path -- eye and look-at, no
  // roll/zoom. Sibling of 0x43.
  //
  // Two expressions (the two list offsets) and then one **inline byte** of
  // flags, read after them. The flags splice the camera's live pose into the
  // curve so a cut can start or end where the camera already is:
  //
  //   bit 0  prepend the current eye, and -- only when a script camera is
  //          already installed (cGpffffb6e1 == 0x23) -- the current look-at
  //   bit 1  append the current eye
  //
  // The asymmetry is the original's: bit 0 can add a look-at point, bit 1 never
  // does, so the two curves can legitimately end up different lengths.
  std::uint32_t SceneCommandInterpreter::FUN_0025db20_build_camera_path_pair()
  {
    const std::uint32_t eyeListOffset = FUN_0025c258_evaluate();
    const std::uint32_t lookAtListOffset = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    const std::uint8_t flags = readU8();
    if (halted_)
    {
      return 0;
    }

    const std::uint32_t resumeOffset = streamOffset_;
    std::vector<orphen::ported::psm2::Vec3> eyePoints;
    std::vector<orphen::ported::psm2::Vec3> lookAtPoints;

    const auto readPoints = [&](std::uint32_t listOffset,
                                std::vector<orphen::ported::psm2::Vec3> &out) -> bool {
      if (listOffset + 4 > blob_.size())
      {
        return false;
      }
      const std::uint32_t pointCount = static_cast<std::uint32_t>(blob_[listOffset]) |
                                       (static_cast<std::uint32_t>(blob_[listOffset + 1]) << 8) |
                                       (static_cast<std::uint32_t>(blob_[listOffset + 2]) << 16) |
                                       (static_cast<std::uint32_t>(blob_[listOffset + 3]) << 24);
      if (pointCount > orphen::ported::camera::kMaxSplinePoints)
      {
        return false;
      }
      streamOffset_ = listOffset + 4;
      for (std::uint32_t index = 0; index < pointCount; ++index)
      {
        float component[3] = {0.0f, 0.0f, 0.0f};
        for (float &axis : component)
        {
          axis = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) /
                 kScriptCoordinateScale;
          if (halted_)
          {
            return false;
          }
        }
        out.push_back({component[0], component[1], component[2]});
      }
      return true;
    };

    ScriptEnvironment::CameraPose pose{};
    if (environment_.cameraPose)
    {
      pose = environment_.cameraPose();
    }

    bool ok = true;
    if ((flags & 1u) != 0)
    {
      eyePoints.push_back(pose.eye);
      if (pose.subMode == 0x23)
      {
        lookAtPoints.push_back(pose.lookAt);
      }
    }
    ok = readPoints(eyeListOffset, eyePoints) && ok;
    ok = readPoints(lookAtListOffset, lookAtPoints) && ok;
    streamOffset_ = resumeOffset;
    if (!ok || eyePoints.empty() || lookAtPoints.empty())
    {
      return 0;
    }
    if ((flags & 2u) != 0)
    {
      eyePoints.push_back(pose.eye);
    }

    if (environment_.FUN_00217e18_release_camera)
    {
      environment_.FUN_00217e18_release_camera(false);
    }
    if (environment_.FUN_00217fe8_set_camera_path)
    {
      // No roll/zoom curve: FUN_00217e88 builds only the two.
      environment_.FUN_00217fe8_set_camera_path(eyePoints, {}, {}, lookAtPoints);
    }
    environment_.state->uGpffffbd78_pathElapsed = 0;
    return 0;
  }

  // 0x43 (FUN_0025de08): build and install the scripted camera path.
  //
  // This is the cutscene camera. Three expressions, each a blob offset of a
  // point list; every list is a u32 count followed by that many entries, and the
  // entries are *expressions*, read by pointing the interpreter's own stream at
  // the list and putting it back afterwards. So the opcode consumes exactly
  // three expressions from the instruction stream no matter how long the curves
  // are.
  //
  //   list 0  eye        3 values per point
  //   list 1  roll/zoom  2 values per point, interleaved
  //   list 2  look-at    3 values per point
  //
  // FUN_00217fe8 then takes the *eye* count as the roll/zoom curve's count too,
  // whatever the list itself says -- see CameraPath::FUN_00217fe8_build -- and applies FUN_00218230 -- log2(2x) --
  // to the second of each pair. Everything downstream of that already exists:
  // this is the same spline pair the treasure chest's camera swing installs.
  std::uint32_t SceneCommandInterpreter::FUN_0025de08_build_camera_path()
  {
    const std::uint32_t eyeListOffset = FUN_0025c258_evaluate();
    const std::uint32_t rollZoomListOffset = FUN_0025c258_evaluate();
    const std::uint32_t lookAtListOffset = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }

    // Read `count` scaled values from a list elsewhere in the blob, leaving the
    // instruction stream where it was.
    const std::uint32_t resumeOffset = streamOffset_;
    const auto readList = [&](std::uint32_t listOffset, int componentsPerPoint,
                              std::vector<float> &out) -> bool {
      out.clear();
      if (listOffset + 4 > blob_.size())
      {
        return false;
      }
      const std::uint32_t pointCount = static_cast<std::uint32_t>(blob_[listOffset]) |
                                       (static_cast<std::uint32_t>(blob_[listOffset + 1]) << 8) |
                                       (static_cast<std::uint32_t>(blob_[listOffset + 2]) << 16) |
                                       (static_cast<std::uint32_t>(blob_[listOffset + 3]) << 24);
      if (pointCount == 0 || pointCount > orphen::ported::camera::kMaxSplinePoints)
      {
        return false;
      }
      const std::uint32_t valueCount = pointCount * static_cast<std::uint32_t>(componentsPerPoint);
      streamOffset_ = listOffset + 4;
      out.reserve(valueCount);
      for (std::uint32_t index = 0; index < valueCount; ++index)
      {
        const std::int32_t raw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
        if (halted_)
        {
          return false;
        }
        out.push_back(static_cast<float>(raw) / kScriptCoordinateScale);
      }
      return true;
    };

    std::vector<float> eyeValues;
    std::vector<float> rollZoomValues;
    std::vector<float> lookAtValues;
    const bool ok = readList(eyeListOffset, 3, eyeValues) &&
                    readList(rollZoomListOffset, 2, rollZoomValues) &&
                    readList(lookAtListOffset, 3, lookAtValues);
    streamOffset_ = resumeOffset;
    if (!ok)
    {
      return 0;
    }

    std::vector<orphen::ported::psm2::Vec3> eyePoints;
    for (std::size_t index = 0; index + 2 < eyeValues.size(); index += 3)
    {
      eyePoints.push_back({eyeValues[index], eyeValues[index + 1], eyeValues[index + 2]});
    }
    std::vector<orphen::ported::psm2::Vec3> lookAtPoints;
    for (std::size_t index = 0; index + 2 < lookAtValues.size(); index += 3)
    {
      lookAtPoints.push_back({lookAtValues[index], lookAtValues[index + 1], lookAtValues[index + 2]});
    }
    std::vector<float> rollValues;
    std::vector<float> zoomScales;
    for (std::size_t index = 0; index + 1 < rollZoomValues.size(); index += 2)
    {
      rollValues.push_back(rollZoomValues[index]);
      zoomScales.push_back(rollZoomValues[index + 1]);
    }

    // FUN_00217e18(0) drops whatever camera was there before the path goes in.
    if (environment_.FUN_00217e18_release_camera)
    {
      environment_.FUN_00217e18_release_camera(false);
    }
    if (environment_.FUN_00217fe8_set_camera_path)
    {
      environment_.FUN_00217fe8_set_camera_path(eyePoints, rollValues, zoomScales, lookAtPoints);
    }
    environment_.state->uGpffffbd78_pathElapsed = 0;
    return 0;
  }

  // 0x90 (FUN_00261100): arm a parameter ramp. Four expressions -- index,
  // target, step, current -- and note the stack order is not the argument
  // order: the *second* expression is the target, the *fourth* the starting
  // value. The step is stored negative when the ramp has to count down.
  std::uint32_t SceneCommandInterpreter::FUN_00261100_arm_ramp()
  {
    const std::uint32_t index = FUN_0025c258_evaluate();
    const std::int32_t target = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    const std::int32_t step = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    const std::int32_t current = static_cast<std::int32_t>(FUN_0025c258_evaluate());
    if (halted_ || index >= SceneScriptState::kParameterRampCount)
    {
      return 0;
    }

    auto &ramp = environment_.state->DAT_00571de0_ramps[index];
    ramp.target = static_cast<float>(target) / kScriptCoordinateScale;
    ramp.current = static_cast<float>(current) / kScriptCoordinateScale;
    ramp.step = static_cast<float>(step) / kScriptCoordinateScale;
    if (ramp.target < ramp.current)
    {
      ramp.step = -ramp.step;
    }
    return 0;
  }

  // 0x91 (FUN_002611b8): advance a ramp by one frame and report whether it has
  // arrived. **The return value is the whole point** -- a script polls this
  // every frame and only moves on when it reads 1, so answering it wrongly
  // either hangs the cutscene or skips the beat.
  std::uint32_t SceneCommandInterpreter::FUN_002611b8_step_ramp()
  {
    const std::uint32_t index = FUN_0025c258_evaluate();
    if (halted_ || index >= SceneScriptState::kParameterRampCount)
    {
      return 1;
    }

    auto &ramp = environment_.state->DAT_00571de0_ramps[index];
    if (ramp.current == ramp.target)
    {
      return 1;
    }

    // The EE's FPU truncates, so a sum creeps up on its target from below and
    // can need one more step than round-to-nearest does. s14_e027 sees it: it
    // steps each ramp twice a frame, and the parity of the count decides
    // whether its platforms stop on 2.5 or a step short of it.
    const double sum = static_cast<double>(ramp.current) +
                       static_cast<double>(ramp.step) * environment_.frameTicks * 0.03125;
    float next = static_cast<float>(sum);
    if (std::fabs(static_cast<double>(next)) > std::fabs(sum))
    {
      next = std::nextafter(next, 0.0f);
    }
    ramp.current = next;
    const bool arrived = ramp.step > 0.0f ? ramp.current >= ramp.target : ramp.current <= ramp.target;
    if (arrived)
    {
      ramp.current = ramp.target;
    }
    return 0;
  }

  // 0x58 (FUN_0025f0d8): select a pool slot by index.
  std::uint32_t SceneCommandInterpreter::FUN_0025f0d8_select_slot_by_index()
  {
    const std::uint32_t index = FUN_0025c258_evaluate();
    if (halted_)
    {
      return 0;
    }
    if (index < orphen::ported::entity::kEntitySlotCount)
    {
      currentEntity_ = index;
    }
    return 0; // 0x0025F110, found or not
  }

  // 0x5A (FUN_0025f150): select the first live pool object whose +0x4C record
  // index matches. The port does not carry the record index on the entity yet,
  // so this matches on slot instead and reports failure when nothing matches --
  // scripts branch on the return value, so a wrong "found" would be worse than
  // an honest "not found".
  std::uint32_t SceneCommandInterpreter::FUN_0025f150_select_by_record_index()
  {
    const std::uint32_t wanted = FUN_0025c258_evaluate();
    if (halted_ || environment_.entityPool == nullptr)
    {
      return 0;
    }

    // FUN_0025f150 scans the script slot range [10, 256) -- it starts at
    // &DAT_0058d120, which is the pool base plus 10 * 0x1D8, and runs 0xF6 slots
    // -- for the first active entity whose +0x98 matches. The operand is a
    // *placement record index*, not a pool slot: it is the value placeFromRecord
    // stores. The port previously read it as a slot index, which happened to
    // agree only because both count from the same place in simple scenes.
    const auto &pool = *environment_.entityPool;
    for (std::size_t slot = orphen::ported::entity::kFirstScriptSlot;
         slot < orphen::ported::entity::kEntitySlotCount;
         ++slot)
    {
      if (pool.status(slot) != orphen::ported::entity::SlotStatus::ScriptSpawned)
      {
        continue;
      }
      if (static_cast<std::uint32_t>(pool.slot(slot).placementRecordIndex98) != wanted)
      {
        continue;
      }
      currentEntity_ = slot;
      return 1;
    }
    // The scan walks DAT_00355044 itself, so a miss leaves it one past the pool.
    currentEntity_ = kNoEntity;
    return 0;
  }

  // 0x5B (FUN_0025f1c8): a field of the map's own placement record, so a script
  // can put a thing back where the map has it. An expression for the record, of
  // which only the low byte counts, then a raw byte: 0..3 are the signed bytes
  // at +0x0C, 4 and up the floats from +0x00 in the script's fixed point.
  std::uint32_t SceneCommandInterpreter::FUN_0025f1c8_placement_field()
  {
    const std::size_t index = FUN_0025c258_evaluate() & 0xFFu;
    const std::uint8_t field = readU8();
    if (halted_ || environment_.map == nullptr)
    {
      return 0;
    }
    const auto &placements = environment_.map->DAT_003556e8_objectPlacements;
    if (index >= placements.size())
    {
      return 0; // the original reads whatever follows the table
    }
    const auto &record = placements[index];
    constexpr float kDAT_00352bc4_units = 100000.0f;
    const auto fixed = [](float value)
    { return static_cast<std::uint32_t>(static_cast<std::int32_t>(value * kDAT_00352bc4_units)); };
    const auto widened = [](std::int8_t value)
    { return static_cast<std::uint32_t>(static_cast<std::int32_t>(value)); };
    switch (field)
    {
    case 0: return widened(record.angle);
    case 1: return widened(record.group);
    case 2: return widened(record.id);
    case 3: return widened(static_cast<std::int8_t>(record.param));
    case 4: return fixed(record.position.x);
    case 5: return fixed(record.position.y);
    case 6: return fixed(record.position.z);
    default: return 0; // no script asks for more
    }
  }

  // 0x51 (FUN_0025eb48): one raw byte selects a group, then every object
  // placement record in the map whose +0x0D group byte matches is turned into an
  // entity at the record's position and angle.
  //
  // Group 3 spawns type 0x3A unconditionally. Every other group looks the
  // record's +0x0E id up in the 0x4E table and spawns the type stored there,
  // skipping entries whose type is the 0x55 sentinel.
  std::uint32_t SceneCommandInterpreter::FUN_0025eb48_set_pw_all()
  {
    const std::uint8_t group = readU8();
    if (halted_ || environment_.map == nullptr || environment_.entityPool == nullptr)
    {
      return 0;
    }

    const auto &placements = environment_.map->DAT_003556e8_objectPlacements;
    for (std::size_t recordIndex = 0; recordIndex < placements.size(); ++recordIndex)
    {
      const auto &record = placements[recordIndex];
      if (static_cast<std::uint8_t>(record.group) != group)
      {
        continue;
      }

      std::int32_t typeId = 0;
      std::uint8_t spawnParam = 0; // FUN_00266240's last argument, 0 for group 3
      if (group == 3)
      {
        typeId = kGroup3TypeId;
      }
      else
      {
        bool matched = false;
        const SceneScriptState &state = *environment_.state;
        for (std::size_t entry = 0; entry < state.DAT_0035504c_lookupCount; ++entry)
        {
          if (static_cast<std::int32_t>(state.DAT_00571d00_lookup[entry].value1) != record.id)
          {
            continue;
          }
          if (state.DAT_00571d00_lookup[entry].value3 == kNonSpawningTypeId)
          {
            break; // a marker, deliberately not spawned
          }
          typeId = static_cast<std::int32_t>(state.DAT_00571d00_lookup[entry].value3);
          spawnParam = static_cast<std::uint8_t>(state.DAT_00571d00_lookup[entry].value2);
          matched = true;
          break;
        }
        if (!matched)
        {
          continue;
        }
      }

      SpawnRecord &spawnRecord = trace_.beginSpawn();
      spawnRecord.scriptOffset = streamOffset_;
      spawnRecord.typeId = typeId;

      const std::size_t slot =
          environment_.entityPool->FUN_00265e28_allocate_and_initialize(typeId, *environment_.descriptors);
      if (slot >= orphen::ported::entity::kEntitySlotCount)
      {
        continue; // pool full; the original returns a null pointer here too
      }
      currentEntity_ = slot;
      placeFromRecord(slot, recordIndex, record, spawnRecord);

      // This path places through FUN_00266240, which FUN_0025e7c0 does not: it
      // is FUN_002662e0 and then FUN_00227070 into +0x4C, so what it spawns
      // falls to the floor when gravity is on. s14_e037's type 0x8B is authored
      // 0.58 above the ground and stood there until its first step without this.
      spawnRecord.grounded =
          FUN_00227070_ground_current_entity(record.position.x, record.position.y, record.position.z);
      environment_.entityPool->slot(slot).spawnParam94 = spawnParam;

      if (group != 3)
      {
        // :60-73. Everything spawned from a non-3 group gets its body from the
        // stat blob -- FUN_0025bae8(group, type, r) then FUN_0023a518 -- and
        // that is where an enemy's hit points come from. Without them
        // FUN_002476c0 will not target it: its predicate wants +0x12A > 0.
        auto &entity = environment_.entityPool->slot(slot);
        if (environment_.uGpffffadf8_stats != nullptr)
        {
          const auto stat = environment_.uGpffffadf8_stats->FUN_0025bae8_record(
              group, static_cast<std::int16_t>(typeId));
          if (stat.has_value())
          {
            FUN_0023a518_apply_party_record(entity, *stat);
          }
        }

        // That is a placeholder for an enemy: group 2 holds only ids 0x62..0x79,
        // so a 0x99 gets whatever record the search read last, 0.25 wide and 0.4
        // tall. Its own state 0 replaces it with group 0's numbers on its first
        // tick (see deferredStateZeroBind). The difference shows: s14_e013's
        // script moves its skeletons before they have ticked, and the wider body
        // is what puts one of them a step higher up the dais.

        // Group 2 in a section-14 scene is the battle roster. The placement
        // record's +0x0F byte is the **actor id** when it falls in 0x1E..0x31,
        // and otherwise the scene hands out ids from script variable 26 --
        // which FUN_0025b6d0 seeds to 0x32 for exactly this, one past the top
        // of the authored range.
        //
        // s14_e012's group 2 carries params 30..35, and its actor table names
        // 0x1E 0x1F 0x20 0x22 0x23 on the enemy side: the placement table and
        // the encounter table are two halves of one list.
        if (group == 2 && environment_.DAT_003555d3_groupEScene)
        {
          const auto param = static_cast<std::uint8_t>(record.param);
          if (static_cast<std::uint8_t>(param - 0x1Eu) < 0x14u)
          {
            entity.byte95 = param;
          }
          else if (environment_.state != nullptr)
          {
            std::uint32_t &next = environment_.state->DAT_00355060_work[0x1A];
            entity.byte95 = static_cast<std::uint8_t>(next);
            next += 1;
          }

          // The bind itself is the enemy's own state 0 -- FUN_0028ae10 for type
          // 0x8A, FUN_0027f978 for 0x80, FUN_00296218 for 0x93, one per type,
          // each calling FUN_0023f8b8 after its stat stamp. Most have no ported
          // state 0, so the actor loop binds on the entity's first tick in its
          // place (see OriginalEntity::deferredBattleBind).
          //
          // It used to bind here, at the spawn, on the theory that the result
          // was the same. It is not, for an entity the init parks with opcode
          // 0xBD method 0x75 before it ever ticks: s14_e004's tentacle monster
          // (0x93, record 0x21) stays out of the actor table on hardware until
          // the intermission wakes it, and the master's opcode 17 at 0x5E38
          // passes only because of that. Bound early, it waited forever for an
          // action an unported monster never takes.
          entity.deferredBattleBind = true;
        }
      }

      if (group == 3)
      {
        // The group-3 tail of FUN_0025eb48: the record's id byte and its param
        // byte biased into the event-flag space. Type 0x3A reads the latter
        // every frame to decide whether it is a closed or an opened chest.
        auto &entity = environment_.entityPool->slot(slot);
        entity.recordId130 = static_cast<std::int16_t>(record.id);
        entity.eventFlagId198 =
            static_cast<std::uint32_t>(static_cast<std::uint8_t>(record.param)) + kChestFlagBase;
      }
    }

    return 0;
  }

  // 0x52 (FUN_0025edc8): evaluate a type id and spawn it into a free script
  // slot. Type 0x55 is refused outright. Returns 1 when something was spawned,
  // which scripts branch on.
  std::uint32_t SceneCommandInterpreter::FUN_0025edc8_spawn_by_type()
  {
    const std::uint32_t typeId = FUN_0025c258_evaluate();
    if (halted_ || environment_.entityPool == nullptr)
    {
      return 0;
    }
    if (typeId == kNonSpawningTypeId)
    {
      return 0;
    }

    SpawnRecord &spawnRecord = trace_.beginSpawn();
    spawnRecord.scriptOffset = streamOffset_;
    spawnRecord.typeId = static_cast<std::int32_t>(typeId);

    const std::size_t slot = environment_.entityPool->FUN_00265e28_allocate_and_initialize(
        static_cast<std::int32_t>(typeId), *environment_.descriptors);
    if (slot >= orphen::ported::entity::kEntitySlotCount)
    {
      return 0;
    }

    currentEntity_ = slot;
    spawnRecord.slot = slot;
    spawnRecord.allocated = true;
    spawnRecord.descriptorResolved = environment_.entityPool->slot(slot).modelIndex >= 0;
    return 1;
  }

  // 0x50 (FUN_0025eaf0): like 0x52 but the slot comes from an explicit
  // selection expression and the type from a following raw byte.
  std::uint32_t SceneCommandInterpreter::FUN_0025eaf0_init_selected()
  {
    const std::uint32_t selector = FUN_0025c258_evaluate();
    const std::uint8_t typeId = readU8();
    if (halted_ || environment_.entityPool == nullptr)
    {
      return 0;
    }

    auto *entity = resolveEntity(selector);
    if (entity == nullptr)
    {
      return 0;
    }

    SpawnRecord &spawnRecord = trace_.beginSpawn();
    spawnRecord.scriptOffset = streamOffset_;
    spawnRecord.typeId = typeId;
    spawnRecord.slot = currentEntity_;
    spawnRecord.allocated = true;

    environment_.entityPool->FUN_00229c40_initialize(currentEntity_, typeId, *environment_.descriptors);
    spawnRecord.descriptorResolved = environment_.entityPool->slot(currentEntity_).modelIndex >= 0;
    return 1;
  }

  // FUN_00227070 and the store its callers follow it with: the floor under the
  // current entity goes into +0x4C, with the primitive and flags behind it.
  // False when nothing answered, and then +0x4C keeps the authored z.
  bool SceneCommandInterpreter::FUN_00227070_ground_current_entity(float x, float y, float z)
  {
    if (!environment_.FUN_00227070_sample_ground || environment_.entityPool == nullptr)
    {
      return false;
    }
    auto &entity = environment_.entityPool->slot(currentEntity_);

    // It is handed the entity, and reads +0x28 / +0x58 off it for the scan band
    // -- plus +0x54 and +0x04, which decide whether it samples one point or the
    // four corners of the collision radius. So the sample is the floor *under
    // this entity*, not the nearest surface to sea level.
    const auto height = environment_.FUN_00227070_sample_ground(
        x, y, z, entity.height58, entity.radius54, entity.halfword04, entity.rejectTerrainMask74);
    if (!height.has_value())
    {
      return false;
    }
    entity.groundHeight4c = height->height;
    entity.groundPrimitive0a = height->packedPrimitive;
    entity.flagWord6c = height->terrainFlagsWinning;
    entity.flagWord70 = height->terrainFlagsAll;

    // FUN_00227070 ends with FUN_00228CF0: placed over another entity, the
    // ground is that entity's top.
    const auto support = orphen::ported::entity::FUN_00228cf0_entity_support(
        *environment_.entityPool, currentEntity_, x, y, z, entity.radius54, entity.halfword04);
    if (support.height > height->height)
    {
      entity.groundHeight4c = support.height;
      entity.interactTarget68 = support.slot;
      entity.collisionFlags0c |= 0x0100u;
    }

    // The placement landed inside something: the query answered above the
    // authored z, so the vertical settle will stand this entity on top of it
    // this very frame. FUN_002262c0's embedded-corner push-out is the only
    // thing that undoes it, and it needs DAT_003555d0 up on *this* frame -- one
    // frame later is already too late. Report both so a missed ejection can be
    // told from a mis-timed one.
    if (height->height > z + 0.001f)
    {
      std::cout << "[embed] frame " << environment_.frameNumber << " slot " << currentEntity_
                << " placed at (" << x << ", " << y << ", " << z << ") but the floor there is "
                << height->height << " -- DAT_003555d0="
                << (environment_.DAT_003555d0_collisionGroupMoved ? 1 : 0) << '\n';
    }
    return true;
  }

  // 0x54 / 0x55 (FUN_0025eeb0): entity index then x, y, z, each divided by the
  // script coordinate scale. Index 0x100 means "the current entity". 0x55 also
  // resamples terrain into +0x4C.
  void SceneCommandInterpreter::FUN_0025eeb0_set_entity_position()
  {
    const bool sampleTerrain = (currentOpcode_ == 0x55);

    // The original works out the target *before* the three coordinates are
    // evaluated -- `puVar1 = puGpffffb0d4` on the line after the selector, then
    // the loop, then `puGpffffb0d4 = puVar1` -- because the coordinates are
    // expressions and can select something else on the way through.
    const std::size_t savedCurrent = currentEntity_;
    const std::uint32_t index = FUN_0025c258_evaluate();
    const float x = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    const float y = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    const float z = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    if (halted_)
    {
      return;
    }

    auto *entity = resolveEntityFrom(index, savedCurrent);
    if (entity == nullptr)
    {
      return;
    }

    // FUN_002662e0 writes +0x20/+0x24/+0x28 and mirrors z into +0x4C.
    entity->positionX20 = x;
    entity->positionZ24 = y;
    entity->positionY28 = z;
    entity->groundHeight4c = z;

    const bool grounded = sampleTerrain && FUN_00227070_ground_current_entity(x, y, z);

    // Slot 1 is the camera. Cutscenes end on this: release the camera, then
    // stand the eye 3.2 behind the lead.
    if (currentEntity_ == orphen::ported::entity::kCameraSlot &&
        environment_.DAT_0058c0a8_place_camera_entity)
    {
      environment_.DAT_0058c0a8_place_camera_entity({x, y, z}, entity->groundHeight4c);
    }

    if (SpawnRecord *spawnRecord = trace_.lastSpawn();
        spawnRecord != nullptr && spawnRecord->allocated && spawnRecord->slot == currentEntity_)
    {
      spawnRecord->positioned = true;
      spawnRecord->grounded = grounded;
      spawnRecord->x = x;
      spawnRecord->y = y;
      spawnRecord->z = z;
    }
  }

  // 0x59 (FUN_0025f120): the selected pool slot index, or 0x100 when nothing is
  // selected.
  std::uint32_t SceneCommandInterpreter::FUN_0025f120_get_slot_index()
  {
    return currentEntity_ < orphen::ported::entity::kEntitySlotCount
               ? static_cast<std::uint32_t>(currentEntity_)
               : orphen::ported::entity::kCurrentEntityIndex;
  }

  // 0xAB (FUN_00263148): mode byte then x, y, z. It rebuilds the follower
  // navigation graph from that point, and that is all it does:
  //
  //   0x0026317c  bnez s0 -> skip      mode 0 only: FUN_00257fc0, wipe the graph
  //   0x002631d4  jal FUN_002582d0     the three values over fGpffff8d30
  //
  // FUN_002582d0 runs one ground query at the point (FUN_00227798, into
  // DAT_00354d4e) and floods the graph out from the primitive it finds. Neither
  // callee touches the entity pool or the camera -- this was ported as
  // "teleport the lead", which reset his facing and state and snapped the
  // camera. All eleven retail sites pass the lead's own position (0x53 on
  // slot 0), so the point never looked wrong; s03_e005's hand-back did, with
  // Orphen turned to face +x the moment the cutscene ended.
  void SceneCommandInterpreter::FUN_00263148_rebuild_follower_graph()
  {
    const std::uint8_t mode = readU8();
    const float x = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    const float y = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    const float z = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) / kScriptCoordinateScale;
    if (halted_)
    {
      return;
    }
    if (environment_.FUN_002582d0_rebuild_follower_graph)
    {
      environment_.FUN_002582d0_rebuild_follower_graph(mode == 0, x, y, z);
    }
  }

  std::uint32_t SceneCommandInterpreter::dispatchStandard(std::uint8_t opcode)
  {
    switch (opcode)
    {
    case 0x4D:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_0025e628_process_resource_ids();
      return 0;

    case 0x4E:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_0025e730_push_lookup_entry();
      return 0;

    case 0x36:
    case 0x38:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025d768_read_work_or_flag();

    case 0x37:
    case 0x39:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025d818_write_work_or_flag();

    case 0x3D:
    case 0x3E:
    case 0x3F:
    case 0x40:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025e560_event_flag();

    case 0x4F:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_0025e7c0_process_placements();
      return 0;

    case 0x50:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025eaf0_init_selected();

    case 0x51:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025eb48_set_pw_all();

    case 0x52:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025edc8_spawn_by_type();

    case 0x54:
    case 0x55:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_0025eeb0_set_entity_position();
      return 0;

    case 0x58:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025f0d8_select_slot_by_index();

    case 0x59:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025f120_get_slot_index();

    case 0x5A:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025f150_select_by_record_index();

    case 0x5B:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025f1c8_placement_field();

    case 0x76:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00260318_read_object_register();

    case 0x77:
    case 0x78:
    case 0x79:
    case 0x7A:
    case 0x7B:
    case 0x7C:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00260360_modify_object_register();

    case 0xB8:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_00263cb8_set_camera_distance();
      return 0;

    case 0xB9:
    case 0xBA:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_00263d10_set_global_color();
      return 0;

    case 0xBB:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_00263db0_set_fade_radius_pair();
      return 0;

    case 0xBC:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00263e30_give_item();

    case 0x96:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_002618c0_set_global_rgb();
      return 0;

    case 0x97:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_00261910_set_vector_with_rgb();
      return 0;

    case 0x99:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_00261af0_set_sun_offset();
      return 0;

    // 0x33 (FUN_0025d6f8): inline dialogue. The operand layout is
    // [rel32][text...] -- the dword at the opcode is the jump that skips the
    // text -- so the stream can never desync here no matter what the text
    // contains. FUN_00237b38 gets `streamOffset_ + 4`, the text itself.
    case 0x33:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      if (environment_.FUN_00237b38_start_dialogue)
      {
        environment_.FUN_00237b38_start_dialogue(streamOffset_ + 4);
      }
      FUN_0025c220_relativeJump();
      return 0;
    }

    // 0x34 (FUN_0025d728) and 0x35 (FUN_0025d748): the two predicates a script
    // polls while it waits for a line. No operands.
    case 0x34:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return environment_.FUN_00237c60_dialogue_busy && environment_.FUN_00237c60_dialogue_busy() ? 1u : 0u;

    case 0x35:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return environment_.FUN_00237c70_dialogue_complete && environment_.FUN_00237c70_dialogue_complete() ? 1u : 0u;

    // 0x92 (FUN_00261258): one expression, the ramp index. Submits that ramp's
    // current value scaled back up by DAT_00352c30 (100000.0), which is how a
    // script reads a ramp it armed with 0x90.
    case 0x92:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t index = FUN_0025c258_evaluate();
      if (halted_ || index >= SceneScriptState::kParameterRampCount)
      {
        return 0;
      }
      const float current = environment_.state->DAT_00571de0_ramps[index].current;
      return static_cast<std::uint32_t>(static_cast<std::int32_t>(current * kScriptCoordinateScale));
    }

    // 0x95 (FUN_00261890): no operands. |FUN_00216868()|, the engine RNG.
    //
    // **The absolute value is the whole of FUN_00261890 and it is not optional.**
    // FUN_00216868 returns a full 32-bit word, so half its results are negative,
    // and every arithmetic operator the expression evaluator applies to one --
    // 0x22 divide, 0x24 modulo, 0x14..0x17 compare -- is signed. s01_e013's
    // light flicker is `work[12] = 4 + (rng % 8)` counted down one per frame and
    // ended when it reaches zero: a negative seed counts away from zero and the
    // flicker never stops, which is the whole-screen strobe the room opened with.
    // The port dropped the abs back when the generator was a 15-bit stand-in
    // that could not go negative.
    case 0x95:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::int32_t sample = static_cast<std::int32_t>(
          environment_.FUN_00216868_random ? environment_.FUN_00216868_random() : 0u);
      // `iVar1 = -iVar1` leaves INT_MIN negative in the original too; the cast
      // through the unsigned type is how that wraps without UB here.
      return sample < 0 ? static_cast<std::uint32_t>(0u - static_cast<std::uint32_t>(sample))
                        : static_cast<std::uint32_t>(sample);
    }

    // 0x6C (FUN_0025fca0): two expressions. The first becomes the camera's
    // zoom through FUN_00218230's log2(2x); the second is the rate a later
    // 0x6B would ramp at. This is the opcode that pushes in for a close-up.
    case 0x6C:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::int32_t scaled = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      FUN_0025c258_evaluate(); // the ramp rate, fGpffffb6ec
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_00218230_set_zoom)
      {
        environment_.FUN_00218230_set_zoom(
            orphen::ported::camera::FUN_00218230_zoomLog2(static_cast<float>(scaled) / kScriptCoordinateScale));
      }
      return 0;
    }

    case 0xBE:
      return FUN_00263ee0_call_function_table_entry();

    case 0x90:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00261100_arm_ramp();

    case 0x91:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_002611b8_step_ramp();

    // 0x5C (FUN_0025f238): one expression. Below 0x100 it names a pool slot,
    // otherwise the current selection is destroyed. s01_e012's handoff runs
    // this over work[10..12] to clear away the props it spawned.
    //
    // The whole body is `FUN_00265EC0(entity)`, so this is a full teardown --
    // the dynamic light slot given back and the entity's whole parented subtree
    // destroyed with it -- not the pool's blank-the-slot release. Using the
    // latter left s14_e031 with a second bandana: the scene destroys the
    // close-up bust and expects the cloth hanging off it to go too.
    case 0x5C:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t index = FUN_0025c258_evaluate();
      if (halted_ || !environment_.FUN_00265ec0_destroy_entity)
      {
        return 0;
      }
      const std::size_t slot = index < orphen::ported::entity::kEntitySlotCount
                                   ? static_cast<std::size_t>(index)
                                   : currentEntity_;
      if (slot < orphen::ported::entity::kEntitySlotCount)
      {
        environment_.FUN_00265ec0_destroy_entity(slot);
      }
      return 0;
    }

    // 0x4A (FUN_0025e250): one inline byte, then six expressions over
    // DAT_00352b80 (100000.0). It is the camera's hand-back, not a projection:
    //
    //   - The six values go to DAT_005721b8/bc/c0 and DAT_00355d0c/10/14, the
    //     goal point, height, stop distance and top speed of FUN_002189b0's
    //     chase camera, which opcode 0x4B flies. Twelve of the thirteen 0x4A
    //     sites pass six literal zeroes; s10_e013's 0x1AF7 is the real one.
    //   - It also starts that camera over (cGpffffad31, FUN_00218ea0) and
    //     remembers the eye the last frame was drawn from, DAT_0058be80/84.
    //   - When the byte is non-zero it does FUN_00217e18(0) and then
    //     FUN_00217d70 with the eye fGpffffad28 behind the lead along his
    //     +0x5C facing and raised by distance * sin(uGpffffad24), looking at
    //     his +0x4C + +0x58. That is the same construction FUN_00271220 makes
    //     for the title shot. The lead is pool slot 0 outright -- the handler
    //     reads DAT_0058bed0 and friends, not the current selection.
    //
    // s03_e005 ends both of its drawbridge cutscenes with 0x4A(1, 0...) and
    // then 0x45(0): the cut lands behind Orphen and the release lets the
    // follow camera take over from there.
    case 0x4A:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint8_t snapBehindLead = readU8();
      float value[6]{};
      for (float &component : value)
      {
        component = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) /
                    kScriptCoordinateScale;
      }
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_0025e250_stage_chase_camera)
      {
        environment_.FUN_0025e250_stage_chase_camera({value[0], value[1], value[2]}, value[3],
                                                     value[4], value[5]);
      }
      if (snapBehindLead == 0 || environment_.entityPool == nullptr)
      {
        return 0;
      }
      const auto &lead = environment_.entityPool->slot(0);
      const float facing = lead.facingRadians5c;
      const float distance =
          environment_.fGpffffad28_followDistance ? environment_.fGpffffad28_followDistance() : 0.0f;
      const float pitch =
          environment_.uGpffffad24_followPitch ? environment_.uGpffffad24_followPitch() : 0.0f;
      if (environment_.FUN_00217e18_release_camera)
      {
        environment_.FUN_00217e18_release_camera(false);
      }
      if (environment_.FUN_00217d70_set_manual_camera)
      {
        environment_.FUN_00217d70_set_manual_camera(
            {lead.positionX20 - distance * std::cos(facing),
             lead.positionZ24 - distance * std::sin(facing),
             lead.positionY28 + distance * std::sin(pitch)},
            {lead.positionX20, lead.positionZ24, lead.groundHeight4c + lead.height58});
      }
      return 0;
    }

    // 0x4B (FUN_0025e420): no operands. One frame of the chase camera; true
    // when it has come within its stop distance.
    case 0x4B:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return environment_.FUN_0025e420_step_chase_camera &&
                     environment_.FUN_0025e420_step_chase_camera()
                 ? 1u
                 : 0u;

    // 0x4C (FUN_0025e520): one expression into DAT_0035564c, scaled by
    // DAT_00352b8c (100000.0). DAT_0035564C is gp - 0x492C -- `uGpffffb6dc`,
    // the **camera roll** FUN_0020bec8 feeds the view matrix, the same global
    // 0xBE's storm rolls through FUN_002676d8. It is not a projection
    // distance, and dropping it is what left s01_e012 tilted: the roll/zoom
    // curve at 0x43 banks the camera about 7 degrees for the close-up, and
    // this opcode is how the next shot puts it back level. Both of the
    // scene's uses pass a literal 0 degrees, right after a 0x45 release.
    case 0x4C:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::int32_t scaled = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      if (environment_.set_uGpffffb6dc_roll)
      {
        environment_.set_uGpffffb6dc_roll(static_cast<float>(scaled) / kScriptCoordinateScale);
      }
      return 0;
    }

    case 0x53:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025ee08_read_position();

    // 0x5D (FUN_0025f290): selector, speed and angle. The speed is scaled by
    // DAT_00352BC8 (100000.0), then by 1/32 and the frame's ticks, and pushed
    // along the wrapped angle into the selected entity's +0x30/+0x34 movement
    // request -- not its position, so physics still owns the move. s03_e001's
    // return from s14_e003 walks Sephy off the ledge with it each frame, and
    // the cutscene waits on the flag her script raises once she lands.
    case 0x5D:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::size_t savedCurrent = currentEntity_;
      const std::uint32_t selector = FUN_0025c258_evaluate();
      const std::int32_t speedRaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t angleRaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      resolveEntityFrom(selector, savedCurrent);
      if (currentEntity_ >= orphen::ported::entity::kEntitySlotCount || environment_.entityPool == nullptr)
      {
        return 0;
      }
      const float speed = static_cast<float>(speedRaw) / kScriptCoordinateScale * 0.03125f *
                          static_cast<float>(environment_.frameTicks);
      const float angle = FUN_00216690_wrapAngle(static_cast<float>(angleRaw) / kScriptCoordinateScale);
      auto &entity = environment_.entityPool->slot(currentEntity_);
      entity.desiredDeltaX30 += speed * std::cos(angle);
      entity.desiredDeltaZ34 += speed * std::sin(angle);
      return 0;
    }

    // 0x5E / 0x5F (FUN_0025f380): magnitude and angle in, one cartesian
    // component out -- cos for 0x5E, sin for 0x5F. (FUN_00305130 is cosf and
    // FUN_00305218 is sinf, not the other way round; two files under analyzed/
    // have that pair backwards.)
    case 0x5E:
    case 0x5F:
    {
      const bool useCos = (opcode == 0x5E);
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::int32_t magnitudeRaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t angleRaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      const float magnitude = static_cast<float>(magnitudeRaw) / kScriptCoordinateScale;
      const float angle = FUN_00216690_wrapAngle(static_cast<float>(angleRaw) / kScriptCoordinateScale);
      const float value = magnitude * (useCos ? std::cos(angle) : std::sin(angle));
      return static_cast<std::uint32_t>(static_cast<std::int32_t>(value * kScriptCoordinateScale));
    }

    // 0x60 (FUN_0025f428): three coordinates into FUN_00227798, which is the
    // **terrain height query**, not the 3D magnitude the dispatch table claims.
    // A cutscene uses it to put a mark on the floor.
    case 0x60:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::int32_t rawX = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t rawY = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t rawZ = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      float height = 0.0f;
      if (environment_.terrainHeight)
      {
        // FUN_00227798 writes its z into *both* the feet (+0x2C) and the head
        // (+0x30) of the scan workspace, so the answer is the highest surface
        // at or below that z -- the script picks which storey it means by what
        // it passes here. Dropping the z is what put this scene's cast on the
        // upper deck.
        const float probeZ = static_cast<float>(rawZ) / kScriptCoordinateScale;
        const auto hit = environment_.terrainHeight(static_cast<float>(rawX) / kScriptCoordinateScale,
                                                    static_cast<float>(rawY) / kScriptCoordinateScale,
                                                    probeZ, probeZ);
        if (hit.has_value())
        {
          height = *hit;
        }
      }
      return static_cast<std::uint32_t>(static_cast<std::int32_t>(height * kScriptCoordinateScale));
    }

    case 0xE9:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00265d88_consume_interact();

    case 0xEA:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00265818_focus_index();

    case 0xEB:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00265840_set_focus();

    case 0xEC:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00265880_set_step();

    case 0xED:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_002658b0_get_step();

    case 0xEE:
    case 0xEF:
    case 0xF0:
    case 0xF1:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_002658c0_step_toward_xy();

    case 0xF2:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00265b90_anim_for_duration();

    case 0xF3:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00265c30_anim_until_done();

    case 0xF4:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00265cb0_rotate_toward();

    case 0xF5:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00265d98_promote_state();

    // 0x7D / 0x7E (FUN_00260738): entity index, then an **inline byte** (the
    // channel, 0..2), then the value -- interleaved, so consumeOnly's shape
    // does not fit. Writes a timed parameter track at +0x3C or +0x48; the port
    // has no consumer for those.
    //
    // The arity came out of the disassembly at 0x260754..0x260770, not the
    // decompile: `src/FUN_00260738.c` is hand-annotated and its statements have
    // been reordered, and analyzed/update_entity_timed_parameter.c reads it as
    // three expressions. Consuming three desyncs the stream -- which is how
    // this was found, as an overrun at 0x6099 nine thousand frames in.
    case 0x7D:
    case 0x7E:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t group = FUN_0025c258_evaluate();
      const std::uint8_t channel = readU8();
      const std::int32_t raw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_ || !environment_.FUN_00260738_move_collision_group)
      {
        return 0;
      }
      // Both scales are DAT_00352C08 / DAT_00352C0C = 100000.0, the same
      // divisor every other coordinate operand uses. 0x7D's value additionally
      // goes through FUN_00216690 because it is an angle; 0x7E's does not.
      const float value = static_cast<float>(raw) / kScriptCoordinateScale;
      const bool rotation = opcode == 0x7D;
      environment_.FUN_00260738_move_collision_group(
          group, channel, rotation ? FUN_00216690_wrapAngle(value) : value, rotation);
      return 0;
    }

    // 0x81 / 0x82 (FUN_00260958): the same pair on a sine. The channel becomes
    // sin(phase) + offset, and the phase moves on by `rate` a frame. Group,
    // inline channel byte, rate, offset -- the rate comes first.
    case 0x81:
    case 0x82:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t group = FUN_0025c258_evaluate();
      const std::uint8_t channel = readU8();
      const auto rate = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const auto offset = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (!halted_ && environment_.FUN_00260958_wave_collision_group)
      {
        environment_.FUN_00260958_wave_collision_group(
            group, channel, static_cast<float>(rate) / kScriptCoordinateScale,
            static_cast<float>(offset) / kScriptCoordinateScale, opcode == 0x81);
      }
      return 0;
    }

    // 0x7F / 0x80 (FUN_00260880): the read side of the pair above -- the group
    // index as an expression, then the same inline channel byte, returning the
    // channel scaled back up by fGpffff8ca0 / fGpffff8ca4 (both 100000.0) and
    // truncated by FUN_0030bd20. 0x7F reads the rotation block at +0x3C, 0x80
    // the translation block at +0x48. s14_e001 polls one of these every frame
    // to drive the camera off the crab's own swing.
    case 0x7F:
    case 0x80:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t group = FUN_0025c258_evaluate();
      const std::uint8_t channel = readU8();
      if (halted_ || environment_.map == nullptr || channel > 2)
      {
        return 0;
      }
      const auto &groups = environment_.map->DAT_003556e0_collisionGroups;
      if (group >= groups.size())
      {
        // The original calls FUN_0026bfc0 and stops the process here. The port
        // answers zero: a group index past the end means the scene and the map
        // disagree, which is worth seeing on screen rather than as an exit.
        return 0;
      }
      const orphen::ported::psm2::Vec3 &block =
          (opcode == 0x7F) ? groups[group].rotation : groups[group].translation;
      const float component = (channel == 0) ? block.x : (channel == 1) ? block.y : block.z;
      return static_cast<std::uint32_t>(
          static_cast<std::int32_t>(component * kScriptCoordinateScale));
    }

    // 0x8F (LAB_002610f8): two instructions, `jr ra; lw v0, -0x49b4(gp)` --
    // uGpffffb64c, which is DAT_003555BC, the per-frame tick count. A script
    // reads it to scale its own motion the way every ported stepper does.
    case 0x8F:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return environment_.frameTicks;

    case 0x74:
    case 0x75:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_002601f8_entity_distance_or_angle();

    case 0x41:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025db20_build_camera_path_pair();

    case 0x43:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025de08_build_camera_path();

    case 0x42:
    case 0x44:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025dd60_step_camera_path();

    case 0x56:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025efa8_set_entity_scale();

    case 0x57:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025f010_set_draw_reach();

    case 0x8E:
      noteOpcode(opcode, OpcodeSupport::OperandsOnly);
      return FUN_002610a8_request_scene_change();

    // 0x8D (FUN_00261068): no operands. Leave a battle scene for the field it
    // was entered from, at the spot the player left it.
    case 0x8D:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      if (environment_.FUN_00261068_return_from_battle)
      {
        environment_.FUN_00261068_return_from_battle();
      }
      return 0;

    // 0x8C (FUN_00260F78): six expressions -- section, entry, flags, then the
    // spawn x/y/z scaled by fGpffff8cb8, which is the same 100000 every other
    // coordinate uses. Two of the flag bits act before the request is made:
    // 0x200000 and 0x02; see beginWarpFade. The whole thing is gated on
    // iGpffffb27c, which is DAT_003551EC: nothing happens while an earlier
    // request is waiting to be spent, so a script that repeats the opcode every
    // frame does not keep restarting the fade.
    case 0x8C:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const auto section = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const auto entry = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::uint32_t flags = FUN_0025c258_evaluate();
      const float spawnX = scaledOperand();
      const float spawnY = scaledOperand();
      const float spawnZ = scaledOperand();
      if (halted_)
      {
        return 0;
      }
      if (warpPending())
      {
        return 0;
      }
      beginWarpFade(flags);
      trace_.recordSceneChange(entry);
      if (environment_.FUN_0022b2c0_request_map_change)
      {
        environment_.FUN_0022b2c0_request_map_change(
            section, entry, flags, orphen::ported::psm2::Vec3{spawnX, spawnY, spawnZ});
      }
      return 0;
    }

    // 0x8A (FUN_00260D30): five expressions -- departure floor mask, section,
    // entry, flags, arrival floor mask. While the lead stands on floor with a
    // departure bit it asks for the map change and answers 1. Bit 0x10 is
    // forced into the flags, which is what makes the load resolve the arrival
    // mask into a position. s03_e003's new pathway leaves for s08_e015 by it.
    case 0x8A:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t departMask = FUN_0025c258_evaluate();
      const auto section = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const auto entry = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::uint32_t flags = FUN_0025c258_evaluate();
      const std::uint32_t arriveMask = FUN_0025c258_evaluate();
      if (halted_ || warpPending() || !leadStandsOnWarpFloor(departMask, flags))
      {
        return 0;
      }
      beginWarpFade(flags);
      trace_.recordSceneChange(entry);
      if (environment_.FUN_0022b298_request_map_change_to_floor)
      {
        environment_.FUN_0022b298_request_map_change_to_floor(section, entry, flags | 0x10u,
                                                              departMask, arriveMask);
      }
      return 1;
    }

    // 0x8B (FUN_00260E30): 0x8A's gate in front of 0x8C's request -- floor
    // mask, section, entry, flags, then the spawn x/y/z over 100000.
    case 0x8B:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t departMask = FUN_0025c258_evaluate();
      const auto section = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const auto entry = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::uint32_t flags = FUN_0025c258_evaluate();
      const float spawnX = scaledOperand();
      const float spawnY = scaledOperand();
      const float spawnZ = scaledOperand();
      if (halted_ || warpPending() || !leadStandsOnWarpFloor(departMask, flags))
      {
        return 0;
      }
      beginWarpFade(flags);
      trace_.recordSceneChange(entry);
      if (environment_.FUN_0022b2c0_request_map_change)
      {
        environment_.FUN_0022b2c0_request_map_change(
            section, entry, flags, orphen::ported::psm2::Vec3{spawnX, spawnY, spawnZ});
      }
      return 1;
    }



    case 0x64:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025f700_detach_from_bone();

    case 0x89:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00260ce0_set_overlay_colour();

    case 0xA7:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00261fd8_retag_map_primitives();

    // 0x88 (FUN_00260cc0): no operands. Steps fade bank 0 and returns whether it
    // has bottomed out, which is the completion test s01_e012's handoff polls.
    case 0x88:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return environment_.DAT_00571dc0_screenFade != nullptr &&
                     environment_.DAT_00571dc0_screenFade->FUN_0025d2f8_step_fade_in(
                         environment_.frameTicks)
                 ? 1u
                 : 0u;

    case 0x45:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025dfc8_release_camera();

    case 0x46:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025dff0_set_manual_camera();

    // 0x47 (FUN_0025e0e8) and 0x48 (FUN_0025e170): one xyz triplet each,
    // divided by DAT_00352b78 / DAT_00352b7c -- both 100000.0, the same
    // kScriptCoordinateScale 0x46 uses. 0x47 is the eye, 0x48 the look-at.
    case 0x47:
    case 0x48:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const bool isEye = (opcode == 0x47);
      float component[3]{};
      for (float &value : component)
      {
        value = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) /
                kScriptCoordinateScale;
      }
      if (halted_)
      {
        return 0;
      }
      const orphen::ported::psm2::Vec3 point{component[0], component[1], component[2]};
      if (isEye)
      {
        if (environment_.FUN_00217d40_set_eye)
        {
          environment_.FUN_00217d40_set_eye(point);
        }
      }
      else if (environment_.FUN_00217d10_set_look_at)
      {
        environment_.FUN_00217d10_set_look_at(point);
      }
      return 0;
    }

    case 0x3A:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025dab8_backup_map_coordinates();

    case 0x3B:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025da78_map_coordinates();

    case 0x3C:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025daf8_set_map_prop_bank();

    case 0xE5:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_002651a0_load_background_model();

    case 0xE6:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00265200_set_background_slot();

    case 0xE7:
    case 0xE8:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00265290_get_or_set_gate_mask();

    case 0x61:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025f4b8_test_lead_flag_word();

    case 0x62:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025f548_find_entity_by_tag();

    case 0x63:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_0025f5d8_attach_and_place_entity();
      return 0;

    case 0x66:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_0025f950_convert_to_npc();
      return 0;

    case 0xB0:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00263630_swap_lead_with_selected();

    case 0xB1:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_00263878_clear_bone_override();
      return 0;

    case 0xB2:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_002638d8_set_bone_scale();
      return 0;

    case 0xB3:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_00263978_set_bone_translation();
      return 0;

    case 0xB4:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_00263a58_set_bone_pose_field();
      return 0;

    case 0xB7:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_00263c58_set_entity_short_and_word();
      return 0;

    // 0xB6 (FUN_00263C10): selector and role. It selects the entity through
    // FUN_0025D6C0 and **tail-returns FUN_0020DD78** -- the first submesh whose
    // +0x0B low nibble equals the role, or 0 -- so it is a value, not the
    // "clear anim slot" an old note called it. s03_e006 feeds it straight into
    // 0x141 as the bone to attach to: `attach_prop_bone(0, 0xB6(0, 7), ...)`.
    //
    // FUN_0020DD78 compares the nibble against the whole argument, so a role
    // above 0xF never matches and answers 0.
    case 0xB6:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::size_t savedCurrent = currentEntity_;
      const std::uint32_t selector = FUN_0025c258_evaluate();
      const std::uint32_t role = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      resolveEntityFrom(selector, savedCurrent);
      if (role > 0x0Fu || currentEntity_ >= orphen::ported::entity::kEntitySlotCount ||
          !environment_.FUN_0020dd78_bone_for_role)
      {
        return 0;
      }
      return static_cast<std::uint32_t>(
          environment_.FUN_0020dd78_bone_for_role(currentEntity_, static_cast<std::uint8_t>(role)));
    }

    // 0xB5 (FUN_00263b18): three expressions -- an object selector, a bone
    // index, and a **work-memory index**, which the original asserts is 3..0x82.
    // It bakes that bone's world origin into three consecutive work words,
    // scaled by fGpffff8d40 (0x00352CB0, 100000.0) and truncated the way the
    // EE's FPU does.
    //
    // `iGpffffb0f0` and `DAT_00355060` are the same pointer: FUN_00242C40 spells
    // the battle's script variable 25 as `*(int *)(iGpffffb0f0 + 100)`, which is
    // work[25]. So this writes the same array 0x36/0x37 read and write, and a
    // script can sample a bone and then do arithmetic on the result.
    //
    // The local point handed to FUN_0020DC88 is a zeroed 0x20-byte block, so the
    // sample is the bone origin itself, not an offset from it.
    case 0xB5:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::size_t savedCurrent = currentEntity_;
      const std::uint32_t selector = FUN_0025c258_evaluate();
      const auto bone = static_cast<int>(FUN_0025c258_evaluate());
      const auto workIndex = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      // `uVar2 = uGpffffb0d4` in the original's first instruction, handed to
      // FUN_0025D6C0 after the three expressions.
      auto *entity = resolveEntityFrom(selector, savedCurrent);
      if (entity == nullptr || !environment_.FUN_0020dc88_bone_point ||
          currentEntity_ >= orphen::ported::entity::kEntitySlotCount)
      {
        return 0;
      }
      const auto world = environment_.FUN_0020dc88_bone_point(currentEntity_, bone,
                                                              orphen::ported::psm2::Vec3{0.0f, 0.0f,
                                                                                         0.0f});
      if (!world.has_value())
      {
        return 0;
      }
      // Three consecutive words; the original range-checks the base only, so a
      // base of 0x82 would run one word past the array. The port clamps instead
      // of writing out of bounds.
      const float axis[3] = {world->x, world->y, world->z};
      SceneScriptState &state = *environment_.state;
      for (std::int32_t lane = 0; lane < 3; ++lane)
      {
        const std::int32_t at = workIndex + lane;
        if (at < 0 || static_cast<std::size_t>(at) >= SceneScriptState::kWorkWordCount)
        {
          continue;
        }
        state.DAT_00355060_work[static_cast<std::size_t>(at)] = static_cast<std::uint32_t>(
            static_cast<std::int32_t>(axis[lane] * kFGpffff8d40_boneSampleScale));
      }
      return 0;
    }

    case 0x6D:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_0025fd10_set_player_lock();

    case 0x70:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00260038_angle_to_lead();

    case 0x71:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00260080_distance_to_lead();

    // 0x6E (FUN_0025fe98): the angle from (x2, y2) to (x1, y1). Four
    // expressions in stream order x1, y1, x2, y2, and the subtraction runs
    // first-minus-second, so this points *from* the later pair to the earlier
    // one. FUN_00305408 is atan2f(y, x) -- the same order FUN_002658c0 calls it
    // with -- and the result is wrapped before being scaled back.
    case 0x6E:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::int32_t firstX = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t firstY = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t secondX = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t secondY = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      const float deltaY = (static_cast<float>(firstY) - static_cast<float>(secondY)) / kScriptCoordinateScale;
      const float deltaX = (static_cast<float>(firstX) - static_cast<float>(secondX)) / kScriptCoordinateScale;
      const float angle = FUN_00216690_wrapAngle(std::atan2(deltaY, deltaX));
      return static_cast<std::uint32_t>(static_cast<std::int32_t>(angle * kScriptCoordinateScale));
    }

    // 0x6F (FUN_0025ff58): the flat distance between (x1, y1) and (x2, y2).
    // Same four-expression shape as 0x6E, each over fGpffff8c80 (0x00352BF0,
    // 100000.0 -- a separate gp word from 0x6E's, same value), then
    // sqrt(dx*dx + dy*dy) scaled back and truncated by FUN_0030bd20.
    case 0x6F:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::int32_t firstX = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t firstY = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t secondX = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t secondY = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      const float deltaX = static_cast<float>(firstX) / kScriptCoordinateScale -
                           static_cast<float>(secondX) / kScriptCoordinateScale;
      const float deltaY = static_cast<float>(firstY) / kScriptCoordinateScale -
                           static_cast<float>(secondY) / kScriptCoordinateScale;
      const float distance = std::sqrt(deltaY * deltaY + deltaX * deltaX);
      return static_cast<std::uint32_t>(static_cast<std::int32_t>(distance * kScriptCoordinateScale));
    }

    // 0x72 (FUN_002600c8): ease an angle toward another, one frame's worth.
    // Three expressions -- from, to, rate -- and the result is the *step* to
    // apply, not the new angle: FUN_0023a320 returns the capped, dead-zoned
    // difference. The rate is per-second-ish, scaled by the frame's tick count
    // exactly the way the walk opcodes scale their pace.
    case 0x72:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::int32_t fromRaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t toRaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t rateRaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      const float from = FUN_00216690_wrapAngle(static_cast<float>(fromRaw) / kScriptCoordinateScale);
      const float to = FUN_00216690_wrapAngle(static_cast<float>(toRaw) / kScriptCoordinateScale);
      const float rate = (static_cast<float>(rateRaw) / kScriptCoordinateScale) * 0.03125f *
                         static_cast<float>(environment_.frameTicks);
      // FUN_0023a320, inline: the actor loop has the same four lines but keeps
      // them in its own translation unit. DAT_003525f0 is the half-degree dead
      // zone that stops a turn rather than letting it jitter around the target.
      const float difference = FUN_00216690_wrapAngle(to - from);
      float step = 0.0f;
      if (difference > kTurnDeadzone)
      {
        step = std::min(difference, rate);
      }
      else if (difference < -kTurnDeadzone)
      {
        step = std::max(difference, -rate);
      }
      return static_cast<std::uint32_t>(static_cast<std::int32_t>(step * kScriptCoordinateScale));
    }

    // 0x73 (FUN_00260188): the shortest signed angle from a to b.
    // FUN_002166e8 is `FUN_00216690(b - a)` and nothing more.
    case 0x73:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::int32_t fromRaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t toRaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      const float delta = FUN_00216690_wrapAngle(static_cast<float>(toRaw) / kScriptCoordinateScale -
                                                 static_cast<float>(fromRaw) / kScriptCoordinateScale);
      return static_cast<std::uint32_t>(static_cast<std::int32_t>(delta * kScriptCoordinateScale));
    }

    // 0x94 (FUN_002612e0): the camera shake, not audio positioning -- the
    // dispatch table's name came from FUN_0022dcf0 sitting in the sound file
    // and tail-calling FUN_0023baf8, which is `jr $ra; nop` in retail.
    //
    // Magnitude first, divided by DAT_00352c34 (100000, the same scale every
    // other world-space operand uses), then the duration in ticks. The second
    // expression is read back as a **halfword** at 0x00261304 (`lhu 4($sp)`)
    // and sign-extended, so only its low 16 bits reach FUN_0022dcf0.
    //
    // s01_e012 fires it from subproc 4174 alongside cue 702, four times on the
    // scheduler stream at 0xD860, with magnitude 0.3 and 200 ticks -- about
    // six frames of a decaying vertical jolt under the "Wha-what's that!?"
    // exchange at the end of the scene.
    case 0x94:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t magnitudeRaw = FUN_0025c258_evaluate();
      const std::uint32_t durationRaw = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      const float magnitude =
          static_cast<float>(static_cast<std::int32_t>(magnitudeRaw)) / kScriptCoordinateScale;
      const auto duration = static_cast<std::int16_t>(static_cast<std::uint16_t>(durationRaw));
      if (environment_.FUN_0022dcf0_shake_camera)
      {
        environment_.FUN_0022dcf0_shake_camera(magnitude, duration);
      }
      return 0;
    }

    // 0xDE (FUN_00264f50): two expressions -- a strength and a pattern offset --
    // into FUN_0023bbd8, which starts a controller vibration pattern on one of
    // four channels at DAT_00571b50 (FUN_0023bd00 feeds them to the pad
    // actuators at DAT_00571a40). The port has no rumble, so the operands are
    // consumed and the effect is not; see port/docs/scene-script.md.
    case 0xDE:
      noteOpcode(opcode, OpcodeSupport::OperandsOnly);
      return consumeOnly(opcode, 2);

    // 0xDF (FUN_00264fa0): FUN_0025d5b8, the battle logo into pool slot 5,
    // which it also selects. The US scripts only reach it when
    // --battle-logo has re-enabled a call; see original_battle_logo.h.
    case 0xDF:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      if (environment_.entityPool != nullptr && environment_.descriptors != nullptr)
      {
        currentEntity_ = orphen::ported::entity::FUN_0025d5b8_spawn_battle_logo(*environment_.entityPool,
                                                                                *environment_.descriptors);
      }
      return 0;

    // 0xE0 (FUN_00264fc0): release the logo and park its type word at -2. No
    // script in either version calls it.
    case 0xE0:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      if (environment_.entityPool == nullptr)
      {
        return 0;
      }
      auto &logo = environment_.entityPool->slot(orphen::ported::entity::kBattleLogoSlot);
      if (logo.typeId00 > 0)
      {
        if (environment_.FUN_00265ec0_destroy_entity)
        {
          environment_.FUN_00265ec0_destroy_entity(orphen::ported::entity::kBattleLogoSlot);
        }
        logo.typeId00 = orphen::ported::entity::kBattleLogoReleased;
      }
      return 0;
    }

    case 0x85:
    case 0x87:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00260c20_dispatch_rgb_event();

    case 0x86:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00260ca0_advance_fade();

    case 0xE1:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00265000_boot_party_for_battle();

    case 0x9D:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00261cb8_install_slot();

    case 0x9E:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00261d18_clear_slot();

    case 0x9F:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00261d88_slot_occupied();

    case 0xA0:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00261de0_find_free_slot();

    case 0xA1:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00261e30_arm_event_channel();

    case 0xA2:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00261ea8_clear_event_channel();

    case 0xA3:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00261f08_read_event_channel();

    case 0xAC:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_002631f0_bind_party_slot();

    case 0xAD:
    case 0xAE:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00263498_release_party_slot();

    case 0xAF:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_002635c0_select_party_member();

    case 0xA8:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00262f38_install_lead_slot();

    case 0xA9:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00262f80_step_lead_toward();

    case 0xAA:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00263118_clear_lead_slot();

    case 0xAB:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_00263148_rebuild_follower_graph();
      return 0;

    // ---- operands consumed, effect not modelled ----------------------------
    //
    // Each arity below is read out of the matching src/FUN_*.c, never guessed.
    // The scene keeps running past these and --scr-report names every one.

    // 0x9A (FUN_00261b80): eight expressions -- a track index, two colour
    // triples and a duration -- into FUN_0025d408.
    case 0x9A:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      FUN_00261b80_arm_fade_track();
      return 0;

    // 0xA4 / 0xA6 (FUN_00261f60): one expression, then one *inline* byte.
    //
    // The dispatch table files call these "audio_submit". They are not audio.
    // FUN_0022dbc8 and FUN_0022dc68 walk the map's primitive array --
    // DAT_00355688 records of 0x78 bytes at DAT_003556b0, the same ones
    // FUN_00209140 culls and FUN_002262c0 collides against -- and for every
    // record whose +0x04 terrain word intersects the mask, they flip a bit:
    // 0xA4 ORs 0x20 into the parallel 0x80-byte GS packet's +0x70, and 0xA6
    // sets or clears 0x800 in the record's own word 0. That is a script turning
    // map geometry on and off.
    //
    // Worth modelling once the report says a scene depends on it; the port's
    // visibility pass already owns both arrays. Consumed rather than modelled
    // for now because the animatic is about who moves where, and because the
    // operand widths are unambiguous either way.
    // 0xA4 / 0xA6 (FUN_00261f60): a group mask and an inline on/off byte. Not
    // audio, whatever the analyzed filename says -- FUN_0022dbc8 and
    // FUN_0022dc68 walk the map's primitive tables and flip one bit each.
    // Together they open and close a door: 0xA4 the geometry, 0xA6 the
    // collision. See ScriptEnvironment for the bits.
    case 0xA4:
    case 0xA6:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t groupMask = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      const std::uint8_t enableByte = readU8();
      if (opcode == 0xA4)
      {
        if (environment_.FUN_0022dbc8_show_map_primitives)
        {
          environment_.FUN_0022dbc8_show_map_primitives(groupMask, enableByte != 0);
        }
      }
      else if (environment_.FUN_0022dc68_enable_map_terrain)
      {
        environment_.FUN_0022dc68_enable_map_terrain(groupMask, enableByte != 0);
      }
      return 0;
    }

    // 0x9B (FUN_00261c38): one expression into FUN_0025d480. Ghidra types the
    // handler `void`, but it ends on the call and never touches `v0`, so
    // FUN_0025d480's "finished" reaches the script -- which branches on it.
    case 0x9B:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t track = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      return environment_.state->DAT_00572078_fadeTracks.FUN_0025d480_step(track,
                                                                           environment_.frameTicks)
                 ? 1u
                 : 0u;
    }

    // 0xBF / 0xC0 (FUN_00263f28): four expressions -- r, g, b, radius. Both go
    // through the same body; only the allocator differs.
    case 0xBF:
    case 0xC0:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return static_cast<std::uint32_t>(FUN_00263f28_allocate_light());

    // 0x9C (FUN_00261c60): one expression (the track) then one inline byte (the
    // channel, which the original diagnoses above 2). It *reads* the track's
    // current colour -- FUN_0025d590 is a one-line load, not a configure, which
    // the dispatch-table note calls "bind a track/mode combination". The script
    // passes three of these straight into 0x97's or 0xC3's colour operands.
    case 0x9C:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t track = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      const std::uint8_t channel = readU8();
      return environment_.state->DAT_00572078_fadeTracks.FUN_0025d590_channel(track, channel);
    }

    // 0xC2 (FUN_00264148): two expressions -- a light slot and an alpha byte.
    // Note the original does *not* range-check this one, unlike every other
    // member of the family; the port clamps rather than writing past the table.
    case 0xC2:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t slot = FUN_0025c258_evaluate();
      const std::uint32_t alpha = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      environment_.state->DAT_00343888_lights.slot(slot).alpha = static_cast<std::uint8_t>(alpha);
      return 0;
    }

    // The dynamic light slots, DAT_00343888..DAT_00343898, sixteen entries of
    // five words. The port's renderer takes its lighting from the scene
    // environment block and has nowhere to put these, so the whole family is
    // consumed and counted together:
    //
    //   0xC1 FUN_00263fe8  8  bind a light to an entity bone
    //   0xC3 FUN_00264190  4  slot, r, g, b
    //   0xC4 FUN_00264218  2  slot, intensity
    //   0xC5 FUN_00264298  4  slot, x, y, z
    //   0xC6 FUN_00264360  2  slot, entity -- copy that entity's position
    //   0xC7 FUN_002643f0  1  slot -- intensity to zero
    // 0xC1 stays operands-only. It is the one member of the family that is not
    // a plain table write: it selects an entity, claims that entity's own light
    // index at +0x195 if it has none, and runs the offset through FUN_0020dc88
    // -- the attachment-chain matrix walk -- to place the light on a bone. The
    // port has the bone palettes but not that walk on this path, and neither
    // scene calls it, so modelling it would be untested code.
    case 0xC1:
      noteOpcode(opcode, OpcodeSupport::OperandsOnly);
      return consumeOnly(opcode, 8);

    case 0xC3:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t slot = FUN_0025c258_evaluate();
      const std::uint32_t red = FUN_0025c258_evaluate();
      const std::uint32_t green = FUN_0025c258_evaluate();
      const std::uint32_t blue = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      auto &light = environment_.state->DAT_00343888_lights.slot(slot);
      light.red = static_cast<std::uint8_t>(red);
      light.green = static_cast<std::uint8_t>(green);
      light.blue = static_cast<std::uint8_t>(blue);
      return 0;
    }

    case 0xC5:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t slot = FUN_0025c258_evaluate();
      const float x = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) /
                      kScriptCoordinateScale;
      const float y = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) /
                      kScriptCoordinateScale;
      const float z = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) /
                      kScriptCoordinateScale;
      if (halted_)
      {
        return 0;
      }
      auto &light = environment_.state->DAT_00343888_lights.slot(slot);
      light.x = x;
      light.y = y;
      light.z = z;
      return 0;
    }

    case 0xC4:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t slot = FUN_0025c258_evaluate();
      const float radius = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) /
                           kScriptCoordinateScale;
      if (halted_)
      {
        return 0;
      }
      environment_.state->DAT_00343888_lights.slot(slot).radius = radius;
      environment_.state->DAT_00343888_lights.noteRadius(slot, radius);
      return 0;
    }

    // 0xC6 (FUN_00264360): slot, then an entity selector. The original latches
    // DAT_00355044 into a local *before* evaluating the operands and re-reads
    // it after FUN_0025d6c0 -- the first read is only the fallback handed to the
    // selector for the 0x100 "keep the current one" case, and the position
    // copied is the newly selected entity's.
    case 0xC6:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t slot = FUN_0025c258_evaluate();
      const std::uint32_t selector = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (const orphen::ported::entity::OriginalEntity *source = resolveEntity(selector))
      {
        auto &light = environment_.state->DAT_00343888_lights.slot(slot);
        light.x = source->positionX20;
        light.y = source->positionZ24;
        light.z = source->positionY28;
      }
      return 0;
    }

    case 0xC7:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t slot = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      environment_.state->DAT_00343888_lights.slot(slot).radius = 0.0f;
      return 0;
    }

    // 0xE2 (FUN_002650E0): `DAT_003556FC = expr / DAT_00352CD0`, and that
    // divisor is the same 100000 every coordinate operand uses. The global has
    // a consumer after all -- it is the water line the burning-ship effects
    // stand on, read by FUN_002ED3E0 and FUN_002ED9A0 through the gp name
    // fGpffffb78c. See ported/entity/original_ship_fire.h.
    case 0xE2:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const float value = scaledOperand();
      if (halted_)
      {
        return 0;
      }
      environment_.state->DAT_003556fc_effectGroundZ = value;
      return 0;
    }

    // 0xCA (FUN_00264500): DAT_00355700, the cap on every map primitive's fade.
    // 3 takes the whole map away and leaves the characters in black, which is
    // s01_e015's flashback; 0 brings it back.
    case 0xCA:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const auto cap = static_cast<std::uint8_t>(FUN_0025c258_evaluate());
      if (!halted_ && environment_.DAT_00355700_globalFadeCap != nullptr)
      {
        *environment_.DAT_00355700_globalFadeCap = cap;
      }
      return 0;
    }

    // Single-value stores into globals the port has no consumer for.
    //
    //   0xD6 FUN_00264d68  renderer byte uGpffffb08c
    //   0xE3 FUN_00265120  DAT_00355641, which s01_e012 clears on its way out
    case 0xD6:
    case 0xE3:
      noteOpcode(opcode, OpcodeSupport::OperandsOnly);
      return consumeOnly(opcode, 1);

    // 0xCB (FUN_00264528): the first active entity standing on ground whose +0x6C
    // word overlaps the mask. It is left selected and its slot returned; with
    // nobody there the selection stays and the answer is -1. s10_e012 compares
    // the answer with 0, so only the lead can press its floor button.
    case 0xCB:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t mask = FUN_0025c258_evaluate();
      if (halted_ || environment_.entityPool == nullptr)
      {
        return 0xFFFFFFFFu;
      }
      for (std::size_t slot = 0; slot < orphen::ported::entity::kEntitySlotCount; ++slot)
      {
        const auto &candidate = environment_.entityPool->slot(slot);
        if (static_cast<int>(environment_.entityPool->status(slot)) > 0 && (candidate.collisionFlags0c & 1u) != 0 &&
            (candidate.flagWord6c & mask) != 0)
        {
          currentEntity_ = slot;
          return static_cast<std::uint32_t>(slot);
        }
      }
      return 0xFFFFFFFFu;
    }

    // 0xDA (FUN_00264EA0): one expression, its low byte into cGpffffb6f0 --
    // which texture the 0x3E shine pass reads (page 9 at zero, the displayed
    // framebuffer otherwise). See SceneScriptState::cGpffffb6f0_shineSource.
    case 0xDA:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t value = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      environment_.state->cGpffffb6f0_shineSource = static_cast<std::uint8_t>(value & 0xFFu);
      return 0;
    }

    // 0xC8 (FUN_00264448) and 0xC9 (FUN_00264470): the screen smear.
    //
    // Neither is a text or palette opcode, which is what the dispatch table
    // used to call them. They write DAT_00355661 and the five transform shorts
    // at DAT_00343878, which is FUN_00201a38's whole input -- see
    // ported/render/original_frame_feedback.h.
    case 0xC8:
    case 0xC9:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return FUN_00264448_set_frame_feedback();

    // 0xD8 (FUN_00264DE8): a stream offset and one expression, stored as the
    // terrain-hazard respawn's damage record. See iGpffffb0b8_hazardRecordSet.
    // PortRuntime::FUN_00255e40_respawn_from_hazard reads it.
    case 0xD8:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t offset = FUN_0025c1d0_readStreamU32();
      const std::uint32_t value = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      environment_.state->iGpffffb0b8_hazardRecordSet = true;
      environment_.state->iGpffffb0b8_hazardRecordOffset = offset;
      environment_.state->uGpffffb0bc_hazardRecordValue = static_cast<std::uint16_t>(value);
      return 0;
    }

    // 0xD9 (FUN_00264E30): a selector and a stream offset. Makes a map-streamed
    // prop breakable: +0x1A8 = the breakage table (see breakTable1a8), +0x04
    // loses 0x10 so the hit tests stop skipping it, and +0x02 gains 0x2000, the
    // bit a player-side attack's target mask looks for.
    //
    // **The writes land on the entity selected before the opcode ran**, not on
    // the one the selector picks: the original latches DAT_00355044 into s0
    // first and writes through s0 after FUN_0025d6c0. s03_e001 passes 0x100,
    // where the two are the same.
    case 0xD9:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::size_t savedEntity = currentEntity_;
      const std::uint32_t selector = FUN_0025c258_evaluate();
      const std::uint32_t tableOffset = FUN_0025c1d0_readStreamU32();
      if (halted_)
      {
        return 0;
      }
      if (selector != orphen::ported::entity::kCurrentEntityIndex)
      {
        if (selector < orphen::ported::entity::kEntitySlotCount)
        {
          currentEntity_ = selector;
        }
      }
      else
      {
        currentEntity_ = savedEntity;
      }
      if (environment_.entityPool == nullptr ||
          savedEntity >= orphen::ported::entity::kEntitySlotCount)
      {
        return 0;
      }
      auto &prop = environment_.entityPool->slot(savedEntity);
      prop.breakTable1a8 = tableOffset;
      prop.halfword04 = static_cast<std::uint16_t>(prop.halfword04 & 0xFFEFu);
      prop.descriptorFlags02 = static_cast<std::uint16_t>(prop.descriptorFlags02 | 0x2000u);
      return 0;
    }

    // 0xCE (FUN_00264700): a selector, then FUN_0026BF38(DAT_00355044) -- and
    // FUN_0026BF38 is a bare `jr ra; nop` in the retail build, a hook with its
    // body compiled out. All the opcode does is select.
    case 0xCE:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::size_t savedEntity = currentEntity_;
      const std::uint32_t selector = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (selector != orphen::ported::entity::kCurrentEntityIndex)
      {
        if (selector < orphen::ported::entity::kEntitySlotCount)
        {
          currentEntity_ = selector;
        }
      }
      else
      {
        currentEntity_ = savedEntity;
      }
      return 0;
    }

    // 0xCF (FUN_00264740): a selector and an inline u32, a blob offset. The
    // selector picks DAT_00355044 through FUN_0025d6c0, and FUN_002148a8 runs
    // the selected entity's swept hit test with `script base + offset` as its
    // parameter pointer -- the same four bytes FUN_00216078 copies out of
    // SCR.BIN 0xBE for a weapon, only kept in the scene's own blob. s05_e011's
    // hazards run it every frame.
    case 0xCF:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::size_t savedCurrent = currentEntity_;
      const std::uint32_t selector = FUN_0025c258_evaluate();
      const std::uint32_t offset = FUN_0025c1d0_readStreamU32();
      if (halted_)
      {
        return 0;
      }
      resolveEntityFrom(selector, savedCurrent);
      if (currentEntity_ >= orphen::ported::entity::kEntitySlotCount || offset + 4u > blob_.size())
      {
        return 0;
      }
      const std::uint32_t packed = static_cast<std::uint32_t>(blob_[offset]) |
                                   (static_cast<std::uint32_t>(blob_[offset + 1]) << 8) |
                                   (static_cast<std::uint32_t>(blob_[offset + 2]) << 16) |
                                   (static_cast<std::uint32_t>(blob_[offset + 3]) << 24);
      // FUN_00264740 ends on the jal, so v0 is still FUN_002148A8's contact
      // count when it returns -- Ghidra types it void, but the script reads it.
      // s05_e011's hazards branch on it.
      if (environment_.FUN_002148a8_script_hit_test)
      {
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(
            environment_.FUN_002148a8_script_hit_test(currentEntity_, packed)));
      }
      return 0;
    }

    // 0xD0 (FUN_00264790): a selector, then FUN_00215E48 on that entity --
    // forget everything its swept hit test has already struck, so the next
    // 0xCF can hit the same victim again.
    case 0xD0:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::size_t savedCurrent = currentEntity_;
      const std::uint32_t selector = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      resolveEntityFrom(selector, savedCurrent);
      if (currentEntity_ < orphen::ported::entity::kEntitySlotCount && environment_.entityPool != nullptr)
      {
        orphen::ported::entity::FUN_00215e48_clear_hit_set(environment_.entityPool->slot(currentEntity_));
      }
      return 0;
    }

    // 0xD2 (FUN_00264858): an offset into the blob, a width byte, and the
    // value of `width` bytes read there, little endian. A width outside 1..4 is
    // an assert (FUN_0026bfc0(0x34d368)) and reads 0. s03_e002 reads back the
    // entity index its 0xD3 stored at 0x2424.
    case 0xD2:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t offset = FUN_0025c258_evaluate();
      const std::uint8_t width = readU8();
      if (halted_)
      {
        return 0;
      }
      if (static_cast<std::uint8_t>(width - 1u) >= 4u)
      {
        std::cerr << "[scr] 0xD2: width " << static_cast<int>(width) << " is not 1..4\n";
        return 0;
      }
      if (static_cast<std::size_t>(offset) + width > blob_.size())
      {
        std::cerr << "[scr] 0xD2: offset 0x" << std::hex << offset << std::dec
                  << " is outside the blob\n";
        return 0;
      }
      std::uint32_t value = 0;
      for (std::uint32_t i = 0; i < width; ++i)
      {
        value |= static_cast<std::uint32_t>(blob_[offset + i]) << (8u * i);
      }
      return value;
    }

    // 0xD3 (FUN_002648F8): an offset into the blob, a width byte, and a value
    // whose low `width` bytes are written there, little endian. A width outside
    // 1..4 asserts (FUN_0026bfc0(0x34d388)) and the loop still runs `width`
    // times -- none for 0. s03_e002 stores the record-1 entity's index at
    // 0x2424 for the 0x80-floor cutscene's later 0xD2 reads.
    case 0xD3:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t offset = FUN_0025c258_evaluate();
      const std::uint8_t width = readU8();
      std::uint32_t value = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (static_cast<std::uint8_t>(width - 1u) > 3u)
      {
        std::cerr << "[scr] 0xD3: width " << static_cast<int>(width) << " is not 1..4\n";
      }
      if (static_cast<std::size_t>(offset) + width > blob_.size())
      {
        std::cerr << "[scr] 0xD3: offset 0x" << std::hex << offset << std::dec
                  << " is outside the blob\n";
        return 0;
      }
      for (std::uint32_t i = 0; i < width; ++i)
      {
        blob_[offset + i] = static_cast<std::uint8_t>(value);
        value >>= 8;
      }
      return 0;
    }

    // 0xD7 FUN_00264d90  a palette slot and its byte.
    case 0xD7:
      noteOpcode(opcode, OpcodeSupport::OperandsOnly);
      return consumeOnly(opcode, 2);

    // 0xD4 (0x00264998, no Ghidra function): no operands, `uGpffffb68a & 0x40`
    // -- was Cross pressed this frame. s03_e003 uses it to let the player start
    // Sephy's climb from the foot of the vines.
    case 0xD4:
      noteOpcode(opcode, OpcodeSupport::Modelled);
      return environment_.uGpffffb68a_pressedActions & 0x40u;

    // 0xD5 (FUN_00264d40): one expression, its low byte into uGpffffb084. Not
    // a renderer mode as this note used to say: its only reader is type 0x6B's
    // FUN_002D58E8, which folds it into the animation it shows. See
    // uGpffffb084_hudVariant.
    case 0xD5:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t value = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      environment_.state->uGpffffb084_hudVariant = static_cast<std::uint8_t>(value);
      return 0;
    }

    // 0xBD (FUN_00263e80): selector, method, and two arguments, into
    // FUN_00242a18 -- a second dispatcher with its own instruction set. Methods
    // 0x70..0x72 are voice play / tune / poll, and VOICE.BIN is not in the disc
    // root, so nothing could be played even with the call modelled. The method
    // id is recorded so --scr-report can say what the scene asked for.
    case 0xBD:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t selector = FUN_0025c258_evaluate();
      const std::uint32_t method = FUN_0025c258_evaluate();
      const std::uint32_t arg3 = FUN_0025c258_evaluate();
      const std::uint32_t arg4 = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (selector != orphen::ported::entity::kCurrentEntityIndex)
      {
        resolveEntity(selector);
      }
      trace_.recordObjectMethod(method);

      // FUN_00242a18 is a method table on the *selected entity* -- param_1 is
      // uGpffffb0d4, not an audio handle. **Methods 0x70/0x72 are waypoint
      // path-follow, not voice.** An earlier reading here called them voice and
      // that was wrong; it is why s01_e012's Dortin never walks.
      //
      //   0x70 -> FUN_002443f8(entity, blobOffset, duration)
      //           Allocates a follower slot, evaluates the expression list at
      //           `blobOffset + DAT_00355058` -- a u32 count followed by
      //           count * 3 VM expressions, x/y/z at 1000-scale -- and stores
      //           them as the path. Third operand is the duration.
      //   0x72 -> FUN_002445c8(entity)
      //           Finds the entity's follower slot and returns its progress,
      //           ((total - remaining) * 1000) / total + 1, so non-zero while
      //           it is still walking and 0 once the slot is gone.
      //
      // The scene script's shape is: start with 0x70, and only if that succeeds
      // install a subproc that polls 0x72 until it reads 0. Dortin's is subproc
      // 0x53D at blob 0x4e71, started from 0x4e34 with path 0x366C over 400 --
      // three waypoints walking him from (5.652, -3.472) to (5.084, -2.217),
      // toward Volcan. Confirmed against a save state: he sits 77% along the
      // first segment, 0.018 off the line.
      //
      switch (method)
      {
      // The battle methods. FUN_00242a18 cases 1, 2, 3 and 0x78 are the whole
      // of how a scene enters battle mode, and s14_e012 uses all four:
      //
      //   0x032f..0x0495  method 0x78 nine times -- all three slots of loadout
      //                   rows 3, 4 and 5, packed as 0x300..0x502
      //   0x0816, 0x0a2a  method 3, build the party
      //   0x09a5, 0x0bb0  method 2, start the battle
      //
      // The selector is evaluated above and lands in currentEntity_, which is
      // DAT_00355044 -- the entity FUN_00242a18 takes as param_1. The battle
      // methods below do not use it; they act on the party as a whole.
      case 1:
      case 2:
      case 3:
      // 0x68 -> FUN_00242cf0, the battle camera. With script variable 25 at 500
      // it is FUN_0023c340, the *target display* -- which is also what freezes
      // every entity but the cursors while the D-pad timer runs. s14_e012 calls
      // it once a frame for the whole battle.
      case 0x68:
      // 0x76 -> FUN_00244BF0, the scripted-beat bit. See BattleParty.
      case 0x76:
      case 0x78:
      // 0x6F -> FUN_00244248, **the action request**, aimed at the entity the
      // selector picked rather than at the party as a whole. This is how a
      // cutscene drives a boss: s14_e001's preamble asks the crab for actions
      // 11, 12, 13 and 14 in turn and waits between them for the crab's own
      // states to write the script's work words back.
      case 0x6F:
        if (environment_.FUN_00242a18_battle_method)
        {
          return environment_.FUN_00242a18_battle_method(static_cast<std::int32_t>(method),
                                                         currentEntity_,
                                                         static_cast<std::int32_t>(arg3),
                                                         static_cast<std::int32_t>(arg4));
        }
        return 0;

      case 0x70:
      {
        // FUN_002443f8. The path lives at `arg3 + DAT_00355058`: a u32 count,
        // then count*3 VM expressions. FUN_0025d618 evaluates them with the
        // stream pointer temporarily aimed there and divides each by 100;
        // FUN_002443f8 then divides by 1000. Net /100000, which is the world
        // scale the 0x0F literal already carries, so this reuses the ordinary
        // evaluator rather than re-deriving it.
        if (currentEntity_ == kNoEntity || !environment_.FUN_002443f8_start_path)
        {
          return -1;
        }
        std::vector<orphen::ported::psm2::Vec3> waypoints;
        if (!decodePathWaypoints(arg3, waypoints) || waypoints.empty())
        {
          return -1;
        }
        return environment_.FUN_002443f8_start_path(currentEntity_, waypoints, arg4);
      }
      // 0x77 -> FUN_00244CA0(entity, channel, clip): two lines of wrapper over
      // FUN_00206F08, the same bank-directory read the battle module's spell
      // lines use. The selected entity is not touched -- the original takes it
      // as param_1 and never looks at it. s14_e001's post-victory ladder uses
      // this for the line that narrates the new spell.
      case 0x77:
        if (environment_.FUN_00206f08_play_voice)
        {
          environment_.FUN_00206f08_play_voice(arg3, arg4);
        }
        return 0;

      // 0x75 -> FUN_00244B40(entity, mode). FUN_00242A18 hands an entity
      // method the entity in a0 and arg3/arg4 in a1/a2 (0x00242A28/0x00242A38),
      // which Ghidra's one-argument call drops. Mode 2 parks the entity, mode
      // 1 wakes it. s14_e004's init parks the party members and the enemies
      // its preamble has not shown yet; the port drew them from frame 0.
      case 0x75:
        if (currentEntity_ < orphen::ported::entity::kEntitySlotCount &&
            environment_.entityPool != nullptr)
        {
          environment_.entityPool->FUN_00244b40_park(currentEntity_, static_cast<std::int32_t>(arg3));
        }
        return 0;

      case 0x72:
        // FUN_002445c8. Non-zero while walking; 0 once the follower slot is
        // released, which is the value the script's wait subproc spins for.
        if (currentEntity_ == kNoEntity || !environment_.FUN_002445c8_path_progress)
        {
          return 0;
        }
        return environment_.FUN_002445c8_path_progress(currentEntity_);
      default: return 0;
      }
    }

    // 0xA5 (FUN_00262058): the same family, but the operands interleave --
    // expression, inline byte, expression -- so it cannot go through
    // consumeOnly's "all expressions then all bytes" shape. FUN_0022db50 sets
    // or clears the mask bits in the record's +0x04 itself.
    case 0xA5:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::uint32_t groupMask = FUN_0025c258_evaluate();
      const std::uint8_t on = readU8();
      const std::uint32_t bits = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_0022db50_mask_map_terrain)
      {
        environment_.FUN_0022db50_mask_map_terrain(groupMask, on != 0, bits);
      }
      return 0;
    }

    // 0x67 (FUN_0025FA40): six expressions, of which the call uses four. The
    // first is the selector, the second and third the world x and y scaled by
    // fGpffff8c70 (100000, like every other coordinate), and the sixth the
    // bone-override duration. The fourth and fifth are read into the frame and
    // never passed on -- the original evaluates them and drops them.
    //
    // s14_e001 issues one of these on the way back from the spell scene, which
    // is the beat where Cleo and Magnus speak.
    case 0x67:
    {
      noteOpcode(opcode, OpcodeSupport::Modelled);
      const std::size_t savedCurrent = currentEntity_;
      const std::uint32_t selector = FUN_0025c258_evaluate();
      const float targetX = scaledOperand();
      const float targetZ = scaledOperand();
      FUN_0025c258_evaluate();
      FUN_0025c258_evaluate();
      const auto overrideFrames =
          static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      if (halted_)
      {
        return 0;
      }
      // `uVar1 = uGpffffb0d4` on the first line, handed to FUN_0025D6C0 after
      // every expression -- the same save-and-restore every selector opcode
      // does, and the reason resolveEntityFrom exists.
      resolveEntityFrom(selector, savedCurrent);
      if (currentEntity_ < orphen::ported::entity::kEntitySlotCount &&
          environment_.FUN_00257c78_look_at)
      {
        environment_.FUN_00257c78_look_at(currentEntity_, targetX, targetZ, overrideFrames);
      }
      return 0;
    }

    default:
      noteOpcode(opcode, OpcodeSupport::Unimplemented);
      return haltUnimplemented(opcode);
    }
  }

  std::uint32_t SceneCommandInterpreter::dispatchExtended(std::uint8_t extension)
  {
    // PTR_LAB_0031e538. The 0xFF prefix and the extension byte have both been
    // consumed, so the opcode starts two bytes back.
    const std::uint16_t opcode = static_cast<std::uint16_t>(extension + 0x100);
    const auto note = [&](OpcodeSupport support) {
      trace_.recordOpcode(opcode, streamOffset_ >= 2 ? streamOffset_ - 2 : 0, support);
    };

    switch (opcode)
    {
    case 0x13F:
      note(OpcodeSupport::Modelled);
      return FUN_002604a8_publish_rig_children();

    case 0x140:
    case 0x141:
      note(OpcodeSupport::Modelled);
      return FUN_00260578_spawn_attached_prop();

    // 0x146 (FUN_00265738 -> FUN_00213640): one expression, the bandana mode.
    // Named submit_single_word_b in the dispatch table, which says nothing; the
    // target is the cloth simulation on pool slot 4.
    case 0x146:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t mode = FUN_0025c258_evaluate();
      if (!halted_ && environment_.FUN_00213640_set_bandana)
      {
        environment_.FUN_00213640_set_bandana(static_cast<std::int32_t>(mode));
      }
      return 0;
    }

    // 0x116 / 0x117 / 0x118 (FUN_002649a8): a UV animation track index and the
    // value for its +0x07 running flag, through FUN_002257c0. The three differ
    // only in which animation block they aim at: 0x116 the selected entity's
    // +0x164, 0x117 uGpffffb788 (DAT_003556F8, the map's), 0x118 DAT_00345a2c.
    // 0x116 evaluates the entity selector first, the other two do not.
    // s14_e001 uses 0x117 to stop the map's animated water.
    case 0x116:
    {
      note(OpcodeSupport::Modelled);
      const std::size_t savedCurrent = currentEntity_;
      const std::uint32_t selector = FUN_0025c258_evaluate();
      const std::uint32_t track = FUN_0025c258_evaluate();
      const std::uint32_t value = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      resolveEntityFrom(selector, savedCurrent);
      if (currentEntity_ < orphen::ported::entity::kEntitySlotCount &&
          environment_.FUN_002257c0_set_entity_uv_track)
      {
        environment_.FUN_002257c0_set_entity_uv_track(currentEntity_, track,
                                                      static_cast<std::uint8_t>(value));
      }
      return 0;
    }

    case 0x117:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t track = FUN_0025c258_evaluate();
      const std::uint32_t value = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_002257c0_set_map_uv_track)
      {
        environment_.FUN_002257c0_set_map_uv_track(track, static_cast<std::uint8_t>(value));
      }
      return 0;
    }

    // 0x119 / 0x11A / 0x11B (FUN_00264a60): two track indices, `from` and
    // `to`, and FUN_002257e0 copies the first track's (u, v) offset onto the
    // second. The same three-way split as 0x116..0x118: 0x119 evaluates a
    // selector first and aims at the entity's +0x164, 0x11A at uGpffffb788 (the
    // map's block), 0x11B at DAT_00345a2c. Only 0x11A is reached so far, by
    // s05_e011's start entry.
    case 0x11A:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t from = FUN_0025c258_evaluate();
      const std::uint32_t to = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_002257e0_copy_map_uv_offset)
      {
        environment_.FUN_002257e0_copy_map_uv_offset(from, to);
      }
      return 0;
    }

    // 0x11F / 0x120 / 0x121 (FUN_00264be8): one track index into FUN_00225740,
    // which rewinds it. The usual three-way split: 0x11F evaluates a selector
    // and aims at the entity's +0x164, 0x120 at uGpffffb788 (the map's block),
    // 0x121 at DAT_00345a2c. s05_e011 rewinds the map's tracks with 0x120.
    case 0x120:
    {
      note(OpcodeSupport::Modelled);
      const auto track = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_00225740_reset_map_uv_track)
      {
        environment_.FUN_00225740_reset_map_uv_track(track);
      }
      return 0;
    }

    // 0x13B (FUN_002653a0): one expression, stored as a byte in DAT_00355657.
    // Anything over 6 prints "paramater error [set_bokasi_lev]" through
    // FUN_0026bfc0 and is stored anyway.
    case 0x13B:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t level = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (level > 6)
      {
        std::cout << "paramater error [set_bokasi_lev]\n";
      }
      if (environment_.DAT_00355657_set_blur_level)
      {
        environment_.DAT_00355657_set_blur_level(static_cast<std::uint8_t>(level));
      }
      return 0;
    }

    // 0x147 (FUN_00265760): one expression into the byte DAT_003555C4. Its only
    // readers are the pacing tests in FUN_002000C0 (:286, :317): while it is set
    // the main loop will not present a picture until two vertical blanks have
    // gone by, so the scene runs at a steady 30 a second with 0x40-tick frames
    // instead of switching between 60 and 30 as the load changes. The port
    // always steps 0x20 ticks at 60 and has no such switching, so nothing is
    // done with it.
    case 0x147:
    {
      note(OpcodeSupport::OperandsOnly);
      FUN_0025c258_evaluate();
      return 0;
    }

    // 0x148 (FUN_00265788): no operands, returns the signed byte cGpffffb6e4 --
    // the free-look latch FUN_00216aa0 sets to 1 on R3 and FUN_00251ed8 to 2.
    // s05_e011's 0x45B9 polls it.
    case 0x148:
    {
      note(OpcodeSupport::Modelled);
      if (!environment_.cGpffffb6e4_free_look)
      {
        return 0;
      }
      return static_cast<std::uint32_t>(
          static_cast<std::int32_t>(static_cast<std::int8_t>(environment_.cGpffffb6e4_free_look())));
    }

    // 0x100 (FUN_002620a8): no expressions, one inline byte selecting which of
    // six globals at uGpffffad38..ad4c to zero. Byte 5 is uGpffffad48, the gate
    // FUN_0021BEF0 checks -- so this is how a scene turns its haze field off
    // without releasing a record. The other five name pools the port does not
    // have; the handler is given the raw byte so it can say so.
    case 0x100:
    {
      note(OpcodeSupport::Modelled);
      const std::uint8_t selector = readU8();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_002620a8_clear_pool_gate)
      {
        environment_.FUN_002620a8_clear_pool_gate(selector);
      }
      return 0;
    }

    // 0x102 / 0x106 / 0x108 (FUN_00262250): eight expressions into one of three
    // pools, chosen by the opcode -- FUN_0021AC00's rain, FUN_0021D448's and
    // FUN_0021C748's. Only the rain is ported, and only it is armed by anything
    // in the scenes reached so far.
    //
    // The read order is not the call order. FUN_00262250 reads
    //
    //     count, length, fall, magnitude, height, rotateX, rotateZ, entity
    //
    // and calls `FUN_0021AC00(length, fall, rotateX, rotateZ, count, magnitude,
    // height, entity)`, with length, fall and the two angles divided by
    // DAT_00352C58 (100000) and the rest passed through in general registers.
    // s01_e013's start entry arms it with (1000, 1.5, 0.5, 6, 10, 0, 0, -1).
    case 0x102:
    case 0x106:
    case 0x108:
    {
      note(OpcodeSupport::Modelled);
      orphen::ported::script::ScriptRainField field;
      field.count = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      field.length = scaledOperand();
      field.fall = scaledOperand();
      field.magnitude = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      field.height = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      field.rotateX = scaledOperand();
      field.rotateZ = scaledOperand();
      field.entityIndex = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      if (halted_ || opcode != 0x102)
      {
        return 0;
      }
      if (environment_.FUN_0021ac00_arm_rain)
      {
        environment_.FUN_0021ac00_arm_rain(field);
      }
      return 0;
    }

    // 0x103 (FUN_00262488): the short form of 0x104. Count, then fall over
    // DAT_00352C64 (100000); FUN_0021B480 fills in the rest: no tilt, magnitude
    // and height 5, and pool slot 0 to follow.
    case 0x103:
    {
      note(OpcodeSupport::Modelled);
      orphen::ported::script::ScriptSnowField field;
      field.count = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      field.fall = scaledOperand();
      field.magnitude = 5;
      field.height = 5;
      field.entityIndex = 0;
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_0021b4b8_arm_snow)
      {
        environment_.FUN_0021b4b8_arm_snow(field);
      }
      return 0;
    }

    // 0x104 (FUN_002624d8): seven expressions, arming the DAT_00355AE0 snow
    // pool through FUN_0021B4B8. See original_snow_pool.h.
    //
    // The read order is not the call order: count, fall, magnitude, height,
    // rotateX, rotateZ, entity are read, and FUN_0021B4B8 takes (fall, rotateX,
    // rotateZ, count, magnitude, height, entity), with fall and the two angles
    // over DAT_00352C68 (100000).
    //
    // The entity: negative is none (camera-locked); under 0x100 indexes the
    // pool; **0x100 and above keeps DAT_00355044**, the current selection,
    // which FUN_002624D8 loaded before evaluating anything.
    case 0x104:
    {
      note(OpcodeSupport::Modelled);
      const std::size_t selectedBefore = currentEntity_;
      orphen::ported::script::ScriptSnowField field;
      field.count = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      field.fall = scaledOperand();
      field.magnitude = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      field.height = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      field.rotateX = scaledOperand();
      field.rotateZ = scaledOperand();
      field.entityIndex = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      if (halted_)
      {
        return 0;
      }
      if (field.entityIndex >= 0x100)
      {
        field.entityIndex =
            selectedBefore == kNoEntity ? -1 : static_cast<int>(selectedBefore);
      }
      if (environment_.FUN_0021b4b8_arm_snow)
      {
        environment_.FUN_0021b4b8_arm_snow(field);
      }
      return 0;
    }

    // 0x109 (FUN_002625b8): six expressions and no inline bytes, arming the
    // **ninth** particle pool -- 100 records of 0x18 at DAT_00355B50, which
    // FUN_0021BE58 allocates, FUN_0021BD30 sets the live count of, FUN_0021BEF0
    // places and walks, and FUN_0021C288 steps one record of.
    //
    // The read order is not the call order. FUN_002625B8 reads
    //
    //     count, size, speed, magnitude, angle, entityIndex
    //
    // and calls `FUN_0021BD30(size, speed, angle, count, magnitude, entity)`,
    // with size, speed and angle divided by DAT_00352C6C and the other three
    // passed through in general registers. See original_haze_particles.h for
    // what each of them does.
    //
    // A negative entity index, or one at 0x100 and above, means "no entity",
    // and the field is then hung in front of the camera instead; anything under
    // 0x100 indexes the entity pool at 0x0058BEB0. Note Ghidra prints that
    // stride as 0xEC only because the pointer it scales is an `undefined2 *` --
    // it is the usual 0x1D8 in bytes.
    //
    // **The halt this replaces cost s01_e013 its whole per-frame script.** A
    // per-frame entry that halts halts again on every later frame, so from
    // frame 331 header word 2's body stopped executing past this opcode for the
    // rest of the scene -- everything after it in the frame body, not just the
    // effect. The scene reaches the opcode once; the hit count the report used
    // to show was one failed retry per frame.
    case 0x109:
    {
      note(OpcodeSupport::Modelled);
      orphen::ported::script::ScriptHazeField field;
      field.count = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      field.size = scaledOperand();
      field.speed = scaledOperand();
      field.magnitude = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      field.angle = scaledOperand();
      field.entityIndex = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_0021bd30_arm_haze)
      {
        environment_.FUN_0021bd30_arm_haze(field);
      }
      return 0;
    }

    // 0x125 / 0x126 (FUN_00261330): an inline **u16** cue id first, then the
    // expression selecting the entity to play it on. The inline read comes
    // before the expression, so the order cannot be swapped.
    //
    // 0x126's extra expression is the **volume**, not a second selector:
    // 0x125 ends at FUN_00267D38, which nails the scale to 100, and 0x126 goes
    // to FUN_00267D88 carrying the evaluated value. A negative one is the
    // engine's "do not attenuate" -- FUN_00267A80 swaps the measured distance
    // for fGpffff8D9C. Evaluating it and throwing it away, which is what the
    // port did, made the two opcodes the same opcode.
    case 0x125:
    case 0x126:
    {
      const bool scaled = (opcode == 0x126);
      note(OpcodeSupport::Modelled);
      const std::uint32_t cue = readU8() | (static_cast<std::uint32_t>(readU8()) << 8);
      const std::uint32_t selector = FUN_0025c258_evaluate();
      int volume = 100;
      if (scaled)
      {
        volume = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      }
      if (halted_)
      {
        return 0;
      }
      if (selector != orphen::ported::entity::kCurrentEntityIndex)
      {
        resolveEntity(selector);
      }
      if (currentEntity_ >= orphen::ported::entity::kEntitySlotCount)
      {
        return 0;
      }
      if (scaled)
      {
        if (environment_.FUN_00267d88_play_at_entity)
        {
          environment_.FUN_00267d88_play_at_entity(static_cast<std::uint16_t>(cue), currentEntity_,
                                                   volume);
        }
      }
      else if (environment_.FUN_00267d38_play_at_entity)
      {
        environment_.FUN_00267d38_play_at_entity(static_cast<std::uint16_t>(cue), currentEntity_);
      }
      return 0;
    }

    // 0x127 / 0x128 (FUN_002613d8): an inline **s16** cue id, then three
    // expressions giving a world coordinate, and for 0x128 a fourth giving the
    // volume scale. 0x127 passes a fixed 100. Both divide the coordinate by
    // 100000.0 -- DAT_00352C38 and DAT_00352C3C are separate globals holding
    // the same constant, read from the ELF, so the two paths are only
    // *textually* different.
    //
    // The literal token the coordinates arrive in is 0x0F, which is already
    // "s32 * 100", so a script writes 12000 for x = 12.0.
    //
    // This is how a scripted object makes a noise at its own position rather
    // than at an entity -- s01_e014's door plays cue 0x24C at (12, -1, 5),
    // which is where the door stands. Leaving it unimplemented halted the
    // door's body before it could open anything.
    case 0x127:
    case 0x128:
    {
      const bool hasVolume = (opcode == 0x128);
      note(OpcodeSupport::Modelled);
      // :11-12. The inline read happens before the expressions, so the order
      // cannot be swapped.
      const std::int32_t cue = static_cast<std::int16_t>(
          readU8() | (static_cast<std::uint32_t>(readU8()) << 8));
      const std::int32_t x = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t y = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const std::int32_t z = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      std::int32_t scale = 100;
      if (hasVolume)
      {
        scale = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      }
      if (halted_)
      {
        return 0;
      }
      // :14-15. A negative cue is not a cue at all: FUN_00267a80 sends it to
      // FUN_00206128(-cue), which nudges an already-playing channel's volume
      // rather than keying anything on. No sequence-channel mixer here, and no
      // script found using it, so it is skipped rather than played as if it
      // were a positive id.
      if (cue >= 0 && environment_.FUN_00267a80_play_at_point)
      {
        constexpr float kDAT_00352c38_coordinateScale = 100000.0f;
        environment_.FUN_00267a80_play_at_point(
            static_cast<std::uint16_t>(cue),
            static_cast<float>(x) / kDAT_00352c38_coordinateScale,
            static_cast<float>(y) / kDAT_00352c38_coordinateScale,
            static_cast<float>(z) / kDAT_00352c38_coordinateScale, scale);
      }
      return 0;
    }

    // 0x13D (FUN_00265410): selector, then an animation id, through
    // FUN_00225bc8 -- the *proper* animation setter, which also resets the
    // state timer, clears +0xA2 and zeroes the timeline cursor. Writing +0xA0
    // through object register 8 skips all of that; a cutscene uses this when it
    // wants the animation to restart from the top.
    case 0x13D:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t selector = FUN_0025c258_evaluate();
      const std::uint32_t animation = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (selector != orphen::ported::entity::kCurrentEntityIndex)
      {
        resolveEntity(selector);
      }
      if (currentEntity_ < orphen::ported::entity::kEntitySlotCount && environment_.entityPool != nullptr)
      {
        orphen::ported::entity::FUN_00225bc8_set_animation(
            environment_.entityPool->slot(currentEntity_), static_cast<std::uint16_t>(animation));
      }
      return 0;
    }

    // The remaining audio dispatchers (FUN_00261500 / 530 / 570 / 5b0 / 5d8 /
    // 600 / 638 / 7c0 / 868). All end at a SIF command to the IOP, which the
    // port's mixer does not model.
    // 0x142 (FUN_002606d0): one expression. Destroys everything attached to the
    // entity, rebuilds the bandana when it is the lead (FUN_002298d0 answers 0
    // for type 1 and nothing else), and clears all 42 of its bone hides. This is
    // how a cutscene gives a character its own head back.
    case 0x142:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t selector = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (selector != orphen::ported::entity::kCurrentEntityIndex)
      {
        resolveEntity(selector);
      }
      if (currentEntity_ < orphen::ported::entity::kEntitySlotCount &&
          environment_.FUN_002606d0_detach_children)
      {
        environment_.FUN_002606d0_detach_children(currentEntity_);
      }
      return 0;
    }

    // 0x10B (FUN_00262780): ten expressions into FUN_002198A0, **a burst of the
    // impact-dust pool** -- not a "graphics submitter", which is what this
    // handler used to call it while throwing the operands away. s14_e001 fires
    // six of them, and they are the dust the crab brings down off the wall it
    // comes through; with the call missing the wall broke in silence.
    //
    // The operands are read in stream order but land in the call out of order:
    // the fifth is the *life spread*, a raw halfword, and the sixth, seventh
    // and eighth are the two jitters and the ring radius. DAT_00352C74 is
    // 100000, the same scale every other coordinate opcode uses, and it applies
    // to the first four and to those three -- the two counts and the life
    // spread go in raw.
    case 0x10B:
    {
      note(OpcodeSupport::Modelled);
      orphen::ported::script::ScriptDustBurst burst;
      burst.x = scaledOperand();
      burst.y = scaledOperand();
      burst.z = scaledOperand();
      burst.size = scaledOperand();
      burst.lifeSpread = static_cast<std::int16_t>(FUN_0025c258_evaluate() & 0xFFFFu);
      burst.jitterX = scaledOperand();
      burst.jitterY = scaledOperand();
      burst.radius = scaledOperand();
      burst.outerCount = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      burst.innerCount = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_002198a0_spawn_dust_ring)
      {
        environment_.FUN_002198a0_spawn_dust_ring(burst);
      }
      return 0;
    }

    // 0x10A (FUN_00262690): eight expressions into FUN_00219FC8, which is
    // FUN_0021A170 with the colour and the shape forced to zero -- one scattered
    // cloud, no outer ring, so there is no radius operand and no inner count.
    case 0x10A:
    {
      note(OpcodeSupport::Modelled);
      orphen::ported::script::ScriptDustBurst burst;
      burst.x = scaledOperand();
      burst.y = scaledOperand();
      burst.z = scaledOperand();
      burst.size = scaledOperand();
      burst.lifeSpread = static_cast<std::int16_t>(FUN_0025c258_evaluate() & 0xFFFFu);
      burst.jitterX = scaledOperand();
      burst.jitterY = scaledOperand();
      burst.innerCount = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_00219fc8_spawn_dust_scatter)
      {
        environment_.FUN_00219fc8_spawn_dust_scatter(burst);
      }
      return 0;
    }

    // 0x10C (FUN_00262898): eleven expressions into FUN_00219D60 -- 0x10B's
    // burst with the eleventh operand handed through as the puff colour. The
    // shape stays the original's own zero.
    case 0x10C:
    {
      note(OpcodeSupport::Modelled);
      orphen::ported::script::ScriptDustBurst burst;
      burst.x = scaledOperand();
      burst.y = scaledOperand();
      burst.z = scaledOperand();
      burst.size = scaledOperand();
      burst.lifeSpread = static_cast<std::int16_t>(FUN_0025c258_evaluate() & 0xFFFFu);
      burst.jitterX = scaledOperand();
      burst.jitterY = scaledOperand();
      burst.radius = scaledOperand();
      burst.outerCount = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      burst.innerCount = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      burst.colour = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_00219d60_spawn_dust_ring_coloured)
      {
        environment_.FUN_00219d60_spawn_dust_ring_coloured(burst);
      }
      return 0;
    }

    // 0x10D (FUN_002629C0): nine expressions into FUN_0021E088, the spray
    // pool. The read order and the call order are not the same -- the count is
    // read first but passed fifth, and the rise is read second but passed
    // first. FUN_002629C0 builds its frame as `&slot | 4`, `| 8`, `| 0xC`,
    // which is the same four consecutive words an ordinary `&x, &x+1` would
    // give, so the stream order is simply: count, rise, speedRange, lifeUnit,
    // x, y, z, mode, colour.
    case 0x10D:
    {
      note(OpcodeSupport::Modelled);
      orphen::ported::script::ScriptSprayBurst burst;
      burst.count = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      burst.rise = scaledOperand();
      burst.speedRange = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      burst.lifeUnit = static_cast<std::int16_t>(FUN_0025c258_evaluate() & 0xFFFFu);
      burst.x = scaledOperand();
      burst.y = scaledOperand();
      burst.z = scaledOperand();
      burst.mode = static_cast<std::int8_t>(FUN_0025c258_evaluate() & 0xFFu);
      // The ninth expression reaches FUN_0021E088 in t0, a general register --
      // it is a packed RGB, not a number that was ever converted to float.
      burst.colour = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_0021e088_spawn_spray)
      {
        environment_.FUN_0021e088_spawn_spray(burst);
      }
      return 0;
    }

    // 0x10E (FUN_00262A98): ten expressions into FUN_0021F6E8, the spawn half
    // of the **tenth** particle system -- the one FUN_00220028 steps, gated by
    // iGpffffad54 (DAT_00354CC4) and holding two pools at once: 100 emitters of
    // 0x3C at puGpffffbbfc and 1000 puffs of 0x24 at puGpffffbc00. It is the
    // fire and the smoke on the burning ship in s01_e013's monster animatic.
    //
    // Read order is not call order: the burst count is read first and passed
    // sixth, and the life is read fourth and passed seventh. Five of the ten
    // are divided by 100000 and the rest go through raw -- the count and the
    // life as halfwords, the cycles and the mode as bytes, the colour whole.
    case 0x10E:
    {
      note(OpcodeSupport::Modelled);
      orphen::ported::script::ScriptPlumeEmitter plume;
      plume.burstCount = static_cast<std::int16_t>(FUN_0025c258_evaluate() & 0xFFFFu);
      plume.riseSpeed = scaledOperand();
      plume.size = scaledOperand();
      plume.lifeUnits = static_cast<std::int16_t>(FUN_0025c258_evaluate() & 0xFFFFu);
      plume.x = scaledOperand();
      plume.y = scaledOperand();
      plume.z = scaledOperand();
      plume.cycles = static_cast<std::uint8_t>(FUN_0025c258_evaluate() & 0xFFu);
      plume.mode = static_cast<std::int8_t>(FUN_0025c258_evaluate() & 0xFFu);
      plume.colour = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_0021f6e8_open_plume)
      {
        environment_.FUN_0021f6e8_open_plume(plume);
      }
      return 0;
    }

    // 0x10F (FUN_00262B90): fourteen expressions into FUN_0021ED50, the
    // fountain pool. Read order and call order differ again -- the count is
    // read first and passed in a0, and the tenth expression is the base z,
    // which is the one float that spills past f19 onto the stack.
    case 0x10F:
    {
      note(OpcodeSupport::Modelled);
      orphen::ported::script::ScriptFountainBurst burst;
      burst.count = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      burst.rise = scaledOperand();
      burst.fall = scaledOperand();
      burst.drift = scaledOperand();
      burst.speedRange = scaledOperand();
      burst.zJitterRange = scaledOperand();
      burst.size = scaledOperand();
      burst.lifeUnit = static_cast<std::int16_t>(FUN_0025c258_evaluate() & 0xFFFFu);
      burst.x = scaledOperand();
      burst.y = scaledOperand();
      burst.z = scaledOperand();
      burst.loop = static_cast<std::uint8_t>(FUN_0025c258_evaluate() & 0xFFu);
      burst.cameraRelative = static_cast<std::int8_t>(FUN_0025c258_evaluate() & 0xFFu);
      burst.colour = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_0021ed50_spawn_fountain)
      {
        environment_.FUN_0021ed50_spawn_fountain(burst);
      }
      return 0;
    }

    // 0x110 and 0x111 (FUN_00262CF0): the **smoke cloud**. Three expressions
    // into a three-word stack block, handed on out of order --
    //
    //     FUN_00212DB0(expr3 / 100000, expr1, expr2)   // 0x110, reseeds
    //     FUN_00212D60(expr3 / 100000, expr1, expr2)   // 0x111, does not
    //
    // so the count comes first, then a packed 0xAARRGGBB, then a scale that is
    // a world value like every other coordinate operand. The two divisors
    // (fGpffff8d18, fGpffff8d1c) are separate globals holding the same 100000.
    //
    // This was the halt that left s01_e014's argument scene frozen: the slot
    // stopped at 0x1ff8 every frame, so the `0x6D 1` that ends the beat was
    // never reached and the lead sat in state 10 for good.
    case 0x110:
    case 0x111:
    {
      note(OpcodeSupport::Modelled);
      const std::uint16_t opcode = currentOpcode_;
      orphen::ported::script::ScriptSmokeCloud cloud;
      cloud.count = static_cast<int>(static_cast<std::int32_t>(FUN_0025c258_evaluate()));
      cloud.colour = FUN_0025c258_evaluate();
      cloud.scale = static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) /
                    orphen::ported::entity::kFGpffff8d18_smokeScaleDivisor;
      cloud.reseed = opcode == 0x110;
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_00212db0_arm_smoke)
      {
        environment_.FUN_00212db0_arm_smoke(cloud);
      }
      return 0;
    }

    // 0x112 (FUN_00262D88) and 0x113 (FUN_00262DB0): one expression each,
    // stored straight into a particle pool's gate word.
    //
    //   0x112 -> uGpffffad50 = DAT_00354CC0, the DAT_00355B60 fountain's gate
    //   0x113 -> uGpffffad54 = DAT_00354CC4, the DAT_00355B6C emitters' gate
    //
    // The second pool is not ported (see the eight-pools note), so 0x113 keeps
    // the value where a report can see it and does nothing else. Both are plain
    // stores with no bounds test at all in the original.
    case 0x112:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t value = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_00262d88_set_fountain_gate)
      {
        environment_.FUN_00262d88_set_fountain_gate(value);
      }
      return 0;
    }
    case 0x113:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t value = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (environment_.state != nullptr)
      {
        environment_.state->DAT_00354cc4_emitterGate = value;
      }
      return 0;
    }

    // 0x114 (FUN_00262DD8): eleven expressions into FUN_00220F70.
    case 0x114:
    {
      note(OpcodeSupport::Modelled);
      orphen::ported::script::ScriptGatherBurst burst;
      burst.count = static_cast<std::int16_t>(FUN_0025c258_evaluate() & 0xFFFFu);
      burst.x = scaledOperand();
      burst.y = scaledOperand();
      burst.z = scaledOperand();
      burst.speed = scaledOperand();
      burst.radiusRange = scaledOperand();
      burst.yaw = scaledOperand();
      burst.pitch = scaledOperand();
      burst.spread = scaledOperand();
      burst.size = scaledOperand();
      burst.colour = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_00220f70_spawn_gather)
      {
        environment_.FUN_00220f70_spawn_gather(burst);
      }
      return 0;
    }

    // 0x115 (FUN_00262F10): one expression, the low byte of which is the group
    // to release. Negative releases every group.
    case 0x115:
    {
      note(OpcodeSupport::Modelled);
      const auto group = static_cast<std::int8_t>(FUN_0025c258_evaluate() & 0xFFu);
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_002218f0_release_gather)
      {
        environment_.FUN_002218f0_release_gather(group);
      }
      return 0;
    }

    // 0x129 (FUN_00261500): slot, then fader, into FUN_00205d90 -- start a
    // sequence the scene already loaded into that slot. s01_e012 issues one of
    // these, `(6, 1000)`, which is the piece under Sephy's scene.
    case 0x129:
    {
      note(OpcodeSupport::Modelled);
      const auto slot = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const auto fader = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_00205d90_play_music_slot && slot >= 0)
      {
        environment_.FUN_00205d90_play_music_slot(static_cast<std::size_t>(slot), fader);
      }
      return 0;
    }

    // 0x12A (FUN_00261530) and 0x12B (FUN_00261570): slot, speed, fader. The
    // first ramps a slot up through FUN_002063c8, the second down through
    // FUN_00206260 -- which is how a scene ducks its bed under a cue and brings
    // it back, and how music stops without a click.
    case 0x12A:
    case 0x12B:
    {
      note(OpcodeSupport::Modelled);
      const auto slot = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const auto speed = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const auto fader = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      if (slot >= 0)
      {
        const auto &ramp = opcode == 0x12A ? environment_.FUN_002063c8_ramp_music_up
                                           : environment_.FUN_00206260_ramp_music_down;
        if (ramp)
        {
          ramp(static_cast<std::size_t>(slot), speed, fader);
        }
      }
      return 0;
    }

    // 0x12C (FUN_002615B0) and 0x12D (FUN_002615D8): one expression, a music
    // slot. 0x12C answers FUN_00206238, "is a ramp in flight", which a script
    // polls to wait out a fade; 0x12D is FUN_00205F40's hard stop. They used to
    // fall into 0x132 below, whose inline u32 swallowed the next opcode's bytes
    // -- s03_e001's return from s14_e003 stops slot 3 this way and then hung.
    case 0x12C:
    case 0x12D:
    {
      note(OpcodeSupport::Modelled);
      const auto slot = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_ || slot < 0)
      {
        return 0;
      }
      if (opcode == 0x12C)
      {
        return environment_.FUN_00206238_music_slot_ramping &&
                       environment_.FUN_00206238_music_slot_ramping(static_cast<std::size_t>(slot))
                   ? 1u
                   : 0u;
      }
      if (environment_.FUN_00205f40_stop_music_slot)
      {
        environment_.FUN_00205f40_stop_music_slot(static_cast<std::size_t>(slot));
      }
      return 0;
    }

    // 0x132 / 0x133 (FUN_00261700 / FUN_00261760): one expression -- the
    // channel, which the original asserts is 0..2 -- then an **inline u32**
    // VOICE.BIN entry id read straight off the stream, into
    // FUN_00206AE0(id, channel, mode). The two differ only in that third
    // argument, the "block until the bank is in" flag. Nothing streams
    // asynchronously here (the bank is read off the disc image on demand), so
    // both arm the channel the same way and 0x134 always answers idle.
    case 0x132:
    case 0x133:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t channel = FUN_0025c258_evaluate();
      const std::uint32_t bankId = FUN_0025c1d0_readStreamU32();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_00206ae0_cache_voice)
      {
        environment_.FUN_00206ae0_cache_voice(bankId, channel);
      }
      return 0;
    }

    // 0x135 (FUN_002617E0) and 0x136 (FUN_00261808): start the entry cached on
    // the channel. 0x136 takes a second expression first -- a 0..255 volume the
    // original reduces by hand rather than masking -- and parks it in
    // uGpffffb667 (0x003555D7, which boots at 0x80) beside the two bytes
    // opcodes 0x130 and 0x131 write. Nothing in the port reads that byte yet, so
    // it is evaluated and named rather than applied.
    case 0x135:
    case 0x136:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t channel = FUN_0025c258_evaluate();
      if (opcode == 0x136)
      {
        const auto volume = static_cast<std::int32_t>(FUN_0025c258_evaluate());
        // `iVar1 + 0xff` when negative, then `- (iVar1 >> 8) * 0x100`: a
        // truncating-toward-zero modulo 256, not a mask.
        const std::int32_t rounded = volume < 0 ? volume + 0xFF : volume;
        DAT_003555d7_voiceVolume_ = static_cast<std::uint8_t>(volume - (rounded >> 8) * 0x100);
      }
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_00206d98_play_voice)
      {
        environment_.FUN_00206d98_play_voice(channel);
      }
      return 0;
    }

    // 0x137 (FUN_00261868): one expression, evaluated and thrown away, then
    // FUN_00206A90 with no arguments -- and **its result is the opcode's**,
    // which is the whole point. The handler used to consume the operand and
    // return 0, so a script waiting for the line to end read "nothing playing"
    // on the first poll and walked straight past it.
    case 0x137:
    {
      note(OpcodeSupport::Modelled);
      FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      return environment_.FUN_00206a90_voice_busy && environment_.FUN_00206a90_voice_busy() ? 1u
                                                                                           : 0u;
    }

    // 0x12F (FUN_00261638): slot, then fader, into FUN_002060A8. s14_e027 mutes
    // slot 3 this way in the same breath as it starts slot 4, and un-mutes it
    // when slot 4 fades; dropping it left both pieces playing at once.
    case 0x12F:
    {
      note(OpcodeSupport::Modelled);
      const auto slot = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const auto fader = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_002060a8_set_music_fader && slot >= 0)
      {
        environment_.FUN_002060a8_set_music_fader(static_cast<std::size_t>(slot), fader);
      }
      return 0;
    }

    // 0x12E (FUN_00261600 -> FUN_00205F98): pause or resume a slot.
    case 0x12E:
      note(OpcodeSupport::OperandsOnly);
      return consumeOnly(opcode, 2);

    // 0x134 (FUN_002617C0): no operands, and the **return value is the point**
    // -- FUN_00206C28 answers 1 once no bank load is in flight. Returning 0 the
    // way `consumeOnly` did reads as "still loading", which parks any ladder
    // that waits on it.
    case 0x134:
      note(OpcodeSupport::Modelled);
      return environment_.FUN_00206c28_voice_load_idle && environment_.FUN_00206c28_voice_load_idle()
                 ? 1u
                 : 0u;

    // 0x138 (FUN_002652D0): eight expressions straight into FUN_00202F00 --
    // slot, flags, texture slot, RGBA, U/V offset, U/V scroll per frame. See
    // ported/render/original_screen_layers.h.
    case 0x138:
    {
      note(OpcodeSupport::Modelled);
      std::uint32_t operands[8]{};
      for (std::uint32_t &operand : operands)
      {
        operand = FUN_0025c258_evaluate();
      }
      if (halted_ || environment_.DAT_00356100_screenLayers == nullptr)
      {
        return 0;
      }
      environment_.DAT_00356100_screenLayers->FUN_00202f00_set(
          static_cast<std::int32_t>(operands[0]), static_cast<std::uint8_t>(operands[1]),
          static_cast<std::uint16_t>(operands[2]), operands[3], static_cast<std::int32_t>(operands[4]),
          static_cast<std::int32_t>(operands[5]), static_cast<std::int32_t>(operands[6]),
          static_cast<std::int32_t>(operands[7]));
      return 0;
    }

    // 0x139 (FUN_00265350): one expression, the slot FUN_00202F88 empties.
    case 0x139:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t slot = FUN_0025c258_evaluate();
      if (halted_ || environment_.DAT_00356100_screenLayers == nullptr)
      {
        return 0;
      }
      environment_.DAT_00356100_screenLayers->FUN_00202f88_clear(static_cast<std::int32_t>(slot));
      return 0;
    }

    // 0x13A (FUN_00265378): one expression into DAT_003555D2, the movie
    // request. The opcode does nothing else with it -- FUN_0022A418 is what
    // spends the byte, calling FUN_002F1808 on it once the fade is down and
    // before the next scene loads.
    //
    // It is the first statement of s14_e002's hand-off at 0x0F45, `0x13A 0x11`,
    // which is why this halted the port exactly where the chapter ends.
    case 0x13A:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t movieId = FUN_0025c258_evaluate();
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_00265378_request_movie)
      {
        environment_.FUN_00265378_request_movie(static_cast<std::int32_t>(movieId));
      }
      return 0;
    }

    // 0x144 (FUN_002654F8): a waypoint list's offset, then FUN_00266A78's
    // fourth argument -- positive spaces the knots by distance, zero evenly.
    // Builds the script's one curve; 0x145 reads it.
    case 0x144:
    {
      note(OpcodeSupport::Modelled);
      const std::uint32_t blobOffset = FUN_0025c258_evaluate();
      const auto knotMode = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      std::vector<orphen::ported::psm2::Vec3> waypoints;
      if (halted_ || !decodePathWaypoints(blobOffset, waypoints))
      {
        return 0;
      }
      environment_.state->DAT_00571e70_scriptCurve.FUN_00266a78_build(waypoints, knotMode > 0);
      return 0;
    }

    // 0x145 (FUN_00265620): step, total, then three work-memory indices. The
    // curve at step/total goes into those three words, times DAT_00352CDC
    // (100000).
    case 0x145:
    {
      note(OpcodeSupport::Modelled);
      const auto step = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const auto total = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      std::array<std::uint32_t, 3> words{};
      for (std::uint32_t &word : words)
      {
        word = FUN_0025c258_evaluate();
      }
      if (halted_ || total == 0)
      {
        return 0;
      }
      const orphen::ported::psm2::Vec3 at =
          environment_.state->DAT_00571e70_scriptCurve.FUN_00266ce8_sample(
              static_cast<float>(step) / static_cast<float>(total));
      const std::array<float, 3> value{at.x, at.y, at.z};
      for (std::size_t axis = 0; axis < words.size(); ++axis)
      {
        if (words[axis] < SceneScriptState::kWorkWordCount)
        {
          environment_.state->DAT_00355060_work[words[axis]] =
              static_cast<std::uint32_t>(static_cast<std::int32_t>(value[axis] * kScriptCoordinateScale));
        }
      }
      return 0;
    }

    // 0x143 (FUN_00265478): distance, yaw and pitch over DAT_00352CD8
    // (100000.0), into FUN_002186E0. s03_e003 runs it on the statement before
    // it hands the pad back after the pillars rise.
    case 0x143:
    {
      note(OpcodeSupport::Modelled);
      constexpr float kDAT_00352cd8_scale = 100000.0f;
      const auto distance = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const auto yaw = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      const auto pitch = static_cast<std::int32_t>(FUN_0025c258_evaluate());
      if (halted_)
      {
        return 0;
      }
      if (environment_.FUN_002186e0_set_rigid_camera)
      {
        environment_.FUN_002186e0_set_rigid_camera(
            static_cast<float>(distance) / kDAT_00352cd8_scale,
            static_cast<float>(yaw) / kDAT_00352cd8_scale,
            static_cast<float>(pitch) / kDAT_00352cd8_scale);
      }
      return 0;
    }

    case 0x149:
      note(OpcodeSupport::Modelled);
      return FUN_00265790_set_global_byte();

    default:
      note(OpcodeSupport::Unimplemented);
      return haltUnimplemented(opcode);
    }
  }

} // namespace orphen::ported::script
