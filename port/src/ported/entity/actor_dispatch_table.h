#pragma once

#include "ported/resource/elf_data_reader.h"

#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity
{

  // Native counterpart of the type dispatch inside src/FUN_00239ce0.c
  // (0x00239ce0): resolves an entity type id to the address of the native
  // behavior function that runs for it every frame.
  //
  // Actor behavior in this engine is not script. FUN_00239ce0 walks the entity
  // pool and calls a function selected by the entity's type id through four
  // function-pointer tables compiled into SLUS_200.11. Those tables are static
  // data, so they are read out of the executable through ElfDataReader rather
  // than transcribed. See analyzed/actor_frame_dispatch.c.

  // The four tables, by the labels the decompiled sources use. They are
  // contiguous -- 0x31C6C0 + 0x7B*4 == 0x31C8AC and 0x31C8B0 + 0x7F*4 ==
  // 0x31CAAC -- so this is one array the compiler split into four base pointers
  // with biased indices.
  constexpr std::uint32_t kPTR_FUN_0031c6c0_primaryHandlers = 0x0031C6C0;
  constexpr std::uint32_t kPTR_FUN_0031c8b0_secondaryHandlers = 0x0031C8B0;
  constexpr std::uint32_t kPTR_LAB_0031cab0_tertiaryHandlers = 0x0031CAB0;
  constexpr std::uint32_t kPTR_LAB_0031ce90_sharedHandlers = 0x0031CE90;

  // The do-nothing handler most table entries point at. It has no body in src/
  // because it is a bare `jr ra`; it is implemented, not unknown.
  constexpr std::uint32_t kFUN_00239e78_noOp = 0x00239E78;

  // Entities in the map-streamed id bands do not go through a table at all;
  // FUN_00239ce0 calls this directly.
  constexpr std::uint32_t kFUN_002cfe08_streamedProp = 0x002CFE08;

  // Taken instead of the type handler when entity +0x04 has bit 0x800.
  constexpr std::uint32_t kFUN_0023a568_fade = 0x0023A568;

  // Which of FUN_00239ce0's branches a type id fell into. Reported so the actor
  // inventory can say why an id resolved the way it did.
  enum class ActorHandlerSource : std::uint8_t
  {
    None = 0,  // type <= 0, or no executable loaded
    Streamed,  // ids 0x272.., 0x373.., 0x474.. -> FUN_002cfe08, no table
    Shared,    // PTR_LAB_0031ce90, indexed (id - 0x1F1)
    Secondary, // PTR_FUN_0031c8b0, indexed (id - 0x7C)
    Tertiary,  // PTR_LAB_0031cab0, indexed (id - 0xFC)
    Primary,   // PTR_FUN_0031c6c0, indexed (id - 1)
  };

  struct ActorHandler
  {
    ActorHandlerSource source = ActorHandlerSource::None;
    // PS2 address of the behavior function, or 0 when it could not be resolved.
    std::uint32_t address = 0;
    // Where the pointer was read from; 0 for the table-free streamed path.
    std::uint32_t slotAddress = 0;
  };

  // The *second* dispatch. Most type handlers are a thin shell: open the freeze
  // gate, then index a per-type-family table with the entity's state at +0x60.
  // These tables are static data in the executable too, so they are read rather
  // than transcribed. Contents confirmed by reading SLUS_200.11:
  //
  //   PTR_LAB_0031e1d0  12 entries, FUN_0025ab68, party members (types 3..7).
  //                     States 0 and 6 both point at 0x0025ABB8, which is a bare
  //                     `jr ra; nop` -- a real no-op, not a stub. State 5 is a
  //                     null pointer and is never entered.
  //   PTR_FUN_00326660  20 entries, FUN_002cd0a0, the type 0x62 enemy.
  //                     State 7 is null.
  constexpr std::uint32_t kPTR_LAB_0031e1d0_partyStates = 0x0031E1D0;
  constexpr std::size_t kPartyStateCount = 12;
  constexpr std::uint32_t kPTR_FUN_00326660_enemy62States = 0x00326660;
  constexpr std::size_t kEnemy62StateCount = 20;
  // The two battle enemies s14_e012 fields. Both tables are followed in the
  // executable by unrelated data -- 0x00325970's tenth word is already a float
  // -- so the counts are the handler runs, not a guess.
  constexpr std::uint32_t kPTR_FUN_00325970_enemy80States = 0x00325970;
  constexpr std::size_t kEnemy80StateCount = 9;
  constexpr std::uint32_t kPTR_FUN_00325B40_enemy8aStates = 0x00325B40;
  constexpr std::size_t kEnemy8aStateCount = 20;
  // Type 0x8B, the training dummy s14_e031 stands in front of. Twelve
  // handlers: 0x00325B60 + 12*4 is 0x00325B90, whose first words are 3, 5, 7
  // and 9 -- data, not code -- so the run really does end at 11.
  constexpr std::uint32_t kPTR_FUN_00325B60_enemy8bStates = 0x00325B60;
  constexpr std::size_t kEnemy8bStateCount = 12;
  // Type 0x93, the s14_e004 tentacle monster. Seventeen handlers: the word at
  // 0x00325CC4 is null and 0x00325CC8 starts the next type's table.
  constexpr std::uint32_t kPTR_FUN_00325c80_enemy93States = 0x00325C80;
  constexpr std::size_t kEnemy93StateCount = 17;
  // Types 0x7C and 0x7D, s14_e005's flock and the thing that hovers over it.
  // Ten and nine handlers: 0x00325840 is the next table, and its word 9 is
  // null with a different type's run starting at word 10.
  constexpr std::uint32_t kPTR_FUN_00325818_enemy7cStates = 0x00325818;
  constexpr std::size_t kEnemy7cStateCount = 10;
  constexpr std::uint32_t kPTR_FUN_00325840_enemy7dStates = 0x00325840;
  constexpr std::size_t kEnemy7dStateCount = 9;
  // Types 0x83 and 0x8D, s14_e032's ice cross and grabber. Twelve and nine
  // handlers: 0x00325A48 is already a float (-0.004) and 0x00325BD4 is null.
  constexpr std::uint32_t kPTR_FUN_00325a18_enemy83States = 0x00325A18;
  constexpr std::size_t kEnemy83StateCount = 12;
  constexpr std::uint32_t kPTR_FUN_00325bb0_enemy8dStates = 0x00325BB0;
  constexpr std::size_t kEnemy8dStateCount = 9;
  // The element objects: PTR_FUN_00326EF8 for types 0x6E..0x72 (FUN_002F0810)
  // and PTR_LAB_00326F18 for type 0x74 (FUN_002F08B8). Three handlers each;
  // the fourth word of both is null.
  constexpr std::uint32_t kPTR_FUN_00326ef8_elementStates = 0x00326EF8;
  constexpr std::uint32_t kPTR_FUN_00326f08_healingStates = 0x00326F08;
  constexpr std::uint32_t kPTR_LAB_00326f18_fieldEffectStates = 0x00326F18;
  constexpr std::size_t kElementStateCount = 3;

  // Type 0x63, the field monster at 0x002D5A50. Nine handlers: the tenth word
  // is null and 0x00326A70 starts the next type's table.
  constexpr std::uint32_t kPTR_FUN_00326a48_walker63States = 0x00326A48;
  constexpr std::size_t kWalker63StateCount = 9;

  // Type 0x64, the sand worm. Thirteen handlers; the fourteenth word is null.
  constexpr std::uint32_t kPTR_FUN_00326698_sandWorm64States = 0x00326698;
  constexpr std::size_t kSandWorm64StateCount = 13;

  // Type 0x82, the mimic. Twelve handlers: 0x00325A18 starts type 0x83's table.
  constexpr std::uint32_t kPTR_FUN_003259e8_mimic82States = 0x003259E8;
  constexpr std::size_t kMimic82StateCount = 12;

  // Type 0x89, s14_e046's burrower. Nine handlers, FUN_002892D8..FUN_0028A540.
  constexpr std::uint32_t kPTR_FUN_00325b18_burrower89States = 0x00325B18;
  constexpr std::size_t kBurrower89StateCount = 9;
  // Type 0x85, s14_e038's leaper. Eleven handlers, then a null.
  constexpr std::uint32_t kPTR_FUN_00325a68_leaper85States = 0x00325A68;
  constexpr std::size_t kLeaper85StateCount = 11;
  // Type 0x99, s14_e013's skeleton: ten handlers, and its bones' seven after.
  constexpr std::uint32_t kPTR_FUN_00326050_boneman99States = 0x00326050;
  constexpr std::size_t kBoneman99StateCount = 10;
  constexpr std::uint32_t kPTR_LAB_00326078_bonemanBoneStates = 0x00326078;
  constexpr std::size_t kBonemanBoneStateCount = 7;
  // Type 0xA5, s14_e006's charger: eight handlers, then floats.
  constexpr std::uint32_t kPTR_FUN_00326620_chargerA5States = 0x00326620;
  constexpr std::size_t kChargerA5StateCount = 8;
  // Type 0x86, a swarm's runner: two handlers, then type 0x87's.
  constexpr std::uint32_t kPTR_FUN_003552c0_runner86States = 0x003552C0;
  constexpr std::size_t kRunner86StateCount = 2;
  // Type 0x87, a swarm's bug: two handlers, then two nulls.
  constexpr std::uint32_t kPTR_FUN_003552c8_bug87States = 0x003552C8;
  constexpr std::size_t kBug87StateCount = 2;

  // 0x0025ABB8: `jr ra; nop`, verified in the executable.
  constexpr std::uint32_t kLAB_0025abb8_noOp = 0x0025ABB8;

  class ActorDispatchTable
  {
  public:
    ActorDispatchTable() = default;
    explicit ActorDispatchTable(const orphen::ported::resource::ElfDataReader *elf) : elf_(elf) {}

    bool available() const { return elf_ != nullptr && elf_->valid(); }

    // FUN_00239ce0's range selection. The streamed bands resolve without an
    // executable, because that path is a direct call rather than a table read.
    ActorHandler FUN_00239ce0_resolve(std::int16_t typeId) const;

    // Classifies an id without needing the ELF, so the report can distinguish
    // "no executable loaded" from "this type never had a handler".
    static ActorHandlerSource sourceForTypeId(std::int16_t typeId);

    // One entry of a state table. Returns 0 when there is no executable or the
    // state is out of range; a null entry in the table reads back as 0 too, and
    // in both tables that means the state is never entered.
    std::uint32_t stateHandler(std::uint32_t tableAddress, std::size_t stateCount, std::uint16_t state) const;

  private:
    const orphen::ported::resource::ElfDataReader *elf_ = nullptr;
  };

} // namespace orphen::ported::entity
