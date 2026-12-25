#pragma once

// The battle *actor* table -- the list every target the player can aim at is
// drawn from, and the one thing the battle module reads that does not live in
// the executable.
//
//   src/FUN_0023f318.c   loads it, from the scene script, at scene load
//   src/FUN_0023fc08.c   counts it and validates every entity binding
//   src/FUN_0023fb50.c   clears the per-battle fields back out
//   src/FUN_0023eba0.c   the lookup: id -> record
//   src/FUN_00247d80.c   the reverse: id -> index, which is what target
//                        cycling steps through
//   src/FUN_0023eff8.c   how many records hold a live *enemy*
//   src/FUN_0023f080.c   the same count, but only ones still alive
//
// **It is not the control-block array.** Both are 0x3C-byte records with an
// entity at +0x08, a pending/current action pair at +0x0E/+0x0F, a target at
// +0x2C and a flag word at +0x38 -- which is exactly why the two are easy to
// confuse -- but `0x0031D7B0` holds the ten *party* control blocks and this one
// holds every battle participant the encounter data names. FUN_0023eba0 picks
// between them on the id: below 10 is a party member, 10 and up is an actor
// here.
//
// Ids 0x50 and up are the party side; FUN_0023eff8 and FUN_0023f080 both count
// `id < 0x50` only, and FUN_00241a88's AI skips anything above 'O' (0x4F). So
// "an enemy" is a record with an id under 0x50 and a bound, living entity.
//
// ---------------------------------------------------------------- where it is
//
// FUN_0023f318(0) -> FUN_0025ba28(0), which is the scene script's own section
// table: header word 7 points at an array of blob-relative offsets and entry 0
// is the battle data. s14_e012 has word 7 = 0x2B4C and entry 0 = 0x1880.
//
// The blob is then relocated in place, which the port does not have to
// reproduce as pointer arithmetic: every "pointer" the original fixes up
// becomes an offset from the start of the decoded script, so a value printed
// here can be looked up directly in a --scr-dump.
//
//   +0x00  flags; bit 31 is "already relocated"
//   +0x04  offset to the camera/placement sub-blob (DAT_00354FA8)
//   +0x10  the number of encounter groups
//   +0x14  two words per group: the actor array, then the master battle script
//
// FUN_0023f318 takes group 0 unconditionally. Its first word becomes
// DAT_00354EB4 -- this table -- and its second becomes DAT_0031DBD8, the master
// script the FUN_0023FD30 VM starts on.

#include "ported/battle/battle_tables.h"
#include "ported/camera/original_camera_path.h"
#include "ported/entity/entity_pool.h"
#include "ported/psm2/psm2_runtime.h"
#include "ported/resource/elf_data_reader.h"
#include "ported/resource/hit_parameter_table.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <vector>

namespace orphen::ported::battle
{

  // Record field offsets. The names that also exist on a control block are
  // spelled the same way on purpose -- FUN_0023eba0 hands both kinds back
  // through one pointer and the callers do not distinguish.
  namespace actor
  {
    inline constexpr std::uint32_t kId00 = 0x00;      // == the entity's +0x95
    inline constexpr std::uint32_t kGroup02 = 0x02;   // FUN_00242660 sub-op 3 marks these
    inline constexpr std::uint32_t kEntity08 = 0x08;  // pool slot, -1 for none
    inline constexpr std::uint32_t kAlive0c = 0x0C;   // FUN_0023fc08 counts up while bound
    inline constexpr std::uint32_t kCursor0d = 0x0D;  // the type 0x192 cursor's pool slot
    inline constexpr std::uint32_t kPendingAction0e = 0x0E;
    inline constexpr std::uint32_t kCurrentAction0f = 0x0F;
    inline constexpr std::uint32_t kFlags10 = 0x10;
    inline constexpr std::uint32_t kSpawnX14 = 0x14; // s16, world * 10
    inline constexpr std::uint32_t kSpawnY16 = 0x16;
    inline constexpr std::uint32_t kSpawnZ18 = 0x18;
    inline constexpr std::uint32_t kRingCursor1c = 0x1C; // FUN_00247b68 walks +0x1D..+0x23 from here
    inline constexpr std::uint32_t kRing1d = 0x1D;
    inline constexpr std::uint32_t kStat24 = 0x24;
    inline constexpr std::uint32_t kStat25 = 0x25;
    inline constexpr std::uint32_t kTarget2c = 0x2C;   // s16 pool slot, -1 = none
    inline constexpr std::uint32_t kYield2e = 0x2E;    // what the VM handler returned
    inline constexpr std::uint32_t kScriptPc30 = 0x30; // script offset, 0 = none
    inline constexpr std::uint32_t kTriggers34 = 0x34; // FUN_00240870's watch table
    inline constexpr std::uint32_t kFlags38 = 0x38;
  } // namespace actor

  inline constexpr std::uint32_t kActorRecordStride = 0x3C;

  // The id at and above which a record is on the player's side. FUN_0023eff8
  // and FUN_0023f080 both stop counting here.
  inline constexpr std::uint8_t kFirstFriendlyId = 0x50;

  // --battle-vm-trace: print every instruction FUN_0023FD30's three VM loops
  // execute, with the block it ran on and the frame. Diagnostic only; nothing
  // reads it back. The runtime stamps the frame before each master step.
  inline bool gBattleVmTrace = false;
  inline std::uint32_t gBattleVmTraceFrame = 0;

  class BattleEncounter
  {
  public:
    // FUN_0023f288: forget everything. Called on every scene load, before the
    // new script is handed over.
    void FUN_0023f288_reset();

    // FUN_0023f318. `script` is the decoded scene script blob; `headerWord7` is
    // its section table offset. Returns true when the scene ships battle data.
    bool FUN_0023f318_load(const std::vector<std::uint8_t> &script, std::uint32_t headerWord7,
                           bool DAT_003555d3_groupEScene);

    bool available() const { return actorArray_ != 0; }

    // DAT_00354EB4 and DAT_00354EBA, as an offset and a count. The count is a
    // signed char in the original and is recomputed by FUN_0023fc08 every
    // frame the VM ticks, not cached at load.
    std::uint32_t DAT_00354eb4_actorArray() const { return actorArray_; }
    std::int8_t DAT_00354eba_actorCount() const { return actorCount_; }
    // DAT_00354FA8, the relocated placement sub-blob, as an offset into the
    // script window; 0 when the encounter has none.
    std::uint32_t DAT_00354fa8_placement() const { return placement_; }
    std::uint32_t record(std::size_t index) const
    {
      return actorArray_ + static_cast<std::uint32_t>(index) * kActorRecordStride;
    }

    // DAT_0031DBD8: the master battle script's offset, and DAT_00354EAC, the
    // VM's program counter. Both are offsets into the same window.
    std::uint32_t DAT_0031dbd8_masterScript() const { return masterScript_; }

    // FUN_0023fb50: clear the per-battle fields (+0x02 unless it is -1, +0x03,
    // +0x04/+0x05, +0x06/+0x07) out of every record, then recount. Runs once
    // when the encounter data is installed.
    void FUN_0023fb50_reset_records();

    // FUN_0023fc08: recount the table and drop any binding that has gone
    // stale. A record keeps its entity only while the entity is live, has a
    // type, and still carries the record's own id in +0x95 -- which is what
    // makes +0x95 the join between the two halves of the battle module.
    void FUN_0023fc08_bind(const orphen::ported::entity::EntityPool &pool);
    // FUN_0023fc08's counting half, which is all of it that FUN_0023fb50 needs
    // at load time -- every record is unbound then, so the pool half is inert.
    void FUN_0023fc08_count();

    // FUN_0023eba0. Returns 0 when there is no such record. `allowUnbound`
    // is the original's second parameter: with it clear, a record whose entity
    // has gone is invisible.
    std::uint32_t FUN_0023eba0_find(std::uint16_t id, bool allowUnbound) const;

    // FUN_00247d80: the *index* of the record carrying `id`, or -1. Target
    // cycling steps this index, not the id.
    std::int32_t FUN_00247d80_index_of(std::uint8_t id) const;

    // FUN_002476c0: step the target one place round the table.
    //
    //   `currentTarget` is the entity the player is aimed at *now* -- a pool
    //   slot, because that is what the control block's +0x2C holds.
    //   `direction` is +1, -1, or 0 for "just validate what we have".
    //   `halfWrap` is the original's third parameter: start the search half a
    //   table away instead of one step, which is what the Up+Down chord does.
    //
    // Returns a record *index*, or -1 when nothing in the table is targetable.
    // A record is targetable while it has an entity with a type and hit points
    // left, its flag word does not carry bit 0x40 (out of the fight), and
    // neither action byte is 0x11 (mid-spawn).
    std::int32_t FUN_002476c0_cycle(const orphen::ported::entity::EntityPool &pool,
                                    std::int32_t currentTarget, std::int16_t direction,
                                    bool halfWrap) const;

    // FUN_0023eff8 / FUN_0023f080: how many records hold an enemy, and how many
    // of those are still standing. The pair is what a "wipe out the enemies"
    // script condition tests.
    std::int32_t FUN_0023eff8_enemy_count(const orphen::ported::entity::EntityPool &pool) const;
    std::int32_t FUN_0023f080_living_enemy_count(const orphen::ported::entity::EntityPool &pool) const;

    // Raw access to the relocated script window. Offsets are from the start of
    // the decoded scene script.
    //
    // **And above kExecutableWindow, the executable.** FUN_00243F80 installs
    // the companions' AI scripts straight out of SLUS_200.11 -- PTR_DAT_0031D1A8
    // and PTR_DAT_0031D1F0 -- so the VM's one PC addresses both. A scene
    // script never reaches 0x00100000 (script memory is 0x50000 long), so an
    // offset that high is the original's own address, read as static data.
    static constexpr std::uint32_t kExecutableWindow = 0x00100000;
    void setExecutable(const orphen::ported::resource::ElfDataReader *executable)
    {
      executable_ = executable;
    }
    template <typename T> T read(std::uint32_t offset) const
    {
      T value{};
      if (offset >= kExecutableWindow)
      {
        if (executable_ != nullptr)
        {
          const auto bytes = executable_->bytesAt(offset, sizeof(T));
          if (bytes.size() == sizeof(T))
          {
            std::memcpy(&value, bytes.data(), sizeof(T));
          }
        }
        return value;
      }
      if (offset + sizeof(T) <= memory_.size())
      {
        std::memcpy(&value, memory_.data() + offset, sizeof(T));
      }
      return value;
    }
    template <typename T> void write(std::uint32_t offset, T value)
    {
      if (offset + sizeof(T) <= memory_.size())
      {
        std::memcpy(memory_.data() + offset, &value, sizeof(T));
      }
    }

    // The entity bound to a record, as a pool slot. -1 when there is none --
    // the port's standing substitution for the original's null pointer.
    std::int32_t entitySlot(std::uint32_t recordOffset) const
    {
      return read<std::int32_t>(recordOffset + actor::kEntity08);
    }
    void setEntitySlot(std::uint32_t recordOffset, std::int32_t slot)
    {
      write<std::int32_t>(recordOffset + actor::kEntity08, slot);
    }

    // FUN_0023f8b8: **the binder.** An enemy entity registers itself into the
    // actor table; the table never goes looking for entities.
    //
    // This is the function that makes a target exist. It walks *every*
    // encounter group -- uGpffffb02c groups at iGpffffb030, not just the one
    // FUN_0023f318 selected -- and takes the first record whose id byte equals
    // the entity's +0x95. That record's +0x02, +0x03..+0x07, +0x0E, +0x0F and
    // +0x38 are wiped (all but +0x10 only when +0x0E is not already 0x11, the
    // mid-spawn marker), the entity goes into +0x08, +0x2C and +0x2D go to -1,
    // and the entity's +0x4B bit 0 is raised. The original returns
    // `record + 0x0C`, which every caller parks in its own +0x198.
    //
    // Two paths reach it, and neither is the battle VM:
    //
    //   - each enemy type's **state 0**, e.g. FUN_0028ae10 for type 0x8A and
    //     FUN_0027f978 for type 0x80 -- thirty of them, all calling it right
    //     after FUN_0025bae8 has stamped the stat record on
    //   - FUN_0025e7c0's placement path, via the FUN_0023fb20 wrapper, for a
    //     placement record whose +0x0F byte is negative
    //
    // FUN_00240870 -- the trigger-table walker the VM runs -- is the *third*
    // way a record gets an entity, and it is the one that spawns reinforcement
    // waves. It is not how the enemies standing in the arena at the start of a
    // battle got there.
    //
    // The port has no per-type enemy state machines yet, so the call site is
    // the spawn itself; see FUN_0025eb48_set_pw_all. `entitySlot` is the pool
    // slot and `id` is the +0x95 it was stamped with. Returns the record
    // offset, or 0 when no group names that id.
    std::uint32_t FUN_0023f8b8_bind_entity(orphen::ported::entity::EntityPool &pool,
                                           std::size_t entitySlot,
                                           const orphen::ported::resource::HitParameterTable *hits);

    // The group table, from FUN_0023f318's relocation pass. Group 0 is the one
    // in play; FUN_0023f8b8 and VM opcode 6 are the only things that look past
    // it.
    std::size_t groupCount() const { return groupActorArrays_.size(); }
    std::uint32_t groupActorArray(std::size_t group) const { return groupActorArrays_[group]; }

    // sGpffffb054, the pre-battle countdown. FUN_0023fb50 seeds it with half of
    // the halfword at DAT_00354FA4 -- the word immediately past the group table
    // -- floored at 0x5A, and FUN_0023fd30 spends it three times a frame. The
    // frame it reaches zero is the frame every bound record gets its 0x192
    // cursor, so this is the clock the whole target display hangs off.
    std::int16_t sGpffffb054_countdown() const { return countdown_; }
    void setSGpffffb054_countdown(std::int16_t value) { countdown_ = value; }

    // DAT_00354FAC / DAT_00354FB0, from FUN_00246fc0: the battle camera's
    // spline pairs, taken from the placement sub-blob's +0x5C count and +0x60
    // array. FUN_0023c340 returns immediately when the array is null, and that
    // gate is what decides whether the battle camera -- and the target display
    // and the freeze behind it -- runs at all.
    // ------------------------------------------------------------- the VM
    //
    // Everything FUN_0023FD30 reaches for that does not live in the encounter
    // blob. The party half is passed in rather than linked against, because
    // BattleParty already depends on this class and the VM only needs three
    // things from it.
    struct VmEnvironment
    {
      const orphen::ported::entity::EntityPool *pool = nullptr;
      std::uint32_t *scriptVars = nullptr;    // DAT_00355060
      std::size_t scriptVarCount = 0;
      std::int32_t frameTicks = 0;            // iGpffffb64c / DAT_003555BC
      std::uint32_t DAT_00354ecc_suspended = 0;
      std::int16_t sGpffffaf4c_memberCount = 0; // DAT_00354EBC
      std::function<std::uint32_t()> FUN_00216868_random;
      // (&DAT_0031D7B8)[member * 0xF] -- control block +0x08 -- as a pool slot
      // or -1. The retarget block below is the only thing that reads it.
      std::function<std::int32_t(std::int32_t member)> DAT_0031d7b8_memberEntity;
      // FUN_00244248's party half. An entity whose +0x95 is below 11 lands on
      // a control block, not on a record here, and only BattleParty owns
      // those. 1 = accepted, -1 = busy, 0 = no such block.
      std::function<std::int32_t(std::uint8_t partySlot, std::uint8_t action, bool force)>
          FUN_00244248_party;

      // FUN_0023EBA0's `id < 10` branch. That function hands back a control
      // block and an actor record through one pointer -- they share the 0x3C
      // stride, the id at +0x00 and the entity at +0x08 -- but the ten control
      // blocks live in BattleParty's tables and the records live in the script
      // window this class owns, so the control side arrives as a callback.
      // Returns the member index, or -1. `includeDead` is the original's second
      // argument: without it a block whose +0x08 is zero is skipped.
      std::function<std::int32_t(std::uint16_t id, bool includeDead)>
          FUN_0023eba0_find_control_block;
      // One field of a control block, by member and offset. `width` is 1, 2 or
      // 4 bytes; a 4-byte read of +0x08 is the raw biased slot, so zero really
      // does mean "no entity" the way the original's null pointer does.
      std::function<std::uint32_t(std::int32_t member, std::uint32_t offset, int width)>
          DAT_0031d7b0_read;
      std::function<void(std::int32_t member, std::uint32_t offset, int width,
                         std::uint32_t value)>
          DAT_0031d7b0_write;

      // The rest of the party's battle tables, by the original's absolute
      // address (0x0031D300..0x0031DE00), for the party halves of opcodes 13
      // and 16 -- FUN_00240D78's sub-ops 0x40, 0x10 and 0x20 and FUN_00241698's
      // sub-op 1. They read the loadout kinds at DAT_0031DA2E, the weights and
      // aggression at DAT_0031DAD4.., the member flags at DAT_0031DA6C, the
      // button masks at DAT_0031DC1C.. and the charge at party record +0x3C,
      // and write DAT_0031DA65 and the control blocks' pending bytes.
      std::function<std::uint32_t(std::uint32_t address, int width)> DAT_0031d300_read;
      std::function<void(std::uint32_t address, int width, std::uint32_t value)>
          DAT_0031d300_write;
      // `*(DAT_0031DA9C[member] + 0xA0) = 2`: sub-op 0x40 winds up the member's
      // attack entity before ordering the swing. Returns false when the member
      // has none, which is the original's null test.
      std::function<bool(std::int32_t member)> DAT_0031da9c_windUpAttack;
      // iGpffffaf50, the 0x3253C0 target-marker mode (a normal battle leaves
      // it off), and FUN_002481F0(target, 0, 0), the marker table's cycle,
      // which the auto-target block uses instead of the ring in that mode.
      bool iGpffffaf50_markerMode = false;
      std::function<std::int32_t(std::int32_t target)> FUN_002481f0_cycle;

      // DAT_00354FC2 (sGpffffb052), the battle state word. Opcode 5 sub-op 6
      // raises bit 8 on it, the "battle is over" broadcast.
      std::uint16_t *DAT_00354fc2_battleState = nullptr;

      // DAT_00354EBE, the party slot the player has. FUN_00240870's wave
      // triggers compare a wave's remaining count against it.
      std::int16_t DAT_00354ebe_playerSlot = 0;
      // FUN_002D6C68(type): FUN_00265E28 plus a diagnostic when the pool is
      // full. The wave triggers spawn their reinforcements through it. Returns
      // the new entity and its slot, or null.
      std::function<orphen::ported::entity::OriginalEntity *(std::int16_t typeId, std::int32_t &slot)>
          FUN_002d6c68_spawn;
    };

    // One block the VM can be running on: the master pseudo-record DAT_0031DBA8
    // or one 0x3C actor record. The original keeps the master's three fields in
    // globals and an actor's in the record, but the handlers cannot tell them
    // apart -- they address everything through the PC global DAT_00354EAC and
    // the `param_1` block pointer -- so one struct serves both.
    struct VmBlock
    {
      std::uint32_t record = 0; // 0 for the master pseudo-record
      std::int32_t member = -1; // a party control block, when >= 0
      std::uint32_t pc = 0;     // +0x30 / DAT_0031DBD8
      std::int16_t yield = 0;   // +0x2E / DAT_0031DBD6
      std::uint32_t triggers = 0; // +0x34 / DAT_0031DBDC
    };

    struct VmStepResult
    {
      bool halted = false;
      std::uint8_t haltOpcode = 0;
      std::uint32_t haltOffset = 0;
      int actorScriptsInstalled = 0;
      bool triggerTableInstalled = false;
      std::int16_t cameraMode = 0;
      int actionsRequested = 0;
      int actionsRefused = 0;
    };
    using MasterStepResult = VmStepResult;

    // FUN_0023fd30's master-script loop. Steps the VM at PTR_LAB_0031d118 on
    // the master pseudo-record DAT_0031DBA8 until a handler yields.
    MasterStepResult FUN_0023fd30_step_master_script(const VmEnvironment &environment);

    // FUN_0023fd30:57-130, **the enemy AI**. Two things per record, in this
    // order and both unconditional on the other:
    //
    //   1. step the record's own +0x30 script, when it has an entity, a script
    //      and bit 0x20 of +0x38 -- the bit opcode 18 sets when it installs one
    //   2. validate +0x2C and, when it has gone negative, walk the +0x1D..+0x1F
    //      preference ring for a new party member to aim at
    //
    // Step 2 is why an enemy under AI aims at a *chosen* member rather than
    // falling back on pool slot 0 the way an idle one does.
    VmStepResult FUN_0023fd30_step_actor_scripts(const VmEnvironment &environment);
    static std::int32_t FUN_00248f18_find_by_tag(const orphen::ported::entity::EntityPool &pool,
                                                 std::uint8_t id);

    // FUN_00240870: **the trigger table** VM opcode 9 installs at a block's
    // +0x34. FUN_0023FD30 walks it once a frame for the master block, and for
    // an actor record straight after that record's own script has stepped.
    // Each 16-byte entry is a condition and a jump; the first one that holds
    // moves the block's program counter (+0x30) to `table + entry[+0x0A]` and
    // **clears the table**, so a trigger fires once.
    //
    //   +0x00 kind  0  the block's entity -- or id +0x04's -- has damage
    //                  waiting in +0xBE
    //               1  script work word [+0x06] equals +0x08 (and the jump
    //                  goes to id +0x04's block, not this one)
    //               2  id +0x04 is gone, or its hit points are <= +0x06
    //               3  id +0x04's hit points are >= +0x06
    //               4  a reinforcement wave: record +0x04 is empty or dead,
    //                  so after +0x0C ticks spawn type +0x06 into it with
    //                  script +0x08; +0x02 counts the waves down
    //               5  the same, gated on an entity tagged +0x02 existing
    //
    // s14_e003 is the scene that needs it: its master script parks on opcode
    // 10 at 0x3F30 behind a four-entry table of kind 0 on Sephy and the three
    // dummies, and everything after the first hit -- the end of the battle
    // included -- is behind that jump. `blockRecord` is 0 for the master.
    //
    // FUN_0023EBA0 can hand back any of the three kinds of 0x3C block, and so
    // can "zero means the block I am running on", so every VM path that names
    // a block goes through BlockRef.
    struct BlockRef
    {
      enum class Kind
      {
        None,
        Master,  // DAT_0031DBA8, id 0xFFFF
        Control, // DAT_0031D7B0 + member * 0x3C, ids below 10
        Record,  // the actor table, every other id
      };
      Kind kind = Kind::None;
      std::int32_t member = -1;
      std::uint32_t record = 0;
      bool valid() const { return kind != Kind::None; }
    };
    void FUN_00240870_walk_triggers(const BlockRef &self, const VmEnvironment &environment);
    // FUN_00240D78's three party sub-ops (0x40, 0x10, 0x20) on the member
    // `entity` belongs to. Returns whether the PC advances.
    std::int32_t FUN_00247b68_ring_target(std::int32_t member, const VmEnvironment &environment);
    std::int32_t FUN_002478a8_pick_record(std::uint8_t id,
                                          std::int8_t mode,
                                          const orphen::ported::entity::OriginalEntity &from,
                                          const VmEnvironment &environment) const;
    bool FUN_00240d78_party_order(std::int8_t sub,
                                  std::uint32_t pc,
                                  const orphen::ported::entity::OriginalEntity &entity,
                                  const VmEnvironment &environment,
                                  VmStepResult &result);

    // FUN_0023fd30:156-193, the third loop: every party control block with a
    // script at +0x30, an entity, and either hit points left or an animation
    // other than 0x21. FUN_00243F80 installs scripts on members other than the
    // player, and a master script can install one on the player too with
    // opcode 18 -- s14_e003's does, and that script is what moves the master
    // on to the end-of-battle poll.
    VmStepResult FUN_0023fd30_step_party_scripts(const VmEnvironment &environment);

    // FUN_0023fd30:303-346, the party's auto-target. Every member but the
    // lead (and the lead too when its +0x38 has bit 0x100) whose current
    // action is 6 keeps its +0x2C aimed at a live enemy: FUN_00247B68 walks
    // the member's preference ring (+0x1C cursor, ids at +0x1D..+0x23, filled
    // by the master's opcode 4 sub-op 9) and, when nothing in it will do,
    // FUN_002478A8 picks by the member's target mode at DAT_0031DAD8. Without
    // it a companion's target stays at the lead's own 1, and its AI script's
    // order (opcode 13 sub-op 0x40) skips every time.
    void FUN_0023fd30_retarget_party(const VmEnvironment &environment);

    // FUN_0023EBA0, all three halves.
    BlockRef FUN_0023eba0_lookup(std::uint16_t id, bool includeDead,
                                 const VmEnvironment &environment) const;
    // The block a script is running on, as a BlockRef.
    static BlockRef selfRef(const VmBlock &block);
    // One field of any block. The master pseudo-record keeps only +0x2E,
    // +0x30, +0x34 and +0x38 (DAT_0031DBD6..DAT_0031DBE0); its +0x08 is null,
    // and the port reads its other fields as zero.
    std::uint32_t blockField(const BlockRef &block, std::uint32_t offset, int width,
                             const VmEnvironment &environment) const;
    void setBlockField(const BlockRef &block, std::uint32_t offset, int width, std::uint32_t value,
                       const VmEnvironment &environment);
    // The block's +0x08 as a pool slot, or -1.
    std::int32_t blockEntity(const BlockRef &block, const VmEnvironment &environment) const;

    // FUN_0023EBA0's `id >= 10` branch: the actor records, which live in the
    // script window. Returns the record offset, or 0 for none -- the port's
    // standing substitution for the original's null pointer, and the reason a
    // record offset of zero is never a valid record here.
    std::uint32_t FUN_0023eba0_find_record(std::uint16_t id, bool includeDead) const;

    // FUN_00242C40(mode, delay). Script variable 25 takes the mode unless it is
    // already at 1000 or more; 1 means granted, -1 refused and -2 a mode below
    // one. The five camera globals it also writes are the swing this port does
    // not reproduce.
    std::int32_t FUN_00242c40_request_camera(std::int16_t mode, std::int16_t delay,
                                             const VmEnvironment &environment,
                                             VmStepResult &result) const;
    bool masterHalted() const { return masterHalted_; }
    bool actorHalted() const { return actorHalted_; }
    std::uint8_t actorHaltOpcode() const { return actorHaltOpcode_; }
    std::uint32_t actorHaltOffset() const { return actorHaltOffset_; }
    std::uint8_t masterHaltOpcode() const { return masterHaltOpcode_; }
    std::uint32_t masterHaltOffset() const { return masterHaltOffset_; }
    std::uint32_t DAT_0031dbd8_pc() const { return masterPc_; }

    std::uint32_t DAT_00354fac_cameraSplines() const { return cameraSplines_; }
    std::uint32_t DAT_00354fb0_cameraSplineCount() const { return cameraSplineCount_; }

    // One 0xC-byte entry of that array. FUN_00246fc0 relocates the two words by
    // iGpffffb0e8, the *scene script* base -- not the encounter blob's own --
    // so in the port they are already script offsets and need no fixup. Both
    // name a list shaped `{u32 count, then count script-encoded x/y/z triples}`,
    // which FUN_0025d618 decodes in place.
    //
    // The order is the one FUN_00217e88's argument shuffle produces, and it is
    // the wrong way round from the obvious reading: word 0 is the **look-at**
    // list and word 1 the **eye** list.
    struct CameraSpline
    {
      std::uint32_t lookAtList = 0; // +0x00
      std::uint32_t eyeList = 0;    // +0x04
      std::int32_t duration = 0;    // +0x08, in ticks
    };
    CameraSpline cameraSpline(std::uint32_t index) const
    {
      CameraSpline entry;
      if (cameraSplines_ == 0 || index >= cameraSplineCount_)
      {
        return entry;
      }
      const std::uint32_t at = cameraSplines_ + index * 0x0Cu;
      entry.lookAtList = read<std::uint32_t>(at + 0);
      entry.eyeList = read<std::uint32_t>(at + 4);
      entry.duration = read<std::int32_t>(at + 8);
      return entry;
    }

    // ---------------------------------------------------------- actor paths
    //
    // FUN_002471e8 and FUN_00247520, the last two things FUN_0023f318 does.
    // The placement sub-blob carries a second set of splines besides the
    // camera's: **paths for actors to ride.**
    //
    //   +0x64  u16 count, +0x68 the array (DAT_00354FB4), 0x210 bytes each:
    //            +0x00  u8  the pool slot of the 0x192 a kind-0 record spawns
    //            +0x01  u8  +0x95 for that 0x192; also what FUN_002473a0 matches
    //            +0x02  u8  its hit points
    //            +0x03  u8  kind in the low seven bits, bit 7 "curve built"
    //            +0x04  the waypoint list, a script offset once relocated
    //            +0x08  u32 the lap time in ticks
    //            +0x0C  the curve FUN_00266a78 builds over the waypoints
    //   +0x6C  u16 count, +0x70 the array (DAT_00354FBC), 0x10 bytes each:
    //            +0x00  s16 entity type, +0x02 s8 its +0x95, +0x03 s8 a third
    //            key, then three script offsets -- the answers FUN_002475b8
    //            hands back, the first of which is a path record
    //
    // Kind 1 only builds the curve. Kind 0 also spawns a type 0x192 riding it
    // (FUN_002d8808, original_bug_swarm.h) through `spawnRider`. The curve lives here, keyed by the record's offset,
    // rather than in the record's own 0x204 bytes.
    using WaypointDecoder =
        std::function<bool(std::uint32_t list, std::vector<orphen::ported::psm2::Vec3> &out)>;
    void FUN_002471e8_build_paths(const WaypointDecoder &decode,
                                  const std::function<void(std::uint32_t)> &spawnRider);
    // The search FUN_002473A0, FUN_00247420 and FUN_002474A0 share: the path
    // record whose +0x01 is `id`, 0 for none. **It is bounded by the placement
    // blob's +0x5C, the camera spline count, not by the array's own +0x64** --
    // FUN_002471e8 fills DAT_00354FB8 from the wrong halfword. Every scene
    // that ships riders has at least as many camera splines as paths.
    std::uint32_t DAT_00354fb4_path_of(std::uint8_t id) const;
    // FUN_002475b8(type, id, key, nth, field): the `nth` table row matching all
    // three keys -- a zero key matches anything -- and its answer `field`.
    // Zero when nothing matches, or field is above 2.
    std::uint32_t FUN_002475b8_find(std::int16_t type, std::int8_t id, std::int8_t key,
                                    std::int8_t nth, std::int8_t field) const;
    // A path record's +0x08.
    std::uint32_t pathLapTicks(std::uint32_t record) const
    {
      return record != 0 && record + 0x0Cu <= memory_.size() ? read<std::uint32_t>(record + 8) : 0u;
    }
    // FUN_00266ce8 over a path record's curve. Empty when the record has none.
    std::optional<orphen::ported::psm2::Vec3> FUN_00266ce8_sample_path(std::uint32_t record,
                                                                       float t) const;

    std::size_t windowSize() const { return memory_.size(); }

    // FUN_00244248. `entityId` is the entity's +0x95: below 11 it is a party
    // slot and the request goes through the environment, otherwise it is an
    // actor id and FUN_00247d80 finds the record here. 1 = accepted, -1 = the
    // actor is busy and the caller should retry, 0 = no such block.
    //
    // Public because opcode 0xBD method 0x6F reaches it from the scene script:
    // a cutscene orders a boss around with the same call the battle VM uses.
    std::int32_t FUN_00244248_request_action(const VmEnvironment &environment,
                                             std::int32_t entityId,
                                             std::uint8_t action,
                                             bool force);

  private:
    // A copy of the decoded scene script. The battle data is relocated inside
    // it and the VM writes into the records, so it cannot be a view of
    // SceneScript's own const blob.
    std::vector<std::uint8_t> memory_;
    const orphen::ported::resource::ElfDataReader *executable_ = nullptr;
    std::uint32_t blob_ = 0;         // FUN_0025ba28(0)
    std::uint32_t actorArray_ = 0;   // DAT_00354EB4
    std::uint32_t masterScript_ = 0; // DAT_0031DBD8
    std::uint32_t placement_ = 0;    // DAT_00354FA8
    std::int8_t actorCount_ = 0;     // DAT_00354EBA

    // uGpffffb02c / iGpffffb030: the group count and one actor-array offset per
    // group. FUN_0023f8b8 searches all of them.
    std::vector<std::uint32_t> groupActorArrays_;
    std::uint32_t DAT_00354fa4_ = 0; // DAT_00354F98 + count * 2 + 1
    std::uint32_t cameraSplines_ = 0;      // DAT_00354FAC
    std::uint32_t cameraSplineCount_ = 0;  // DAT_00354FB0
    std::uint32_t paths_ = 0;              // DAT_00354FB4
    std::uint16_t pathCount_ = 0;          // DAT_00354FA8 +0x64
    std::int16_t pathLookupCount_ = 0;     // DAT_00354FB8, +0x5C
    std::uint32_t pathTable_ = 0;          // DAT_00354FBC
    std::int16_t pathTableCount_ = 0;      // DAT_00354FC0
    std::map<std::uint32_t, orphen::ported::camera::Curve3> pathCurves_;

    // The master pseudo-record DAT_0031DBA8's own three fields: +0x2E the
    // yield, +0x30 the program counter, +0x34 the trigger table.
    std::uint32_t masterPc_ = 0;       // DAT_0031DBD8
    std::int16_t masterYield_ = 0;     // DAT_0031DBD6
    std::uint32_t masterTriggers_ = 0; // DAT_0031DBDC
    std::uint32_t masterFlags_ = 0;    // DAT_0031DBE0, the +0x38 opcode 18 raises 0x20 in
    bool masterHalted_ = false;
    std::uint8_t masterHaltOpcode_ = 0;
    std::uint32_t masterHaltOffset_ = 0;
    std::int16_t countdown_ = 0;     // sGpffffb054
    bool actorHalted_ = false;
    std::uint8_t actorHaltOpcode_ = 0;
    std::uint32_t actorHaltOffset_ = 0;

    // One step of the VM on `block`, running opcodes until a handler yields a
    // value that is not negative. False means an opcode this port does not
    // implement; `result` names it and the caller parks the script.
    bool stepVmBlock(VmBlock &block, const VmEnvironment &environment, VmStepResult &result);


    // FUN_00247d80: the index of the record carrying this id, or -1.
    std::int32_t FUN_00247d80_index_for_id(std::uint8_t id) const;

    // FUN_0023eff8: how many records hold a bound *enemy* entity -- id below
    // 0x50, and the entity still carrying that id in +0x95. VM opcode 16's
    // sub-ops 2 and 3 scale their delay by it, so a crowded fight makes every
    // enemy wait proportionally longer between attacks.
    std::int32_t FUN_0023eff8_bound_enemy_count(
        const orphen::ported::entity::EntityPool &pool) const;

    // The three-way test the retarget block applies to a control block's
    // entity before it will aim an enemy at that member.
    bool memberIsTargetable(const VmEnvironment &environment, std::int32_t slot) const;
  };

} // namespace orphen::ported::battle
