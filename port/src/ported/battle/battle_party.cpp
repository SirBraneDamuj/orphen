#include "ported/battle/battle_party.h"

#include <bit>
#include <cmath>

#include "ported/battle/battle_command_input.h"
#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity_sound.h"

#include <algorithm>

namespace orphen::ported::battle
{
  namespace
  {
    // FUN_002d6c68: FUN_00265e28 plus a diagnostic when the pool is full. The
    // port has no equivalent of the "could not spawn type %d" ring buffer at
    // DAT_00326aa8, so this is just the allocation.
    std::int32_t FUN_002d6c68_spawn(const BattleParty::Environment &environment, std::int32_t typeId)
    {
      if (environment.pool == nullptr || environment.descriptors == nullptr)
      {
        return kNoEntity;
      }
      const std::size_t slot =
          environment.pool->FUN_00265e28_allocate_and_initialize(typeId, *environment.descriptors);
      if (slot >= orphen::ported::entity::kEntitySlotCount)
      {
        return kNoEntity;
      }
      return static_cast<std::int32_t>(slot);
    }

    // FUN_00229888: the party roster index -> character type id table at
    // DAT_0031c1f0 = {1, 3, 4, 5, 6, 7, 0x16}. FUN_002298d0 is its inverse, so
    // roster index and loadout row are the same number -- which is what lets
    // FUN_002432d8's roster loop index DAT_003437a0 by `rosterIndex * 3`
    // without going through FUN_002298d0 again.
    constexpr std::int16_t kDAT_0031c1f0[7] = {1, 3, 4, 5, 6, 7, 0x16};

    std::int16_t FUN_00229888_character_id(std::int32_t rosterIndex)
    {
      if (rosterIndex < 0 || rosterIndex > 6)
      {
        return 0;
      }
      return kDAT_0031c1f0[rosterIndex];
    }
  } // namespace

  // ---------------------------------------------------------------- statics

  void BattleParty::loadStaticTables(const orphen::ported::resource::ElfDataReader &elf)
  {
    if (!elf.valid())
    {
      return;
    }

    // FUN_002294b8: FUN_00267da0(0x3437a0, 0x318b50, 0x15).
    for (std::size_t i = 0; i < defaultLoadout_.size(); ++i)
    {
      defaultLoadout_[i] =
          elf.readU8(kDAT_00318b50_defaultLoadout + static_cast<std::uint32_t>(i));
    }
    if (std::all_of(DAT_003437a0_.begin(), DAT_003437a0_.end(), [](std::uint8_t v) { return v == 0; }))
    {
      DAT_003437a0_ = defaultLoadout_;
    }

    // DAT_00324fc8: rows until the item id reads zero. FUN_002432d8's scan
    // stops on the same condition, so the terminator is the row count.
    spellTable_.clear();
    for (std::uint32_t row = 0; row < 64; ++row)
    {
      const std::uint32_t at = kDAT_00324fc8_spellTable + row * kSpellTableStride;
      SpellTableRow entry;
      entry.itemId = elf.readU16(at);
      if (entry.itemId == 0)
      {
        break;
      }
      entry.effectType = elf.readU16(at + 2);
      for (std::size_t i = 0; i < entry.extraTypes.size(); ++i)
      {
        entry.extraTypes[i] = elf.readU16(at + 4 + static_cast<std::uint32_t>(i) * 2);
      }
      entry.family = elf.readU32(kDAT_00325230_spellFamily + row * 4);
      spellTable_.push_back(entry);
    }
  }

  const SpellTableRow *BattleParty::spellRowForItem(std::uint16_t itemId) const
  {
    for (const auto &row : spellTable_)
    {
      if (row.itemId == itemId)
      {
        return &row;
      }
    }
    return nullptr;
  }

  std::int32_t BattleParty::entitySlotAt(std::uint32_t address) const
  {
    const std::int32_t biased = tables_.read<std::int32_t>(address);
    return (biased == 0) ? kNoEntity : biased - 1;
  }

  void BattleParty::setEntitySlotAt(std::uint32_t address, std::int32_t slot)
  {
    tables_.write<std::int32_t>(address, (slot < 0) ? 0 : slot + 1);
  }

  // ------------------------------------------------------------------ reset

  void BattleParty::FUN_0023f288_reset()
  {
    tables_.clearAll();
    sGpffffb052_ = 0;
    DAT_00354ebc_ = 0;
    DAT_00354ecc_ = 0;
    DAT_0031dad0_ = kNoEntity;
    DAT_00354e90_ = kNoEntity;
    DAT_00354e94_ = 0;
    DAT_00354e96_ = 0;
    DAT_00354f80_ = 0;
    markers_.FUN_00267e78_clear();
    markers_.FUN_00247f18_register(0);
    // See the header: not one of FUN_0023f288's clears, and nothing in src/
    // writes it. 1 is what the save state reads and the only value that makes
    // FUN_002432d8's player pass address member 0's masks.
    DAT_00354ebe_ = 1;
  }

  void BattleParty::FUN_002294d0_new_game_reset()
  {
    DAT_003437a0_ = defaultLoadout_;
  }

  void BattleParty::FUN_0022a418_propagate_loadout(bool DAT_003555d3_groupEScene)
  {
    // FUN_0022a418:268-279, nine byte copies: rows 1, 2 and 6 take row 0's
    // three items. **Only on a section-14 scene** -- the block is inside
    // `if (DAT_003555d3 != '\0')`. battle_logo_loaded.p2s (a battle) holds
    // `05 07 01` on rows 0, 1, 2 and 6 alike; a new game's s01_e012 on hardware
    // holds `00 00 00` on rows 1 and 6 and the new-game default on row 2.
    if (!DAT_003555d3_groupEScene)
    {
      return;
    }
    for (const std::size_t row : {std::size_t{1}, std::size_t{2}, std::size_t{6}})
    {
      for (std::size_t slot = 0; slot < kLoadoutSlots; ++slot)
      {
        DAT_003437a0_[row * kLoadoutSlots + slot] = DAT_003437a0_[slot];
      }
    }
  }

  void BattleParty::FUN_002239c8_fill_empty_loadout_slots(std::int32_t iGpffffb284)
  {
    // FUN_002239c8:35-67, every frame, in every game mode -- FUN_002000C0 calls
    // FUN_002239c8 unconditionally and the mode dispatch is inside it. Skips
    // rows 1, 2 and 6, and only runs while the section is neither 0 nor 0xC.
    //
    // An empty slot does *not* get its own default back. Each row has one item
    // it fills any empty slot with, whichever slot it is: the write pointer
    // walks from DAT_003437a0 by slot and adds a per-row constant (`*puVar7`,
    // `puVar7[9]`, `[0xc]`, `[0xf]`), so row 0 gets the Sword (1) in any slot.
    // Rows 1, 2 and 6 have no case at all, so they would never be filled even
    // without the skip.
    if (iGpffffb284 == 0xC || iGpffffb284 == 0)
    {
      return;
    }
    static constexpr std::array<std::uint8_t, kLoadoutRows> kFillItem = {0x01, 0, 0, 0x14, 0x21, 0x2D, 0};
    for (std::size_t row = 0; row < kLoadoutRows; ++row)
    {
      if (row == 1 || row == 2 || row == 6)
      {
        continue;
      }
      for (std::size_t slot = 0; slot < kLoadoutSlots; ++slot)
      {
        const std::size_t at = row * kLoadoutSlots + slot;
        if (DAT_003437a0_[at] == 0)
        {
          DAT_003437a0_[at] = kFillItem[row];
        }
      }
    }
  }


  // ------------------------------------------------------- small shared helpers

  std::int32_t BattleParty::FUN_002494e0_elapsed(const orphen::ported::entity::EntityPool *pool,
                                                 std::uint32_t member,
                                                 std::int16_t divisor) const
  {
    // FUN_002494e0: zero for a divisor of zero, and zero while the entity's
    // state still carries the 0x4000 restart bit -- a just-entered action must
    // not read the previous one's elapsed time.
    if (divisor == 0)
    {
      return 0;
    }
    const std::uint32_t control = BattleTables::controlBlock(member);
    const std::int32_t slot = entitySlotAt(control + control::kEntity08);
    if (slot == kNoEntity || pool == nullptr)
    {
      return 0;
    }
    if ((pool->slot(static_cast<std::size_t>(slot)).state60 & 0x4000) != 0)
    {
      return 0;
    }
    // FUN_00249218: party record +0x3C divided by the divisor. The field is
    // the action timer FUN_00249108 resets and the state handlers accumulate.
    const std::uint16_t timer =
        tables_.read<std::uint16_t>(BattleTables::partyRecord(member) + record::kChargeTimer3c);
    if (timer == 0)
    {
      return 0;
    }
    return static_cast<std::int32_t>(static_cast<std::int32_t>(timer) / divisor);
  }

  void BattleParty::FUN_00249108_clear_turn_flags(std::uint32_t member)
  {
    tables_.write<std::uint16_t>(BattleTables::partyRecord(member) + record::kChargeTimer3c, 0);
  }

  bool BattleParty::FUN_00244bf0_scripted_beat(std::int32_t mode,
                                               const orphen::ported::entity::EntityPool *pool)
  {
    if (mode == 1)
    {
      sGpffffb052_ = static_cast<std::uint16_t>(sGpffffb052_ | 4u);
      return true;
    }
    if (mode != 2)
    {
      return false;
    }
    sGpffffb052_ = static_cast<std::uint16_t>(sGpffffb052_ & 0xFFFBu);
    // (&DAT_0031D7B8)[(sGpffffaf4e - 1) * 0xF]: the player member's entity.
    // The original dereferences it unconditionally; a battle that reaches mode
    // 2 always has one.
    const std::uint32_t member = static_cast<std::uint32_t>(DAT_00354ebe_ - 1);
    const std::int32_t slot = entitySlotAt(BattleTables::controlBlock(member) + control::kEntity08);
    if (pool == nullptr || slot < 0 || static_cast<std::size_t>(slot) >= pool->slotCount())
    {
      return false;
    }
    const auto &entity = pool->slot(static_cast<std::size_t>(slot));
    if (static_cast<std::int16_t>(entity.state60 & 0xBFFFu) < 0x65)
    {
      tables_.write<std::uint8_t>(BattleTables::controlBlock(member) + control::kPendingAction0e, 6);
    }
    // FUN_00249108 indexes by the entity's +0x95, the 1-based party slot.
    if (entity.byte95 >= 1)
    {
      FUN_00249108_clear_turn_flags(static_cast<std::uint32_t>(entity.byte95 - 1));
    }
    return false;
  }

  std::int32_t BattleParty::FUN_002493b8_target(std::uint32_t member) const
  {
    // FUN_002493b8. **Below -3 the target is negated** (0x002493D4: `slti`,
    // then `subu v0, zero, v1` and a 16-bit sign fold). State 106 marks a
    // committed target by storing it negated, and this is what reads it back
    // as a slot. -1..-3 are left alone as "no target".
    const std::int16_t target =
        tables_.read<std::int16_t>(BattleTables::controlBlock(member) + control::kTarget2c);
    if (target < -3)
    {
      return static_cast<std::int16_t>(-target);
    }
    return target;
  }

  void BattleParty::FUN_00249388_set_target(std::uint32_t member,
                                            std::uint32_t gate,
                                            std::int16_t target)
  {
    if ((gate & 0x4000) == 0)
    {
      return;
    }
    tables_.write<std::int16_t>(BattleTables::controlBlock(member) + control::kTarget2c, target);
  }

  std::int32_t BattleParty::effectAnimation(const orphen::ported::entity::EntityPool *pool,
                                            std::uint32_t tableBase,
                                            std::uint32_t member) const
  {
    const std::int32_t slot = entitySlotAt(tableBase + member * 4);
    if (slot == kNoEntity || pool == nullptr)
    {
      // The original dereferences the pointer unguarded; every call site has
      // already tested it against zero, so reaching here means the caller did
      // not and -1 keeps the "not 2" comparison behaving.
      return -1;
    }
    return static_cast<std::int32_t>(pool->slot(static_cast<std::size_t>(slot)).animationA0);
  }

  std::uint8_t BattleParty::selectedSlot(std::int16_t partySlot) const
  {
    if (partySlot < 0)
    {
      return 0;
    }
    return tables_.read<std::uint8_t>(kDAT_0031da65_selectedSlot +
                                      static_cast<std::uint32_t>(partySlot));
  }

  void BattleParty::setSelectedSlot(std::int16_t partySlot, std::uint8_t slot)
  {
    if (partySlot < 0)
    {
      return;
    }
    tables_.write<std::uint8_t>(kDAT_0031da65_selectedSlot + static_cast<std::uint32_t>(partySlot),
                                slot);
  }

  void BattleParty::stepTargetTimers(std::uint16_t frameTicks)
  {
    DAT_00354f80_ = FUN_00248e58_step_timer(DAT_00354f80_, frameTicks);
  }

  void BattleParty::clearTargetTimers()
  {
    DAT_00354e96_ = 0;
    DAT_00354f80_ = 0;
  }

  void BattleParty::FUN_0023f620_count(std::int16_t which, std::int8_t member)
  {
    (void)member;
    if (which >= 0 && static_cast<std::size_t>(which) < DAT_0031dbf8_counters_.size())
    {
      ++DAT_0031dbf8_counters_[static_cast<std::size_t>(which)];
    }
  }

  // ------------------------------------------------------------ the methods

  std::uint32_t BattleParty::FUN_00242de0_end_battle()
  {
    sGpffffb052_ = 0;
    return 0;
  }

  std::uint32_t BattleParty::FUN_00243d18_teardown(const Environment &environment)
  {
    // FUN_00243d18. Every member's type id, flags, state and party slot go back
    // to what FUN_002458a8 recorded, and the five effect entities are released.
    sGpffffb052_ = static_cast<std::uint16_t>(sGpffffb052_ & 0xFFFC);
    // 0x00243D44-0x00243D64. The summon smear's scales and target alpha, and
    // the target readout's timer. uGpffffaf58 (0x00354EC8), a pointer whose
    // +0x10 is zeroed and the pointer dropped, has no port counterpart yet.
    if (environment.DAT_00343878_frameFeedback != nullptr)
    {
      environment.DAT_00343878_frameFeedback->set_DAT_0034387c_scale(0, 0);
      environment.DAT_00343878_frameFeedback->FUN_00264448_set_alpha(0);
    }
    DAT_00354e96_ = 0;
    // 0x00243D6C: FUN_00217e18(0), the battle camera handed back.
    if (environment.camera != nullptr)
    {
      environment.camera->FUN_00217e18_release_manual_camera(false);
    }

    // 0x00243D88-0x00243D94. **When the lead is dying, so are the others left
    // where they lie**: with the lead's +0x12A - +0xBE below 1, any other
    // member whose own pending damage is lethal is skipped, so it keeps its
    // battle type and state. The lead itself is always restored. That is
    // FUN_00249610's lethal-hit branch calling in mid-frame.
    const bool leadSurvives =
        environment.pool == nullptr ||
        static_cast<std::int32_t>(static_cast<std::int16_t>(environment.pool->leadPlayer().staggerTimer12a)) -
                static_cast<std::int32_t>(static_cast<std::int16_t>(environment.pool->leadPlayer().pendingDamageBe)) >
            0;

    for (std::int32_t member = 0; member < static_cast<std::int32_t>(kPartyRecordCount); ++member)
    {
      const std::uint32_t base = BattleTables::partyRecord(static_cast<std::uint32_t>(member));
      const std::int32_t slot = entitySlotAt(base + record::kEntity10);
      if (slot == kNoEntity || environment.pool == nullptr)
      {
        continue;
      }
      auto &entity = environment.pool->slot(static_cast<std::size_t>(slot));
      if (!leadSurvives && member != 0 &&
          static_cast<std::int32_t>(static_cast<std::int16_t>(entity.staggerTimer12a)) -
                  static_cast<std::int32_t>(static_cast<std::int16_t>(entity.pendingDamageBe)) <
              1)
      {
        continue;
      }
      // 0x00243E0C-0x00243E68. Note what is *not* written: +0x04. The record
      // holds it at +0x08 (FUN_002458a8 saves it), but the restore never reads
      // it back. The port did, which this replaces.
      entity.typeId00 = tables_.read<std::int16_t>(base + record::kTypeId04);
      entity.descriptorFlags02 = tables_.read<std::uint16_t>(base + record::kFlags06);
      entity.state60 = 0;
      entity.fadeRamp62 = tables_.read<std::uint16_t>(base + record::kSubState0c);
      entity.spawnParam94 = tables_.read<std::uint8_t>(base + record::kAnim0e);
      entity.byte95 = tables_.read<std::uint8_t>(base + record::kPartySlot0f);
      entity.flags06 = static_cast<std::uint16_t>(entity.flags06 & 0xFFEF);
      entity.battleFlags96 = 0;
      entity.fadeLevel134 = 0;
      // +0x191 down to +0x168, 42 bytes: the whole bone mode table. For a
      // class-1 member the original first runs FUN_0020d9c8 on bones 10, 0x20
      // and 9, which only zero three of the same bytes.
      environment.pool->clearBoneOverrides(static_cast<std::size_t>(slot));
    }

    // The five per-member effect entities.
    for (std::int32_t member = 0; member < DAT_00354ebc_; ++member)
    {
      const std::uint32_t offset = static_cast<std::uint32_t>(member) * 4;
      for (const std::uint32_t table : {kDAT_0031da8c_slotEntity,
                                        kDAT_0031da7c_auraEntity,
                                        kDAT_0031da9c_attackEntity,
                                        kDAT_0031daac_shieldEntity,
                                        kDAT_0031dabc_guardEntity})
      {
        const std::int32_t slot = entitySlotAt(table + offset);
        if (slot != kNoEntity && environment.pool != nullptr)
        {
          environment.pool->releaseSlot(static_cast<std::size_t>(slot));
        }
        tables_.write<std::int32_t>(table + offset, 0);
      }
    }
    if (DAT_0031dad0_ != kNoEntity && environment.pool != nullptr)
    {
      environment.pool->releaseSlot(static_cast<std::size_t>(DAT_0031dad0_));
      DAT_0031dad0_ = kNoEntity;
    }
    // 0x00243F40: FUN_00206a90() then FUN_00206ce0(), cut a voice line still
    // playing. Mixer-level, unported here as in state 102.
    return 0;
  }

  void BattleParty::bindSlot(const Environment &environment,
                             std::int32_t member,
                             std::int32_t maskMember,
                             std::int32_t slot,
                             std::uint8_t itemId)
  {
    if (environment.items == nullptr)
    {
      return;
    }
    const auto record = environment.items->FUN_00229688_record(itemId);
    if (!record.has_value())
    {
      return;
    }

    const std::uint32_t memberU = static_cast<std::uint32_t>(member);
    const std::uint32_t slotU = static_cast<std::uint32_t>(slot);
    const std::int8_t kind = record->kindByte();

    // FUN_002432d8:75 / :207. `cStack_d9` is item record +0x27.
    tables_.write<std::int8_t>(kDAT_0031da2e_kinds + memberU * 3 + slotU, kind);

    // :76-102 / :209-237. The kind byte picks which of the five mask pairs the
    // slot binds to, and DAT_0031d168[slot] is the button that fires it.
    const std::uint32_t maskBase = BattleTables::buttonMask(static_cast<std::uint32_t>(maskMember));
    const std::uint32_t controlBase = BattleTables::controlBlock(memberU);
    std::uint32_t field = 0;
    if (kind == 0)
    {
      tables_.write<std::uint16_t>(
          controlBase + control::kFlags10,
          static_cast<std::uint16_t>(tables_.read<std::uint16_t>(controlBase + control::kFlags10) | 0x10));
      field = mask::kTriggerAttack04;
    }
    else
    {
      tables_.write<std::uint16_t>(
          controlBase + control::kFlags10,
          static_cast<std::uint16_t>(tables_.read<std::uint16_t>(controlBase + control::kFlags10) | 0x20));
      if (kind >= 1)
      {
        field = mask::kTriggerSpellA0c;
      }
      else if (kind == -1)
      {
        field = mask::kTriggerSpellC1c;
      }
      else
      {
        field = mask::kTriggerSpellB14;
      }
    }
    tables_.write<std::uint32_t>(maskBase + field,
                                 tables_.read<std::uint32_t>(maskBase + field) |
                                     kDAT_0031d168_slotButtons[slotU]);

    // :110 / :240. The item id itself, for the HUD and FUN_0023f620's counters.
    tables_.write<std::uint8_t>(kDAT_0031da22_itemIds + memberU * 3 + slotU, itemId);

    // :111-126 / :241-255. The spell table lookup, which is what names the
    // effect entity FUN_00242df0 will spawn.
    if (const SpellTableRow *row = spellRowForItem(itemId); row != nullptr)
    {
      tables_.write<std::uint16_t>(kDAT_0031da3a_effectTypes + memberU * 6 + slotU * 2,
                                   row->effectType);
      if (member == 0)
      {
        // :125 writes DAT_0031da54 only in the player pass. It is not indexed
        // by member, and with six members DAT_0031da3a's own stride runs over
        // it -- see the aliasing note in battle_tables.h.
        tables_.write<std::uint32_t>(kDAT_0031da54_family + slotU * 4, row->family);
      }
    }
  }

  namespace
  {
    // FUN_002432d8:128-145 / :257-274, the element block. The item record's
    // +0x18..+0x27 is a sixteen-entry array indexed by element -- 0 physical,
    // 1 lightning, 2 wind, 4 fire, 5 dark, 10 ice -- holding that element's
    // power. The first non-zero entry is the spell's element, and the party
    // record gets `1 << index` as a mask plus the power beside it.
    struct ElementBinding
    {
      bool found = false;
      std::uint16_t mask = 0;
      std::uint8_t power = 0;
    };

    ElementBinding findElement(const orphen::ported::resource::ItemRecord &record)
    {
      ElementBinding binding;
      if (record.elementTable[0] != 0)
      {
        binding.found = true;
        binding.mask = 1;
        binding.power = record.elementTable[0];
        return binding;
      }
      for (std::size_t index = 1; index <= 0xF; ++index)
      {
        if (record.elementTable[index] != 0)
        {
          binding.found = true;
          binding.mask = static_cast<std::uint16_t>(1u << index);
          binding.power = record.elementTable[index];
          return binding;
        }
      }
      return binding;
    }
  } // namespace

  void BattleParty::buildPlayerSlots(const Environment &environment)
  {
    // FUN_002432d8:67-150. The player's loadout row comes from party record 0's
    // class through FUN_002298d0, and its masks are written at
    // DAT_00354ebe - 1, which is member 0.
    const std::int32_t maskMember = DAT_00354ebe_ - 1;
    const std::uint32_t recordBase = BattleTables::partyRecord(0);
    const std::int16_t characterClass = tables_.read<std::int16_t>(recordBase + record::kClass00);
    const int loadoutRow = orphen::ported::entity::FUN_002298d0_character_class(characterClass);

    // `puVar20` only advances on a slot that had an item, so the +0x18 blocks
    // are packed while the +0x14 bytes stay slot-indexed. Reproduced, not
    // tidied: an empty Triangle slot really does move Circle's element block
    // down to index 0.
    std::uint32_t blockCursor = recordBase + record::kSpellBlock18;

    for (std::int32_t slot = 0; slot < static_cast<std::int32_t>(kLoadoutSlots); ++slot)
    {
      const std::size_t at = static_cast<std::size_t>(loadoutRow) * kLoadoutSlots +
                             static_cast<std::size_t>(slot);
      if (at >= DAT_003437a0_.size())
      {
        continue;
      }
      const std::uint8_t itemId = DAT_003437a0_[at];
      if (itemId == 0)
      {
        continue;
      }
      bindSlot(environment, 0, maskMember, slot, itemId);

      if (environment.items == nullptr)
      {
        continue;
      }
      const auto record = environment.items->FUN_00229688_record(itemId);
      if (!record.has_value())
      {
        continue;
      }
      const ElementBinding element = findElement(*record);
      if (!element.found)
      {
        continue;
      }
      tables_.write<std::uint8_t>(recordBase + record::kSpellByte14 + static_cast<std::uint32_t>(slot),
                                  record->byte07);
      tables_.write<std::uint16_t>(blockCursor, element.mask);
      // The one place --spell-power-scale applies. Off (1.0) by default; the
      // byte is what it is in the item record then, and this is a plain write.
      const float scaled = static_cast<float>(element.power) * debugSpellPowerScale_;
      const auto power = static_cast<std::uint8_t>(
          scaled < 0.0f ? 0.0f : (scaled > 255.0f ? 255.0f : scaled));
      tables_.write<std::uint8_t>(blockCursor + 2, power);
      tables_.write<std::uint8_t>(blockCursor + 3, record->byte08);
      blockCursor += 4;
    }

    // :151. The Square mask is not chosen by any item -- it is DAT_0031d174
    // written outright, which is why the shield is always on Square no matter
    // what the three assignable slots hold.
    tables_.write<std::uint32_t>(BattleTables::buttonMask(0) + mask::kTriggerGuard24,
                                 kDAT_0031d174_guardButton);
  }

  void BattleParty::buildMemberSlots(const Environment &environment,
                                     std::int32_t member,
                                     std::int32_t loadoutRow)
  {
    const std::uint32_t recordBase = BattleTables::partyRecord(static_cast<std::uint32_t>(member));
    std::uint32_t blockCursor = recordBase + record::kSpellBlock18;

    for (std::int32_t slot = 0; slot < static_cast<std::int32_t>(kLoadoutSlots); ++slot)
    {
      const std::size_t at = static_cast<std::size_t>(loadoutRow) * kLoadoutSlots +
                             static_cast<std::size_t>(slot);
      if (at >= DAT_003437a0_.size())
      {
        continue;
      }
      const std::uint8_t itemId = DAT_003437a0_[at];
      if (itemId == 0)
      {
        continue;
      }
      bindSlot(environment, member, member, slot, itemId);

      if (environment.items == nullptr)
      {
        continue;
      }
      const auto record = environment.items->FUN_00229688_record(itemId);
      if (!record.has_value())
      {
        continue;
      }
      const ElementBinding element = findElement(*record);
      if (!element.found)
      {
        continue;
      }
      tables_.write<std::uint8_t>(recordBase + record::kSpellByte14 + static_cast<std::uint32_t>(slot),
                                  record->byte07);
      tables_.write<std::uint16_t>(blockCursor, element.mask);
      tables_.write<std::uint8_t>(blockCursor + 2, element.power);
      tables_.write<std::uint8_t>(blockCursor + 3, record->byte08);
      blockCursor += 4;
    }

    tables_.write<std::uint32_t>(
        BattleTables::buttonMask(static_cast<std::uint32_t>(member)) + mask::kTriggerGuard24,
        kDAT_0031d174_guardButton);
  }

  std::uint32_t BattleParty::FUN_002432d8_build_battle_party(const Environment &environment,
                                                             std::int32_t param1,
                                                             std::int32_t param2)
  {
    if (param1 == 1)
    {
      return FUN_00243d18_teardown(environment);
    }
    if (environment.pool == nullptr)
    {
      return 0;
    }

    // FUN_002432d8:46. Bit 1 is "the party has been built"; FUN_00243f80
    // tests it to decide whether it has to build one first.
    sGpffffb052_ = static_cast<std::uint16_t>(sGpffffb052_ | 2);

    // :47-51, the five clears. Their sizes are what pin the table extents.
    tables_.FUN_00267e78_clear(kDAT_0031d3c8_partyRecords, 1000);
    tables_.FUN_00267e78_clear(kDAT_0031d7b0_controlBlocks, 600);
    tables_.FUN_00267e78_clear(kDAT_0031da08_spellAux, kSpellAuxSize);
    tables_.FUN_00267e78_clear(kDAT_0031dc18_buttonMasks, 0xF0);
    tables_.FUN_00267e78_clear(kDAT_0031dd08_cooldowns, 0x3C);
    DAT_00354ecc_ = 0;

    // :53-66. Party record 0 and control block 0 are the lead player, taken
    // from pool slot 0 outright rather than through the roster.
    auto &lead = environment.pool->leadPlayer();
    const std::uint32_t record0 = BattleTables::partyRecord(0);
    FUN_002458a8_fill_party_record(0, lead, 0);
    tables_.write<std::int16_t>(record0 + record::kClass00,
                                static_cast<std::int16_t>(lead.typeId00 < 0 ? -lead.typeId00
                                                                            : lead.typeId00));
    lead.byte95 = 1;      // DAT_0058bf45
    lead.spawnParam94 = 0; // DAT_0058bf44
    lead.state60 = 0;      // DAT_0058bf10
    lead.fadeRamp62 = 0;   // DAT_0058bf12
    // DAT_0058bf46 = 2: entity +0x96, the byte after the party slot.
    if (param2 == 0)
    {
      // DAT_0058bfda = DAT_0058bfd8, i.e. +0x12A = +0x128 -- start the battle
      // at full health.
      lead.staggerTimer12a = lead.maxHitPoints128;
    }
    FUN_00245978_fill_control_block(0, lead, 0);

    DAT_00354ebc_ = 1;
    buildPlayerSlots(environment);

    // :156-290. Roster entries 1..6. FUN_00229888 and FUN_002298d0 are
    // inverses, so the roster index doubles as the loadout row.
    for (std::int32_t rosterIndex = 0; rosterIndex < 7; ++rosterIndex)
    {
      if (environment.DAT_00343692_partySlots == nullptr ||
          static_cast<std::size_t>(rosterIndex) >= environment.partySlotCount)
      {
        break;
      }
      const std::uint16_t poolSlot = environment.DAT_00343692_partySlots[rosterIndex];
      if (poolSlot == 0x100 || poolSlot == 0)
      {
        continue;
      }
      // :164. The scan stops before the seventh roster entry no matter what it
      // holds; class 0x16 members come in through the pool scan below instead.
      if (rosterIndex == 6)
      {
        break;
      }
      if (poolSlot >= orphen::ported::entity::kEntitySlotCount)
      {
        continue;
      }
      if (DAT_00354ebc_ >= static_cast<std::int16_t>(kPartyRecordCount))
      {
        break;
      }

      const std::int32_t member = DAT_00354ebc_;
      auto &entity = environment.pool->slot(poolSlot);
      const std::uint32_t base = BattleTables::partyRecord(static_cast<std::uint32_t>(member));
      tables_.write<std::int16_t>(base + record::kClass00, FUN_00229888_character_id(rosterIndex));
      FUN_002458a8_fill_party_record(member, entity, static_cast<std::int32_t>(poolSlot));

      // :169-194. The member is retyped to 0x5C -- the battle actor type --
      // keeping the sign the entity already carried.
      entity.typeId00 = static_cast<std::int16_t>(entity.typeId00 < 0 ? -0x5C : 0x5C);
      entity.halfword04 = static_cast<std::uint16_t>(entity.halfword04 & 0xFFEE);
      entity.descriptorFlags02 = static_cast<std::uint16_t>(entity.descriptorFlags02 | 1);
      entity.byte95 = static_cast<std::uint8_t>(member + 1);
      entity.spawnParam94 = 0;
      entity.state60 = 0;
      entity.fadeRamp62 = 0;
      // :190-194. The member's combat stats come out of its *roster* record,
      // not out of FUN_00251dc0 -- `puStack_c0[2]` is DAT_00343688 + 0x02 and
      // `puStack_c0[7]` is + 0x07, both read as signed bytes. +0x128 and +0x12A
      // take the same one, so a member joins the battle at full health.
      if (environment.DAT_00343688_partyRecords != nullptr &&
          static_cast<std::size_t>(rosterIndex) < environment.partySlotCount)
      {
        const auto &record = environment.DAT_00343688_partyRecords[rosterIndex];
        const auto hitPoints =
            static_cast<std::uint16_t>(static_cast<std::int8_t>(record.halfword02));
        entity.maxHitPoints128 = hitPoints;
        entity.staggerTimer12a = hitPoints;
        entity.attackPower12c =
            static_cast<std::uint16_t>(static_cast<std::int8_t>(record.byte07));
      }
      FUN_00245978_fill_control_block(member, entity, static_cast<std::int32_t>(poolSlot));

      buildMemberSlots(environment, member, rosterIndex);
      DAT_00354ebc_ = static_cast<std::int16_t>(DAT_00354ebc_ + 1);
    }

    // :292. FUN_00267DA0(0x31DAD4, DAT_00354FA8 + 0x18, 0x30): the encounter
    // ships each member's AI settings, four 0xC-byte rows -- +0x00 the
    // aggression the delay opcode's sub-op 1 scales by, +0x04 the target mode
    // FUN_002478A8 picks by, +0x05..+0x08 the weights opcode 13 sub-op 0x40
    // rolls loadout kinds against. s14_e005 gives every member 0x78 and
    // weights 1, 50, 50, 1. Without them every weight was zero and a
    // companion's order never chose anything.
    if (environment.encounter != nullptr && environment.encounter->DAT_00354fa8_placement() != 0)
    {
      const std::uint32_t source = environment.encounter->DAT_00354fa8_placement() + 0x18u;
      for (std::uint32_t offset = 0; offset < 0x30u; ++offset)
      {
        tables_.write<std::uint8_t>(kDAT_0031dad4_memberAi + offset,
                                    environment.encounter->read<std::uint8_t>(source + offset));
      }
    }

    // :291-330. One class-0x16 member picked out of the pool by type, if the
    // scene has one. Left out of this slice: it is an ally the enemy-side work
    // drives, and nothing in s14_e012 reaches it before the player is live.

    // :331. The shared hit effect every member's guard spawns against.
    DAT_0031dad0_ = FUN_002d6c68_spawn(environment, 0x1E3);
    return 0;
  }

  // FUN_002d86b0(targetSlot, offset): one 0x192 target cursor, riding the pool
  // slot named. Returns the cursor's own slot, or -1.
  //
  //   +0x19A  the slot it rides
  //   +0x1A0..+0x1A8  a world offset, zero for a battle cursor
  //   +0x133  -(trunc(target +0x54 / 160) + 12), the depth bias that pulls the
  //           marker in front of the thing it is drawn over
  //   animation 13, the shrink-in; FUN_002d73e8 takes it to 10 when it ends
  //
  // The two conditional +0x198 bits are skipped: bit 4 comes from the member's
  // 0x31DA6C word bit 0x20 (a state the port never raises) and bit 0x20 from
  // the target being one of the types 0x6E..0x7A with a non-zero +0x60.
  static std::int32_t FUN_002d86b0_spawn_cursor(const BattleParty::Environment &environment,
                                                std::int32_t targetSlot,
                                                float offsetX = 0.0f,
                                                float offsetY = 0.0f,
                                                float offsetZ = 0.0f,
                                                std::int8_t depthOverride = 0)
  {
    const std::int32_t slot = FUN_002d6c68_spawn(environment, 0x192);
    if (slot < 0)
    {
      return -1;
    }
    auto &cursor = environment.pool->slot(static_cast<std::size_t>(slot));
    const auto &target = environment.pool->slot(static_cast<std::size_t>(targetSlot));
    cursor.cursorTarget19a = static_cast<std::int16_t>(targetSlot);
    // The original zeroes the triple and then copies the caller's three floats
    // over it when the pointer is non-null; the marker table is the only caller
    // that passes one, and it passes the row's own +0x08.
    cursor.cursorOffsetX1a0 = offsetX;
    cursor.cursorOffsetY1a4 = offsetY;
    cursor.cursorOffsetZ1a8 = offsetZ;
    const auto scaled = static_cast<std::int8_t>(static_cast<std::int32_t>(target.radius54 / 160.0f));
    cursor.depthBias133 = static_cast<std::int8_t>(-(scaled + 12));
    // FUN_00247F28's fourth argument overrides that bias outright. Zero means
    // "keep what FUN_002D86B0 worked out", which is what every caller passes.
    if (depthOverride != 0)
    {
      cursor.depthBias133 = depthOverride;
    }
    orphen::ported::entity::FUN_00225bc8_set_animation(cursor, 13);
    return slot;
  }

  // The two services FUN_00247F28 and FUN_00248040 reach for. Bound once,
  // because the marker table outlives any single Environment.
  void BattleParty::bindTargetMarkers(const Environment &environment,
                                      std::function<void(std::int32_t slot)> FUN_00265ec0_destroy)
  {
    Environment captured;
    captured.pool = environment.pool;
    captured.descriptors = environment.descriptors;
    markers_.FUN_002d86b0_spawn_cursor = [captured](std::int32_t targetSlot, float x, float y,
                                                    float z, std::int8_t depthOverride) {
      if (captured.pool == nullptr || targetSlot < 0 ||
          static_cast<std::size_t>(targetSlot) >= captured.pool->slotCount())
      {
        return -1;
      }
      return FUN_002d86b0_spawn_cursor(captured, targetSlot, x, y, z, depthOverride);
    };
    markers_.FUN_00265ec0_destroy = std::move(FUN_00265ec0_destroy);
  }

  void BattleParty::FUN_0023fd30_pre_battle(const Environment &environment,
                                            BattleEncounter &encounter,
                                            std::uint32_t frameTicks)
  {
    if (environment.pool == nullptr || !encounter.available())
    {
      return;
    }
    const std::int16_t before = encounter.sGpffffb054_countdown();
    if (before == 0)
    {
      return;
    }

    // :354-356. Three steps a frame, each FUN_00248e00's sixteenth of a tick.
    std::int16_t countdown = before;
    for (int step = 0; step < 3; ++step)
    {
      countdown = FUN_00248e00_step_slow(countdown, static_cast<std::int32_t>(frameTicks));
    }
    encounter.setSGpffffb054_countdown(countdown);
    if (countdown != 0)
    {
      return;
    }

    // :358-375. The frame it lands on zero, every record holding an entity gets
    // a cursor and keeps its slot in +0x0D. The `iGpffffaf50 == 0` gate is the
    // 0x3253C0 marker mode, which a normal battle leaves null.
    if (markers_.registered())
    {
      return;
    }
    const std::int32_t count = encounter.DAT_00354eba_actorCount();
    for (std::int32_t index = 0; index < count; ++index)
    {
      const std::uint32_t at = encounter.record(static_cast<std::size_t>(index));
      const std::int32_t entity = encounter.entitySlot(at);
      if (entity < 0)
      {
        continue;
      }
      const std::int32_t cursor = FUN_002d86b0_spawn_cursor(environment, entity);
      if (cursor < 0)
      {
        continue;
      }
      encounter.write<std::uint8_t>(at + actor::kCursor0d, static_cast<std::uint8_t>(cursor));
      // FUN_002d73c0(cursor, 1): a record already out of the fight gets its
      // cursor dimmed the moment it appears.
      if ((encounter.read<std::uint32_t>(at + actor::kFlags38) & 0x40u) != 0)
      {
        environment.pool->slot(static_cast<std::size_t>(cursor)).cursorFlags198 |= 0x20u;
      }
    }
  }

  void BattleParty::FUN_002d8948_attach_cursor(const Environment &environment,
                                               BattleEncounter &encounter,
                                               std::size_t slot)
  {
    if (environment.pool == nullptr || slot >= environment.pool->slotCount())
    {
      return;
    }
    const std::int32_t cursor =
        FUN_002d86b0_spawn_cursor(environment, static_cast<std::int32_t>(slot));
    // FUN_0023eb78 is FUN_0023eba0(id, 0): only a record with its entity bound.
    const std::uint32_t at = encounter.FUN_0023eba0_find(environment.pool->slot(slot).byte95, false);
    if (at != 0)
    {
      // The original stores `(cursor - pool) / 0x1D8` as a byte, so a failed
      // spawn's null lands as a garbage slot; the port writes 0xFF instead.
      encounter.write<std::uint8_t>(at + actor::kCursor0d,
                                    static_cast<std::uint8_t>(cursor < 0 ? 0xFF : cursor));
    }
  }

  // FUN_002de5b8(1) and FUN_002de500 (0x002de5b8 / 0x002de500): **the pause.**
  //
  // Both walk the whole 256-slot entity pool and set or clear bit 0x800 of
  // +0x02 on every live slot. Bit 0x800 is the gate FUN_00239ce0 and
  // FUN_002261e0 already skip on, so raising it stops every behaviour and every
  // physics step in the scene at once -- there is no separate "battle paused"
  // state anywhere, just this one bit on everything.
  //
  // FUN_002de5b8's argument 1 is the *battle* form, and its three exemptions
  // are what keep the display alive while the field is frozen: type 0x192 (the
  // target cursors), type 0x6A, and anything already carrying +0x02 bits
  // 0x180. FUN_002de500 has no exemptions -- it lifts the bit off everything.
  static void FUN_002de5b8_freeze(orphen::ported::entity::EntityPool &pool)
  {
    for (std::size_t slot = 0; slot < pool.slotCount(); ++slot)
    {
      if (pool.status(slot) == orphen::ported::entity::SlotStatus::Free)
      {
        continue;
      }
      auto &entity = pool.slot(slot);
      if (entity.typeId00 == 0x192 || entity.typeId00 == 0x6A ||
          (entity.descriptorFlags02 & 0x180u) != 0)
      {
        continue;
      }
      entity.descriptorFlags02 = static_cast<std::uint16_t>(entity.descriptorFlags02 | 0x800u);
    }
  }

  static void FUN_002de500_unfreeze(orphen::ported::entity::EntityPool &pool)
  {
    for (std::size_t slot = 0; slot < pool.slotCount(); ++slot)
    {
      if (pool.status(slot) == orphen::ported::entity::SlotStatus::Free)
      {
        continue;
      }
      auto &entity = pool.slot(slot);
      entity.descriptorFlags02 = static_cast<std::uint16_t>(entity.descriptorFlags02 & 0xF7FFu);
    }
  }

  // FUN_0023c340 (0x0023c340), reached from opcode 0xBD method 0x68
  // (FUN_00242cf0) whenever script variable 25 holds 500 -- which the master
  // battle script sets with VM opcode 12, and which s14_e012's per-frame entry
  // then calls once a frame, 400 times in 400 frames.
  //
  // Most of it is the camera: it picks a spline pair out of DAT_00354FAC and
  // swings the view onto the target while the display is up. That half is not
  // ported. What is ported is the half the player feels -- **while
  // DAT_00354E96 is running, every entity except the cursors is frozen** -- and
  // the timer that spends it. Every D-pad step in FUN_002462c8 re-arms the
  // timer to 0xF00, so holding a direction keeps the field stopped.
  //
  // DAT_00354E90 is the entity the display is aimed at, and the whole block is
  // skipped without one: a battle with nothing targetable never freezes.
  bool BattleParty::FUN_0023da10_victory_camera(const Environment &environment,
                                                const BattleEncounter &encounter,
                                                std::uint32_t frameTicks)
  {
    // :12-15. Suspended, or carrying bit 4 or 0x10: nothing, and the caller
    // takes the zero as "done".
    if (DAT_00354ecc_ != 0 || (DAT_00354fc2() & 4u) != 0 || (DAT_00354fc2() & 0x10u) != 0)
    {
      return false;
    }
    if (environment.pool == nullptr)
    {
      return false;
    }
    const auto &pool = *environment.pool;

    // :19-56. Pick the subject once: walking the table from the front, the
    // bound record with the smallest non-zero death count whose entity still
    // has a type and still answers to the record's id.
    if (DAT_00354e88_closeUpSubject_ < 0)
    {
      std::uint8_t best = 0xFF;
      for (std::int32_t index = 0; index < encounter.DAT_00354eba_actorCount(); ++index)
      {
        const std::uint32_t at = encounter.record(static_cast<std::size_t>(index));
        const std::uint8_t dead = encounter.read<std::uint8_t>(at + actor::kAlive0c);
        if (dead == 0 || dead >= best)
        {
          continue;
        }
        const std::int32_t slot = encounter.entitySlot(at);
        if (slot < 0 || static_cast<std::size_t>(slot) >= orphen::ported::entity::kEntitySlotCount)
        {
          continue;
        }
        const auto &entity = pool.slot(static_cast<std::size_t>(slot));
        if (entity.typeId00 == 0 ||
            static_cast<std::int8_t>(entity.byte95) !=
                static_cast<std::int8_t>(encounter.read<std::uint8_t>(at + actor::kId00)))
        {
          continue;
        }
        best = dead;
        DAT_00354e88_closeUpSubject_ = slot;
      }
      if (DAT_00354e88_closeUpSubject_ < 0)
      {
        return false;
      }
      sGpffffaf2e_closeUpType_ = pool.slot(static_cast<std::size_t>(DAT_00354e88_closeUpSubject_)).typeId00;
      DAT_00571b80_cameraWork_.FUN_00267e78_clear();
      uGpffffaf30_closeUpTicks_ = 0x1E00;
    }

    // :58-71. Spend the frame; while any is left, hold the shot.
    if (uGpffffaf30_closeUpTicks_ == 0)
    {
      return false;
    }
    const auto left = static_cast<std::uint16_t>(uGpffffaf30_closeUpTicks_ - frameTicks);
    uGpffffaf30_closeUpTicks_ = static_cast<std::int16_t>(left) < 0 ? std::uint16_t{0} : left;
    if (uGpffffaf30_closeUpTicks_ == 0)
    {
      return false;
    }
    if (environment.camera != nullptr)
    {
      // 0x0023DB18-0x0023DB34: -45.0 in $f12, the rate in $f13, five steps,
      // mode 7.
      FUN_0023e790_close_up(*environment.camera,
                            pool.slot(static_cast<std::size_t>(DAT_00354e88_closeUpSubject_)), -45.0f,
                            kfGpffff8770_closeUpOrbitRate, 5, 7, DAT_00571b80_cameraWork_,
                            environment.DAT_003551f8_sceneEntry, pool.slot(0).facingRadians5c,
                            static_cast<std::int32_t>(frameTicks));
    }
    return true;
  }

  void BattleParty::FUN_0023c340_target_display(const Environment &environment,
                                                const BattleEncounter &encounter,
                                                std::uint32_t frameTicks)
  {
    // FUN_00233818 runs from inside this function, so its output is rebuilt
    // here and stays empty on every frame the readout is down.
    targetDisplaySprites_.clear();
    targetDisplayQuads_.clear();

    if (environment.pool == nullptr)
    {
      return;
    }
    // :34-40. Not in a battle: everything the display owns is dropped.
    if ((DAT_00354fc2() & 1) == 0)
    {
      DAT_00354e88_closeUpSubject_ = -1;
      DAT_00354e90_ = -1;
      DAT_00354e94_ = 0;
      DAT_00354e96_ = 0;
      DAT_00354fb2_ = 0xFFFF;
      return;
    }
    // :41-43. No camera splines, no battle camera -- and no display either,
    // because the whole function turns round here. FUN_00246fc0 fills this from
    // the encounter blob's placement sub-blob.
    if (encounter.DAT_00354fac_cameraSplines() == 0)
    {
      return;
    }
    // :44-47. DAT_00354ECC is the "battle suspended" gate. Note it re-arms the
    // spline rather than leaving one half-run.
    if (DAT_00354ecc_ != 0)
    {
      DAT_00354fb2_ = 0xFFFF;
      return;
    }

    // :51-61. Bit 4 of DAT_00354FC2 is the battle's cutscene bit, which opcode
    // 0xBD method 0x76 (FUN_00244BF0) raises and drops around a scripted beat.
    // While it is up the battle camera is not driven at all -- the shot is the
    // scene script's -- and an open target display is shut, unfreezing the
    // pool, exactly once. The spline is let go too, so the battle picks a fresh
    // pair when the bit drops. s14_e004's intermission is the user: without
    // this the battle splines kept flying over it.
    if ((DAT_00354fc2() & 4u) != 0)
    {
      DAT_00354fb2_ = 0xFFFF;
      if (DAT_00354e96_ != 0)
      {
        DAT_00354e90_ = -1;
        FUN_002de500_unfreeze(*environment.pool);
        DAT_00354e96_ = 0;
      }
      return;
    }

    // :48-140. Nothing armed: pick a spline pair and install it. Everything
    // else in the function assumes one is running.
    if (DAT_00354fb2_ == 0xFFFF)
    {
      FUN_0023c340_select_spline(environment, encounter);
    }

    // :142-147. The display is down: lift the freeze once, and only once.
    if (DAT_00354e96_ == 0)
    {
      if (DAT_00354e90_ > 0)
      {
        DAT_00354e90_ = -1;
        FUN_002de500_unfreeze(*environment.pool);
      }

      // :209-240 (0x0023C8A4-0x0023C9DC). **The held shot.** The member the
      // player drives is in action 0x83 with +0x96 bit 4 up -- something has
      // it in its grip, and FUN_00249610 has frozen it in pose 0x1D -- or its
      // control block carries 0x400: the camera leaves the spline and frames
      // the victim, 2.5 units out at 30 degrees off its facing, standing
      // still. A victim whose +0x192 names a carrier frames the carrier
      // instead, from 90 degrees and turning slowly. Either way the workspace
      // mode is left at 2, so the frame the grip lets go re-arms a fresh
      // spline below.
      if (environment.camera != nullptr && DAT_00354ebe_ >= 1 &&
          DAT_00354ebe_ <= static_cast<std::int16_t>(kControlBlockCount))
      {
        const std::uint32_t control = BattleTables::controlBlock(static_cast<std::uint32_t>(DAT_00354ebe_ - 1));
        const std::int32_t victimSlot = entitySlotAt(control + control::kEntity08);
        if (tables_.read<std::uint8_t>(control + control::kCurrentAction0f) == 0x83 &&
            victimSlot != kNoEntity)
        {
          const auto &victim = environment.pool->slot(static_cast<std::size_t>(victimSlot));
          const bool held = (victim.battleFlags96 & 4u) != 0;
          // 0x0023C8F0: +0x38 bit 0x800 instead raises DAT_00354E8C, the
          // two-frame smear pulse, which the port does not model.
          if (held || (tables_.read<std::uint32_t>(control + control::kFlags38) & 0x400u) != 0)
          {
            const std::int16_t carrier = victim.parentSlot192;
            if (carrier == -1)
            {
              // 0x0023C944-0x0023C98C: past 0x1E0 ticks, a victim in pose 0x1C
              // also gets a 0x78 smear at alpha 0x50. It rests on
              // FUN_0023C340's per-frame smear reset at 0x0023C3B4, which the
              // port does not have, so it is named rather than written. The
              // 0x7D's grip poses 0x1D and never reaches it.
              FUN_0023e090_frame_subject(*environment.camera, victim, kDAT_0035266c_heldAngle, 0.0f,
                                         kHeldDistanceMilli, 2, DAT_00571b80_cameraWork_,
                                         environment.DAT_003551f8_sceneEntry,
                                         static_cast<std::int32_t>(frameTicks));
              return;
            }
            const std::int32_t carrierSlot = carrier < 0 ? static_cast<std::int16_t>(-carrier) : carrier;
            if (static_cast<std::size_t>(carrierSlot) < orphen::ported::entity::kEntitySlotCount)
            {
              FUN_0023e090_frame_subject(*environment.camera,
                                         environment.pool->slot(static_cast<std::size_t>(carrierSlot)),
                                         kDAT_00352674_carrierAngle, kDAT_00352678_carrierRate,
                                         kHeldDistanceMilli, 2, DAT_00571b80_cameraWork_,
                                         environment.DAT_003551f8_sceneEntry,
                                         static_cast<std::int32_t>(frameTicks));
            }
            return;
          }
        }
      }

      // :299-306 and 0x0023D02C. The camera workspace's mode byte is how every
      // other shot in FUN_0023C340 -- the target framing here, and the reaction
      // shots that are not ported -- hands the camera back: it is left non-zero,
      // and this frame answers by re-arming from scratch. So the shot after a
      // target display is a *fresh* spline, not the one that was interrupted.
      if (DAT_00571b80_cameraWork_.byte00_mode != 0)
      {
        DAT_00571b80_cameraWork_.FUN_00267e78_clear();
        DAT_00354fb2_ = 0xFFFF;
        return;
      }

      // LAB_0023D04C, by way of LAB_0023CCAC. The port reaches it unconditionally
      // because the branches in between are the parts of FUN_0023C340 this slice
      // leaves out: DAT_00355C90/C94/C98 are the per-action framing modes, and
      // DAT_00354E84/E8C the reaction shots. All read zero here.
      FUN_0023c340_step_spline(environment, frameTicks);
      return;
    }

    // :148-179. The display is up. DAT_00354E8C is the cinematic-camera mode
    // the port does not model, so it is always zero here.
    if (DAT_00354e90_ <= 0)
    {
      return;
    }
    // :156-176. The readout is built once, on the frame the timer is armed,
    // and drawn every frame until it runs out.
    if (DAT_00354e96_ == kTargetDisplayTicks)
    {
      FUN_0023c340_build_target_display(environment);
    }
    FUN_00233818_draw(DAT_005715b8_targetDisplay_, targetDisplayEnvironment(environment),
                      targetDisplaySprites_, targetDisplayQuads_);

    DAT_00354e96_ = FUN_00248e58_step_timer(DAT_00354e96_, static_cast<std::uint16_t>(frameTicks));
    FUN_002de5b8_freeze(*environment.pool);

    FUN_0023c340_frame_target(environment, frameTicks);
  }

  TargetDisplayEnvironment BattleParty::targetDisplayEnvironment(const Environment &environment) const
  {
    TargetDisplayEnvironment display;
    display.pool = environment.pool;
    display.stats = environment.stats;
    display.objectStats = environment.objectStats;
    display.DAT_00355208_objectGroup = environment.DAT_00355208_objectGroup;
    display.font = environment.font;
    return display;
  }

  // FUN_0023C340:159-175, the two type fixups either side of FUN_002334E8.
  //
  // Neither is cosmetic. A 0x192 is the target cursor itself, which has no row
  // of its own: it is stamped 0x86, or 0x87 when its +0x94 says so, only for
  // the length of the lookup. And a party character -- types 0x6C..0x7A -- has
  // its hit points forced to 1 while the caption is formatted, so an ally's
  // readout always says HP:  1 rather than its real total.
  void BattleParty::FUN_0023c340_build_target_display(const Environment &environment)
  {
    const auto slot = static_cast<std::size_t>(DAT_00354e90_);
    if (environment.pool == nullptr || slot >= orphen::ported::entity::kEntitySlotCount)
    {
      return;
    }
    auto &entity = environment.pool->slot(slot);
    const TargetDisplayEnvironment display = targetDisplayEnvironment(environment);

    if (entity.typeId00 == 0x192)
    {
      const std::int16_t saved = entity.typeId00;
      entity.typeId00 = entity.spawnParam94 == 1 ? 0x87 : 0x86;
      FUN_002334e8_build(DAT_005715b8_targetDisplay_, display, slot);
      entity.typeId00 = saved;
      return;
    }
    if (static_cast<std::uint16_t>(entity.typeId00 - 0x6C) < 0x0F)
    {
      const std::uint16_t saved = entity.staggerTimer12a;
      entity.staggerTimer12a = 1;
      FUN_002334e8_build(DAT_005715b8_targetDisplay_, display, slot);
      entity.staggerTimer12a = saved;
      return;
    }
    FUN_002334e8_build(DAT_005715b8_targetDisplay_, display, slot);
  }

  // :48-140 and 0x0023C3E4-0x0023C5C4. Arm one of the encounter's camera
  // spline pairs.
  //
  // This is the shot the battle actually plays in: a pair of cubic curves --
  // one for the eye, one for the look-at -- that the camera walks back and
  // forth along, holding each pair for the better part of half a minute before
  // picking a different one at random. It is why the battle view drifts rather
  // than sitting behind the player's shoulder.
  void BattleParty::FUN_0023c340_select_spline(const Environment &environment,
                                               const BattleEncounter &encounter)
  {
    const std::uint32_t count = encounter.DAT_00354fb0_cameraSplineCount();
    if (environment.camera == nullptr || count == 0 ||
        !environment.FUN_0025d618_decode_waypoints)
    {
      return;
    }
    const auto random = [&environment] {
      return environment.FUN_00216868_random ? environment.FUN_00216868_random() : 0u;
    };

    // :50-52. FUN_00267E78(0x571B80, 0x70) then FUN_00217E18(0): the workspace
    // and any installed camera both go, so FUN_00217E88 below is not refused.
    DAT_00571b80_cameraWork_.FUN_00267e78_clear();
    environment.camera->FUN_00217e18_release_manual_camera(false);

    // :53-77. Which pair. With one there is no choice; otherwise it is the next
    // one round plus a random skip, which is a walk that never lands on the one
    // just played. DAT_00355CA0 is the three-entry override FUN_0023C310 fills
    // for a scripted shot -- it reads -1 here, because nothing in this slice
    // reaches the VM opcode that sets it.
    std::uint16_t index = 0;
    if (count > 1)
    {
      index = static_cast<std::uint16_t>(
          (DAT_00354e9a_ + 1u + random() % (count - 1u)) % count);
    }

    DAT_00354fb2_ = index;
    DAT_00354e9a_ = index;

    const auto spline = encounter.cameraSpline(index);
    // Word 1 is the eye and word 0 the look-at -- see BattleEncounter::
    // CameraSpline for why round that way.
    if (!environment.FUN_0025d618_decode_waypoints(spline.eyeList, splineEyePoints_) ||
        !environment.FUN_0025d618_decode_waypoints(spline.lookAtList, splineLookAtPoints_))
    {
      DAT_00354fb2_ = 0xFFFF;
      return;
    }
    // FUN_00217E88: FUN_00217D70 on the first point of each, then a
    // three-component curve over each list. It builds no roll/zoom curve, which
    // is what the empty spans mean.
    environment.camera->FUN_00217fe8_set_camera_path(splineEyePoints_, {}, {},
                                                     splineLookAtPoints_);

    DAT_00355c8c_ = spline.duration;

    // :64-71. Where along it to start, how long to stay, and which way to run.
    // The start is capped at five sixths of the duration so a pair never opens
    // at its own far end, and the dwell is one of two values -- 0xB400 or
    // 0xC300 ticks, about 24 or 26 seconds at the nominal 0x20 a frame.
    if (DAT_00355c8c_ > 0)
    {
      const std::int32_t span = DAT_00355c8c_ / 2 + DAT_00355c8c_ / 3;
      DAT_00355c88_ = span > 0 ? static_cast<std::int32_t>((random() & 0xFFFFu) % span) : 0;
    }
    else
    {
      DAT_00355c88_ = 0;
    }
    DAT_00355ca8_ = static_cast<std::int32_t>(((random() & 1u) * 0x780u + 0x5A00u) * 2u);
    DAT_00355c80_ = (random() & 1u) != 0 ? 1 : -1;
  }

  // LAB_0023D04C, 0x0023D04C-0x0023D2BC minus the DAT_00354E98 debug orbit.
  void BattleParty::FUN_0023c340_step_spline(const Environment &environment,
                                             std::uint32_t frameTicks)
  {
    if (environment.camera == nullptr || DAT_00354fb2_ == 0xFFFF)
    {
      return;
    }
    auto &camera = *environment.camera;

    // The battle camera owns the projection outright: zoom back to 1.0 and roll
    // flat every frame. DAT_0035565C, written zero beside them, is not ported.
    camera.setZoomLog2(1.0f);
    camera.setRoll(0.0f);

    camera.FUN_00217f38_step_camera_path(DAT_00355c88_, DAT_00355c8c_);

    const std::int32_t ticks = static_cast<std::int32_t>(frameTicks);
    DAT_00355ca8_ -= ticks;
    DAT_00355c88_ += ticks * DAT_00355c80_;

    // Dwell spent: drop the pair, and the next frame picks another.
    if (DAT_00355ca8_ < 1)
    {
      DAT_00355ca8_ = 0;
      DAT_00354fb2_ = 0xFFFF;
    }

    // Ping-pong. Note the test is on the position *after* the step, so a pair
    // turns round on the frame it would have run past an end rather than
    // clamping there.
    if (DAT_00355c88_ >= DAT_00355c8c_ || DAT_00355c88_ <= 0)
    {
      DAT_00355c80_ = static_cast<std::int16_t>(-DAT_00355c80_);
    }
    DAT_00571b80_cameraWork_.byte00_mode = 0;
  }

  // :180-205 and 0x0023C780-0x0023C860. The camera half of the display: the
  // first sixty frames swing onto the target, the last sixty orbit it.
  void BattleParty::FUN_0023c340_frame_target(const Environment &environment,
                                              std::uint32_t frameTicks)
  {
    if (environment.camera == nullptr || environment.pool == nullptr)
    {
      return;
    }
    const std::size_t targetSlot = static_cast<std::size_t>(DAT_00354e90_);
    if (targetSlot >= orphen::ported::entity::kEntitySlotCount)
    {
      return;
    }
    auto &camera = *environment.camera;
    // DAT_0058BED0/D4/D8, DAT_0058BF08 and DAT_0058BF0C are all pool slot 0 --
    // the player -- read straight out of the pool rather than through the
    // control block.
    const auto &player = environment.pool->slot(0);
    const auto &target = environment.pool->slot(targetSlot);

    // FUN_00217D40 and FUN_00217D10 are both no-ops unless cGpffffb6e1 already
    // reads 0x23. It does: the spline the frame opened with installed one.
    if (camera.cGpffffb6e1_subMode() != 0x23)
    {
      return;
    }

    if (DAT_00354e96_ > 0x780)
    {
      // :183-190. Once, on the frame the display opens: throw the look point
      // eight units out in front of the player, so the swing starts from the
      // direction the character is facing rather than from wherever the follow
      // camera happened to be pointing.
      if (DAT_00354e94_ != 0)
      {
        camera.FUN_00217d10_set_look_at(
            {std::cos(player.facingRadians5c) * 8.0f + player.positionX20,
             std::sin(player.facingRadians5c) * 8.0f + player.positionZ24,
             player.positionY28 + player.height58 * 0.5f});
      }

      if (FUN_0023db98_swing_look_to_target(camera, player, target, kSwingSteps,
                                            DAT_00571b80_cameraWork_) == -1)
      {
        // Too close to swing. Drop straight to the hold, which is what the
        // second half of the window runs.
        DAT_00354e96_ = 0x780;
      }
      return;
    }

    // :192-196. The hold. Entry offset zero, so the orbit opens on the
    // player-to-target line and walks away from it at DAT_00352668 a tick.
    FUN_0023de20_orbit_target(camera, player, target, static_cast<std::int32_t>(targetSlot),
                              0.0f, kDAT_00352668_orbitRate, kOrbitDistanceMilli, kOrbitMode,
                              DAT_00571b80_cameraWork_, frameTicks);
  }


  void BattleParty::FUN_002458a8_fill_party_record(std::int32_t member,
                                                   const orphen::ported::entity::OriginalEntity &entity,
                                                   std::int32_t poolSlot)
  {
    const std::uint32_t base = BattleTables::partyRecord(static_cast<std::uint32_t>(member));
    tables_.write<std::int16_t>(base + record::kTypeId04,
                                static_cast<std::int16_t>(entity.typeId00 < 0 ? -entity.typeId00
                                                                              : entity.typeId00));
    tables_.write<std::uint16_t>(base + record::kFlags06, entity.descriptorFlags02);
    tables_.write<std::uint16_t>(base + record::kFlags08, entity.halfword04);
    tables_.write<std::uint16_t>(base + record::kState0a, entity.state60);
    tables_.write<std::uint16_t>(base + record::kSubState0c, entity.fadeRamp62);
    tables_.write<std::uint8_t>(base + record::kAnim0e, entity.spawnParam94);
    tables_.write<std::uint8_t>(base + record::kPartySlot0f, entity.byte95);
    setEntitySlotAt(base + record::kEntity10, poolSlot);
  }

  void BattleParty::FUN_00245978_fill_control_block(std::int32_t member,
                                                    const orphen::ported::entity::OriginalEntity &entity,
                                                    std::int32_t poolSlot)
  {
    const std::uint32_t base = BattleTables::controlBlock(static_cast<std::uint32_t>(member));
    tables_.write<std::uint8_t>(base + control::kPartySlot00, entity.byte95);
    setEntitySlotAt(base + control::kEntity08, poolSlot);

    // FUN_0030bd20 is the EE float-to-int truncation; the block keeps the
    // position at ten units per world unit, twice.
    const auto tenths = [](float value) {
      return static_cast<std::int16_t>(static_cast<std::int32_t>(value * 10.0f));
    };
    tables_.write<std::int16_t>(base + control::kPosX14, tenths(entity.positionX20));
    tables_.write<std::int16_t>(base + control::kPosY16, tenths(entity.positionZ24));
    tables_.write<std::int16_t>(base + control::kPosZ18, tenths(entity.positionY28));
    tables_.write<std::int16_t>(base + control::kPosX26, tenths(entity.positionX20));
    tables_.write<std::int16_t>(base + control::kPosY28, tenths(entity.positionZ24));
    tables_.write<std::int16_t>(base + control::kPosZ2a, tenths(entity.positionY28));
  }

  std::uint32_t BattleParty::FUN_00243f80_start_battle(const Environment &environment)
  {
    // FUN_00243f80:9-11. Method 2 builds the party itself if method 3 has not
    // already run, which is why a scene can call either order.
    if ((sGpffffb052_ & 2) == 0)
    {
      FUN_002432d8_build_battle_party(environment, 0, 0);
    }
    sGpffffb052_ = static_cast<std::uint16_t>(sGpffffb052_ | 1);

    // :14-59. Every member's entity goes to state 0x4078 -- 0x4000 is the
    // restart modifier and 0x78 is state 120, the battle-ready idle -- and its
    // control block records where it stood.
    for (std::int32_t member = 0; member < DAT_00354ebc_; ++member)
    {
      const std::uint32_t base = BattleTables::controlBlock(static_cast<std::uint32_t>(member));
      const std::int32_t slot = entitySlotAt(base + control::kEntity08);
      if (slot == kNoEntity || environment.pool == nullptr)
      {
        continue;
      }
      auto &entity = environment.pool->slot(static_cast<std::size_t>(slot));
      entity.state60 = 0x4078;
      const auto tenths = [](float value) {
        return static_cast<std::int16_t>(static_cast<std::int32_t>(value * 10.0f));
      };
      tables_.write<std::int16_t>(base + control::kPosX14, tenths(entity.positionX20));
      tables_.write<std::int16_t>(base + control::kPosY16, tenths(entity.positionZ24));
      tables_.write<std::int16_t>(base + control::kPosZ18, tenths(entity.positionY28));
      tables_.write<std::int16_t>(base + control::kPosX26, tenths(entity.positionX20));
      tables_.write<std::int16_t>(base + control::kPosY28, tenths(entity.positionZ24));
      tables_.write<std::int16_t>(base + control::kPosZ2a, tenths(entity.positionY28));
    }

    FUN_00242df0_spawn_spell_entities(environment);

    // :62-84. Every member starts with no target (FUN_00249388(entity, 0x4000,
    // -1)) and a *pending* action 6 -- `sb 6, -0x22(s0)` at 0x002441A0, s0
    // being control +0x30, so +0x0E, not the current byte. FUN_0024A360
    // spends it on the member's next update: state 0x4078, current 6.
    //
    // Members other than 0 also get their AI script installed at control
    // +0x30: PTR_DAT_0031D1F0 for class 3, nothing for class 0x16, and
    // PTR_DAT_0031D1A8 for everyone else. Both are battle-VM scripts in the
    // executable itself, which BattleEncounter reads above its
    // kExecutableWindow, so the address is stored as the original stores it.
    // The general one is the whole of a companion's mind: wait, let opcode 13
    // sub-op 0x40 roll a loadout slot and order it, wait a random beat, let
    // sub-op 0x20 turn a held charge into its release, wait for the action to
    // finish, and loop.
    for (std::int32_t member = 0; member < DAT_00354ebc_; ++member)
    {
      const std::uint32_t base = BattleTables::controlBlock(static_cast<std::uint32_t>(member));
      tables_.write<std::int16_t>(base + control::kTarget2c, -1);
      tables_.write<std::uint8_t>(base + control::kPendingAction0e, 6);
      if (member == 0)
      {
        continue;
      }
      const std::int16_t characterClass = tables_.read<std::int16_t>(
          BattleTables::partyRecord(static_cast<std::uint32_t>(member)) + record::kClass00);
      std::uint32_t script = kPTR_DAT_0031d1a8_allyScript;
      if (characterClass == 3)
      {
        script = kPTR_DAT_0031d1f0_class3AllyScript;
      }
      else if (characterClass == 0x16)
      {
        script = 0;
      }
      tables_.write<std::uint32_t>(base + control::kScriptPc30, script);
    }
    return 0;
  }

  void BattleParty::FUN_00242df0_spawn_spell_entities(const Environment &environment)
  {
    if (environment.pool == nullptr)
    {
      return;
    }

    // :40-64. One type-399 marker per member: FUN_002d9ae8(control +0x08).
    //
    // The +0x198 write is the one that matters. It names the member's entity
    // as a pool slot, and FUN_002d9c88 copies that entity's position every
    // frame; a ring left at 0 rides the lead, so every member's ring stacked
    // under Orphen and the companions stood on bare ground. FUN_002d9ae8 does
    // not touch +0x06 -- the 0x10 the aura loop below sets is the aura's own.
    for (std::int32_t member = 0; member < DAT_00354ebc_; ++member)
    {
      const std::uint32_t control = BattleTables::controlBlock(static_cast<std::uint32_t>(member));
      const std::int16_t characterClass = tables_.read<std::int16_t>(
          BattleTables::partyRecord(static_cast<std::uint32_t>(member)) + record::kClass00);
      if (characterClass == 0x16 || characterClass == -0x16)
      {
        continue;
      }
      // The original divides whatever pointer +0x08 holds; a member with no
      // entity would get a garbage slot. Every member the battle builds has
      // one, so the port skips the case rather than invent the garbage.
      const std::int32_t owner = entitySlotAt(control + control::kEntity08);
      if (owner == kNoEntity)
      {
        continue;
      }
      const std::int32_t marker = FUN_002d6c68_spawn(environment, 399);
      if (marker != kNoEntity)
      {
        // 0x002D9B28-0x002D9B5C.
        auto &entity = environment.pool->slot(static_cast<std::size_t>(marker));
        entity.scale14c = 1.0f;
        entity.fadeLevel134 = 2;
        entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 1);
        entity.scaleZ150 = 1.0f;
        entity.animationA0 = 0;
        entity.byte95 = 0;
        entity.markerRingTimer19c = 0;
        entity.markerCaster198 = static_cast<std::uint16_t>(owner & 0xFF);
      }
      setEntitySlotAt(kDAT_0031da8c_slotEntity + static_cast<std::uint32_t>(member) * 4, marker);
    }

    // :66-86. The aura, type 0x118, one per member.
    for (std::int32_t member = 0; member < DAT_00354ebc_; ++member)
    {
      const std::int16_t characterClass = tables_.read<std::int16_t>(
          BattleTables::partyRecord(static_cast<std::uint32_t>(member)) + record::kClass00);
      if (characterClass == 0x16 || characterClass == -0x16)
      {
        continue;
      }
      const std::int32_t aura = FUN_002d6c68_spawn(environment, 0x118);
      if (aura != kNoEntity)
      {
        // :74-82. +0x198 is a word store, so it clears the victim and the
        // status halfword at +0x19A together; +0x19C gets member + 1 as an
        // integer, over the bits the port reads as the float height.
        auto &entity = environment.pool->slot(static_cast<std::size_t>(aura));
        entity.auraVictim198 = 0;
        entity.auraStatus19a = 0;
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 1);
        entity.auraHeight19c = std::bit_cast<float>(static_cast<std::int32_t>(member + 1));
        entity.scaleZ150 = 1.0f;
        entity.scale14c = 1.0f;
        entity.animationA0 = 0;
      }
      setEntitySlotAt(kDAT_0031da7c_auraEntity + static_cast<std::uint32_t>(member) * 4, aura);
    }

    // :88-172. The two spell entities: the first slot whose kind byte is zero
    // goes to DAT_0031da9c, the first whose kind byte is *not* zero goes to
    // DAT_0031daac. With Orphen's shipped loadout that is Cross (Sword of the
    // Fallen Devil, kind 0) and Triangle (Hand of Pyro, kind 12) -- Circle's
    // Bite of Lightning has a kind of -2 and is reached through the state
    // handlers rather than held here.
    const auto spawnFirstMatching = [&](std::uint32_t destination, bool wantZeroKind) {
      for (std::int32_t member = 0; member < DAT_00354ebc_; ++member)
      {
        const std::uint32_t memberU = static_cast<std::uint32_t>(member);
        tables_.write<std::int32_t>(destination + memberU * 4, 0);
        const std::int16_t characterClass =
            tables_.read<std::int16_t>(BattleTables::partyRecord(memberU) + record::kClass00);
        if (characterClass == 0x16 || characterClass == -0x16)
        {
          continue;
        }
        for (std::uint32_t slot = 0; slot < kLoadoutSlots; ++slot)
        {
          const std::int8_t kind =
              tables_.read<std::int8_t>(kDAT_0031da2e_kinds + memberU * 3 + slot);
          const std::uint16_t effectType =
              tables_.read<std::uint16_t>(kDAT_0031da3a_effectTypes + memberU * 6 + slot * 2);
          if ((kind == 0) != wantZeroKind || effectType == 0)
          {
            continue;
          }
          const std::int32_t spawned = FUN_002d6c68_spawn(environment, effectType);
          if (spawned != kNoEntity)
          {
            auto &entity = environment.pool->slot(static_cast<std::size_t>(spawned));
            entity.animationA0 = 1;
            entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 1);
            entity.parentSlot192 = -1;
            entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
            entity.attachBone194 = 0;
            if (!wantZeroKind)
            {
              entity.state60 = 0;
            }
          }
          setEntitySlotAt(destination + memberU * 4, spawned);
          break;
        }
      }
    };
    spawnFirstMatching(kDAT_0031da9c_attackEntity, true);
    spawnFirstMatching(kDAT_0031daac_shieldEntity, false);

    // :173-200. The guard, type 0x1C7 -- Square's shield, the same for every
    // member and independent of the loadout.
    for (std::int32_t member = 0; member < DAT_00354ebc_; ++member)
    {
      const std::uint32_t memberU = static_cast<std::uint32_t>(member);
      tables_.write<std::int32_t>(kDAT_0031dabc_guardEntity + memberU * 4, 0);
      const std::int16_t characterClass =
          tables_.read<std::int16_t>(BattleTables::partyRecord(memberU) + record::kClass00);
      if (characterClass == 0x16 || characterClass == -0x16)
      {
        continue;
      }
      const std::int32_t guard = FUN_002d6c68_spawn(environment, 0x1C7);
      if (guard != kNoEntity)
      {
        auto &entity = environment.pool->slot(static_cast<std::size_t>(guard));
        entity.flags06 = static_cast<std::uint16_t>(entity.flags06 | 0x10);
        entity.halfword08 = static_cast<std::uint16_t>(entity.halfword08 | 1);
        entity.animationA0 = 1;
        entity.state60 = 0;
        entity.parentSlot192 = -1;
        entity.attachBone194 = 0;
      }
      setEntitySlotAt(kDAT_0031dabc_guardEntity + memberU * 4, guard);
    }
  }

  std::uint32_t BattleParty::FUN_00244cc0_equip_spell(std::uint32_t packed, std::int64_t spellId,
                                                      std::uint8_t *DAT_003437b8_itemCounts)
  {
    // FUN_00244cc0. `packed & 0xF` is the slot and `(packed >> 8) & 0xF` the
    // loadout row; s14_e012 calls it with 0x300..0x302, 0x400..0x402 and
    // 0x500..0x502, i.e. all three slots of rows 3, 4 and 5.
    const std::uint32_t slot = packed & 0xFu;
    const std::uint32_t row = (packed >> 8) & 0xFu;
    if (slot >= kLoadoutSlots || row >= kLoadoutRows)
    {
      return 0;
    }
    const std::size_t at = row * kLoadoutSlots + slot;

    // The high-bits-clear case: `param_3` is the item id outright.
    if ((static_cast<std::uint64_t>(spellId) & 0xFFFFFFFFFFFF0000ull) == 0)
    {
      const std::uint8_t itemId = static_cast<std::uint8_t>(spellId & 0xFFFF);
      const std::uint8_t previous = DAT_003437a0_[at];
      if (previous != itemId)
      {
        if (DAT_003437b8_itemCounts[itemId] != 0 && row != 2)
        {
          DAT_003437b8_itemCounts[itemId] =
              static_cast<std::uint8_t>(DAT_003437b8_itemCounts[itemId] - 1);
        }
        DAT_003437a0_[at] = itemId;
        DAT_003437b8_itemCounts[previous] =
            static_cast<std::uint8_t>(DAT_003437b8_itemCounts[previous] + 1);
      }
      return 0;
    }

    // The negative case swaps within the row rather than pulling from stock.
    // Not reached by s14_e012; recorded rather than modelled so a scene that
    // does reach it says so instead of silently equipping the wrong spell.
    return 0xFFFFFFFFu;
  }

} // namespace orphen::ported::battle
