#pragma once

// Battle setup: everything script opcode 0xBD's low methods reach.
//
//   src/FUN_00242a18.c   the method table itself, which is opcode 0xBD's whole
//                        body once FUN_00263e80 has evaluated the operands
//   src/FUN_002432d8.c   method 3 -- build the battle party from the roster
//   src/FUN_00243f80.c   method 2 -- start the battle
//   src/FUN_00242de0.c   method 1 -- stop it
//   src/FUN_00243d18.c   the teardown method 3 runs with param_1 == 1
//   src/FUN_00242df0.c   spawn the per-member spell effect entities
//   src/FUN_00244cc0.c   method 0x78 -- equip a spell into a loadout slot
//
// **Battle entry is script-driven.** docs/battle_mode_activation.md concluded
// the opposite -- that no SCR opcode enters battle mode and only the debug menu
// FUN_00268e20 writes cGpffffb663. Both halves of that are wrong:
//
//   - FUN_0022a418:49 raises DAT_003555d3 for any scene reached with bit
//     0x20000 of the scene request set, which is every MCB0 section-14 scene.
//     Section 14 holds 63 scenes and is the battle section.
//   - s14_e012's script calls 0xBD method 3 at blob 0x0816 and 0x0a2a, and
//     method 2 at 0x09a5 and 0x0bb0. Those are the battle.
//
// The pair FUN_002239c8:117 tests is DAT_003555d3 and bit 0 of sGpffffb052,
// and bit 0 is exactly what method 2 sets and method 1 clears.

#include "ported/battle/battle_camera.h"
#include "ported/battle/battle_encounter.h"
#include "ported/battle/battle_tables.h"
#include "ported/battle/battle_target_display.h"
#include "ported/battle/battle_target_markers.h"
#include "ported/entity/entity_descriptor_table.h"
#include "ported/entity/entity_pool.h"
#include "ported/render/original_frame_feedback.h"
#include "ported/resource/elf_data_reader.h"
#include "ported/resource/character_stats.h"
#include "ported/resource/item_database.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace orphen::ported::battle
{

  // --------------------------------------------------------------- the loadout

  // DAT_003437a0: seven characters by three assignable slots, one item id each.
  // Slot 0 is Triangle, 1 Circle, 2 Cross -- the order DAT_0031d168 is indexed
  // in, not a guess.
  //
  // The row is chosen by FUN_002298d0's *class* index, not by pool slot:
  // class 1 -> 0, 3 -> 1, 4 -> 2, 5 -> 3, 6 -> 4, 7 -> 5, 0x16 -> 6, else 7.
  // Orphen is class 1, so he is row 0.
  inline constexpr std::size_t kLoadoutRows = 7;
  inline constexpr std::size_t kLoadoutSlots = 3;

  // FUN_002294b8 copies 21 bytes from here into DAT_003437a0 on a new game.
  // Read out of the executable rather than transcribed:
  //
  //   row 0: 05 07 01   row 3: 18 1c 14   row 5: 2d 31 35
  //   row 1: 00 00 00   row 4: 25 2a 21   row 6: 00 00 00
  //   row 2: 05 07 01
  //
  // Row 0 is Hand of Pyro / Bite of Lightning / Sword of the Fallen Devil.
  // battle_logo_loaded.p2s, a save state taken inside a real battle, holds
  // exactly that at 0x003437A0.
  inline constexpr std::uint32_t kDAT_00318b50_defaultLoadout = 0x00318B50;

  // ------------------------------------------------------------ the spell table

  // DAT_00324fc8, stride 0x12, terminated by a zero item id: item id -> the
  // effect entity type FUN_00242df0 spawns, plus up to six more type ids the
  // per-spell state handlers reach for. DAT_00325230 is a parallel u32 per row.
  //
  //   item 0x01 Sword of the Fallen Devil -> type 0x0139
  //   item 0x05 Hand of Pyro              -> type 0x013D, extras 0x15B 0x173
  //   item 0x07 Bite of Lightning         -> type 0x0174, extras 0x15C x2,
  //                                          0x13E, 0x28, 0x27, 0x26
  inline constexpr std::uint32_t kDAT_00324fc8_spellTable = 0x00324FC8;
  inline constexpr std::uint32_t kDAT_00325230_spellFamily = 0x00325230;
  inline constexpr std::uint32_t kSpellTableStride = 0x12;

  // The companions' AI scripts, battle-VM bytecode resident in the executable.
  // FUN_00243F80 installs one at control +0x30 for every member but the lead.
  //   0x0031D1A8  everyone but class 3: wait, roll a loadout slot (order
  //               sub-op 0x40), wait, release a held charge (sub-op 0x20),
  //               wait for the action to finish, loop -- 0x30 bytes
  //   0x0031D1F0  class 3: orders 0x8A and 0x8B in turn between waits
  inline constexpr std::uint32_t kPTR_DAT_0031d1a8_allyScript = 0x0031D1A8;
  inline constexpr std::uint32_t kPTR_DAT_0031d1f0_class3AllyScript = 0x0031D1F0;

  struct SpellTableRow
  {
    std::uint16_t itemId = 0;
    std::uint16_t effectType = 0;
    std::array<std::uint16_t, 7> extraTypes{};
    std::uint32_t family = 0;
  };

  // --------------------------------------------------------------- the module

  class BattleParty
  {
  public:
    // What the setup path needs from the rest of the runtime. Passed per call
    // rather than stored, the way ActorEnvironment is.
    struct Environment
    {
      orphen::ported::entity::EntityPool *pool = nullptr;
      const orphen::ported::entity::EntityDescriptorTable *descriptors = nullptr;
      // The loaded encounter. FUN_002432D8:292 copies the companions' AI
      // settings out of its placement sub-blob.
      const BattleEncounter *encounter = nullptr;
      const orphen::ported::resource::ItemDatabase *items = nullptr;
      // SceneScriptState::DAT_00343692_partySlots -- the roster's +0x0A
      // halfword, which is the only roster field the battle setup reads. 0 or
      // 0x100 mean "this character is not in the party".
      const std::uint16_t *DAT_00343692_partySlots = nullptr;
      // The rest of the same records. FUN_002432d8:190-194 takes the member's
      // hit points from +0x02 and its attack power from +0x07, both signed
      // bytes -- the battle path does not go through FUN_00251dc0 for anyone
      // but the lead.
      const orphen::ported::resource::StatRecord *DAT_00343688_partyRecords = nullptr;
      std::size_t partySlotCount = 0;
      // uGpffffadf8 and uGpffffadf4 -- SCR.BIN 0xBF and 0xBD -- plus the glyph
      // widths and the scene's MCB section. FUN_0023C340's target readout needs
      // all four; see battle_target_display.h.
      const orphen::ported::resource::CharacterStats *stats = nullptr;
      const orphen::ported::resource::CharacterStats *objectStats = nullptr;
      const orphen::ported::text::DialogueFont *font = nullptr;
      int DAT_00355208_objectGroup = 0;
      // The camera FUN_0023C340 drives -- both the ambient spline shots and the
      // target framing. Null in a harness with no camera, which skips both.
      orphen::ported::camera::OriginalFieldCamera *camera = nullptr;
      // DAT_00343878.. and DAT_00355661, the screen smear. FUN_00243d18 zeroes
      // the scales and the target alpha a level-5 summon left set.
      orphen::ported::render::FrameFeedback *DAT_00343878_frameFeedback = nullptr;
      // DAT_003551F8, the section-14 entry being played. FUN_0023E790 aims
      // its close-up from a fixed point in entries 0x11 and 0x29.
      std::int32_t DAT_003551f8_sceneEntry = -1;
      // FUN_00216868, through the runtime's seeded LCG. The ambient camera
      // picks its spline, its starting position along it, how long it holds it
      // and which way it runs with four draws, so a --frames run needs the
      // seeded one to stay reproducible.
      std::function<std::uint32_t()> FUN_00216868_random;
      // FUN_0025d618: decode a `{count, x/y/z triples}` list out of the scene
      // script blob at that offset. The script interpreter owns the expression
      // evaluator this needs, so the battle module borrows it rather than
      // carrying a second copy.
      std::function<bool(std::uint32_t, std::vector<orphen::ported::psm2::Vec3> &)>
          FUN_0025d618_decode_waypoints;
    };

    // Reads DAT_00318b50 and DAT_00324fc8 out of SLUS_200.11. Safe to call
    // again; a second call re-seeds nothing already equipped.
    void loadStaticTables(const orphen::ported::resource::ElfDataReader &elf);

    // FUN_0023f288, called from FUN_0022a418 on every scene load: wipe the
    // battle module. DAT_00354ebe is *not* one of the globals it clears, and
    // nothing in src/ writes it -- battle_logo_loaded.p2s reads 1 there, which
    // is the only value consistent with FUN_002432d8 writing the player's
    // button masks at (DAT_00354ebe - 1) * 0x28 in the same pass that fills
    // party record 0. So it is seeded to 1 here.
    void FUN_0023f288_reset();

    // FUN_0022a418:268-279, at scene load, on a section-14 scene only: rows 1,
    // 2 and 6 take row 0's items.
    void FUN_0022a418_propagate_loadout(bool DAT_003555d3_groupEScene);

    // FUN_002294B8, called from FUN_002294D0 on a new game: the 0x15-byte
    // default loadout back over DAT_003437A0. The same function's clear of the
    // item counts is the runtime's -- the table lives in SceneScriptState.
    void FUN_002294d0_new_game_reset();
    // FUN_002239c8:35-67, every frame: an empty slot on rows 0, 3, 4 or 5 gets
    // that row's one fill item (the Sword, for Orphen), whichever slot it is.
    void FUN_002239c8_fill_empty_loadout_slots(std::int32_t iGpffffb284);

    // The 0xBD methods, by their handler addresses.
    std::uint32_t FUN_002432d8_build_battle_party(const Environment &environment,
                                                  std::int32_t param1,
                                                  std::int32_t param2);
    std::uint32_t FUN_00243f80_start_battle(const Environment &environment);
    std::uint32_t FUN_00242de0_end_battle();
    std::uint32_t FUN_00243d18_teardown(const Environment &environment);

    // FUN_0023fd30's pre-battle half: spend the countdown, and on the frame it
    // reaches zero give every bound actor record its 0x192 target cursor.
    //
    // The master half of the VM at PTR_LAB_0031d118 runs -- see
    // BattleEncounter::FUN_0023fd30_step_master_script -- but the per-actor
    // scripts opcode 18 installs are not stepped yet. Neither is needed for
    // the cursors: the enemies are already bound, because FUN_0025eb48 spawns
    // them and each one's state 0 registers itself through FUN_0023f8b8.
    void FUN_0023fd30_pre_battle(const Environment &environment,
                                 BattleEncounter &encounter,
                                 std::uint32_t frameTicks);

    // FUN_002d8948(entity): one cursor for an enemy that joins after the
    // countdown above has handed them out -- FUN_002d86b0 onto its slot, then
    // the cursor's slot into +0x0D of the record FUN_0023eba0 finds for its
    // +0x95. Type 0x93's state 0 calls it while battle bit 0 is up.
    void FUN_002d8948_attach_cursor(const Environment &environment,
                                    BattleEncounter &encounter,
                                    std::size_t slot);

    // FUN_0023c340, through opcode 0xBD method 0x68 (FUN_00242cf0) while script
    // variable 25 holds 500. The target display: the freeze it puts on every
    // entity but the cursors while it is up, and the two camera movers that
    // frame the target for those 120 frames -- see battle_camera.h.
    //
    // The rest of FUN_0023C340 -- the encounter's own camera splines, the
    // per-action framing at DAT_00355C90/C94/C98, the reaction shots -- is not
    // ported. That matters here in one way: those are what leave the camera in
    // manual mode 0x23 during a real battle, which is the state FUN_00217D40
    // and FUN_00217D10 need to do anything at all. The port arms it once when
    // the display opens, and releases it when the display closes so the field
    // camera has the shot back.
    void FUN_0023c340_target_display(const Environment &environment,
                                     const BattleEncounter &encounter,
                                     std::uint32_t frameTicks);

    // FUN_00244BF0, opcode 0xBD method 0x76: put the battle into a scripted
    // beat and take it out again. Mode 1 raises bit 4 of DAT_00354FC2, which
    // stops FUN_0023C340 driving the battle camera and hides the 0x192 target
    // cursors (FUN_002D73E8 wants `state & 5 == 1`); the caller zeroes the
    // screen smear, which the original does here too. Mode 2 drops the bit,
    // sends the player's member back to idle (pending action 6) unless its
    // entity is already in a battle state (0x65 and up), and clears that
    // member's charge timer through FUN_00249108. Anything else does nothing.
    // Returns true for mode 1, so the caller knows to clear the smear.
    bool FUN_00244bf0_scripted_beat(std::int32_t mode, const orphen::ported::entity::EntityPool *pool);

    // FUN_0023DA10, FUN_00242CF0's camera for script variable 25 = 600: the
    // close-up on the enemy that fell last, which a master script asks for
    // once every enemy is down. The first call picks the subject -- the bound
    // record with the smallest non-zero +0x0C, FUN_0023FC08's count of frames
    // spent dead -- and arms 0x1E00 ticks, four seconds; every call after that
    // spends the frame's ticks and orbits the subject with FUN_0023E790 mode 7.
    // Returns false once the four seconds are up, or when there is nobody to
    // look at, or while the battle is suspended or carries bit 4 or 0x10 --
    // and false is what tells FUN_00242CF0 to put the variable back to 0.
    //
    // It also zeroes uGpffffb6f1 and DAT_0034387C/E each live call; that is
    // the pad vibration, which the port does not drive.
    bool FUN_0023da10_victory_camera(const Environment &environment,
                                     const BattleEncounter &encounter,
                                     std::uint32_t frameTicks);
    // :48-140. Arm a spline pair: pick one, install it on the camera, choose a
    // starting position, a dwell and a direction. Only reached with
    // DAT_00354FB2 at 0xFFFF.
    void FUN_0023c340_select_spline(const Environment &environment,
                                    const BattleEncounter &encounter);
    // LAB_0023D04C. Sample the armed spline, spend the dwell, and turn round at
    // either end.
    void FUN_0023c340_step_spline(const Environment &environment, std::uint32_t frameTicks);
    void FUN_0023c340_frame_target(const Environment &environment, std::uint32_t frameTicks);
    // FUN_0023C340:159-175: the two type fixups, then FUN_002334E8.
    void FUN_0023c340_build_target_display(const Environment &environment);
    TargetDisplayEnvironment targetDisplayEnvironment(const Environment &environment) const;

    // --battle-report.
    std::uint16_t DAT_00354fb2_spline() const { return DAT_00354fb2_; }
    std::int32_t DAT_00355c88_splinePosition() const { return DAT_00355c88_; }
    std::int32_t DAT_00355c8c_splineDuration() const { return DAT_00355c8c_; }
    std::int32_t DAT_00355ca8_splineDwell() const { return DAT_00355ca8_; }
    // `DAT_003437b8_itemCounts` is SceneScriptState's inventory; an equipped
    // item leaves it and the one it replaces goes back.
    std::uint32_t FUN_00244cc0_equip_spell(std::uint32_t packed, std::int64_t spellId,
                                           std::uint8_t *DAT_003437b8_itemCounts);

    // FUN_002458a8 / FUN_00245978: stamp one entity into its party record and
    // its control block. Both are called from FUN_002432d8 and nowhere else in
    // this slice; the entity pointer they store becomes a pool slot here.
    void FUN_002458a8_fill_party_record(std::int32_t member,
                                        const orphen::ported::entity::OriginalEntity &entity,
                                        std::int32_t poolSlot);
    void FUN_00245978_fill_control_block(std::int32_t member,
                                         const orphen::ported::entity::OriginalEntity &entity,
                                         std::int32_t poolSlot);

    // FUN_00242df0: allocate the four effect entities each member carries --
    // the aura (type 0x118), the first kind-0 spell, the first non-kind-0
    // spell, and the guard (type 0x1C7).
    void FUN_00242df0_spawn_spell_entities(const Environment &environment);

    // ---------------------------------------------------- small shared helpers
    //
    // The handful of one- and two-line functions FUN_002462c8 and FUN_00249610
    // call. They live here rather than beside their callers because every one
    // of them addresses a table this class owns.

    // FUN_002494e0 / FUN_00249218: how long the member has been in its current
    // action, as party record +0x3C divided by `divisor`. Returns 0 while the
    // entity's state carries the 0x4000 restart bit, which is what stops a
    // just-entered action from reading the previous one's elapsed time.
    std::int32_t FUN_002494e0_elapsed(const orphen::ported::entity::EntityPool *pool,
                                      std::uint32_t member,
                                      std::int16_t divisor) const;
    // FUN_00249108: reset that timer. Called on the frame a charge begins.
    void FUN_00249108_clear_turn_flags(std::uint32_t member);
    // FUN_002493b8: the member's current target index, with the original's
    // sign fixup for values below -3.
    std::int32_t FUN_002493b8_target(std::uint32_t member) const;
    // FUN_00249388: write it back, but only when the caller passes 0x4000.
    void FUN_00249388_set_target(std::uint32_t member, std::uint32_t gate, std::int16_t target);

    // The +0xA0 animation id of one of the per-member effect entities, which is
    // how FUN_002462c8 asks whether the shield has finished playing out.
    std::int32_t effectAnimation(const orphen::ported::entity::EntityPool *pool,
                                 std::uint32_t tableBase,
                                 std::uint32_t member) const;

    // DAT_0031da65 + partySlot: which of the three assignable buttons last
    // fired. Indexed by the *1-based* slot, not by member -- that asymmetry is
    // the original's.
    std::uint8_t selectedSlot(std::int16_t partySlot) const;
    void setSelectedSlot(std::int16_t partySlot, std::uint8_t slot);

    // DAT_00354f80 and DAT_00354e96, the two target-cycle timers. FUN_002462c8
    // steps the first at its very top and clears both on any face-button press.
    void stepTargetTimers(std::uint16_t frameTicks);
    void clearTargetTimers();
    // DAT_00354F80: the half-wrap lockout, 120 frames. DAT_00354E96: how much
    // longer the target display stays up, also 120 frames, re-armed on every
    // step. While it is non-zero FUN_0023c340 freezes the field.
    std::uint16_t DAT_00354f80_cycleLockout() const { return DAT_00354f80_; }
    void setDAT_00354f80_cycleLockout(std::uint16_t ticks) { DAT_00354f80_ = ticks; }
    std::uint16_t DAT_00354e96_displayTimer() const { return DAT_00354e96_; }
    void setDAT_00354e96_displayTimer(std::uint16_t ticks) { DAT_00354e96_ = ticks; }
    // DAT_00354E90: the entity the display is showing, as a pool slot. The
    // original keeps a pointer and tests it against null, so -1 is "none".
    std::int32_t DAT_00354e90_displayedTarget() const { return DAT_00354e90_; }
    void setDAT_00354e90_displayedTarget(std::int32_t slot) { DAT_00354e90_ = slot; }

    const TargetDisplayRecord &DAT_005715b8_targetDisplay() const
    {
      return DAT_005715b8_targetDisplay_;
    }

    // FUN_00233818's output for the frame, rebuilt on every call to
    // FUN_0023C340 and empty on any frame the readout is down.
    const std::vector<orphen::ported::text::DialogueSprite> &targetDisplaySprites() const
    {
      return targetDisplaySprites_;
    }
    const std::vector<orphen::ported::render::HudQuad> &targetDisplayQuads() const
    {
      return targetDisplayQuads_;
    }
    // DAT_00354E94: set every frame the cycle block runs, to whether the
    // display is *down*. FUN_0023c340 reads it to decide whether the camera
    // still has to swing onto the target.
    std::uint16_t DAT_00354e94_displayIdle() const { return DAT_00354e94_; }
    void setDAT_00354e94_displayIdle(std::uint16_t value) { DAT_00354e94_ = value; }
    // DAT_00354EC0 / DAT_00354EC4: the *other* targeting mode's marker table.
    // FUN_00247f18(0x3253C0, 20) installs it, and every caller of that is in
    // the 0x26Cxxx block -- the scripted set pieces. A normal battle leaves it
    // null, which is the branch FUN_002462c8 takes to cycle the actor table.
    std::uint32_t DAT_00354ec0_markerTable() const
    {
      return markers_.registered() ? kDAT_003253c0_markerTable : 0u;
    }
    // The table itself. FUN_0027DC38 walks it directly -- the crab's own
    // bookkeeping is what keeps the swarm's rows up to date -- so it is handed
    // out rather than wrapped.
    TargetMarkerTable &markers() { return markers_; }
    const TargetMarkerTable &markers() const { return markers_; }
    // Binds FUN_002D86B0 and FUN_00265EC0 into the table. The runtime calls it
    // once with the same Environment every other entry point takes; the pool
    // and descriptor pointers it captures outlive the battle.
    void bindTargetMarkers(const Environment &environment,
                           std::function<void(std::int32_t slot)> FUN_00265ec0_destroy);
    // Counts the frames the target-cycle block and the turn-toward-target block
    // were reachable. Both are enemy-side work this slice defers, so the report
    // says how often a run would have needed them rather than leaving them as
    // silent gaps.
    void recordTargetCycleReached() { ++targetCycleFrames_; }
    void recordTargetFacingReached() { ++targetFacingFrames_; }
    std::uint32_t targetCycleFrames() const { return targetCycleFrames_; }
    std::uint32_t targetFacingFrames() const { return targetFacingFrames_; }

    // FUN_0023f620: the battle statistics counters at DAT_0031dbf8. Nothing in
    // this slice reads them back -- they feed the post-battle results screen
    // (FUN_00245098, "Depending on your battle performance,") -- so they are
    // counted rather than modelled.
    void FUN_0023f620_count(std::int16_t which, std::int8_t member);

    std::uint32_t DAT_00354ecc() const { return DAT_00354ecc_; }

    // DAT_0031DAD0, the one shared hit effect (type 0x1E3) FUN_002432d8
    // spawns for the whole battle. FUN_002f1380 is the setter that moves it;
    // it lives in the runtime because the word it raises, DAT_00355588, does.
    std::int32_t DAT_0031dad0_sharedHitEffect() const { return DAT_0031dad0_; }
    void setDAT_00354ecc(std::uint32_t value) { DAT_00354ecc_ = value; }

    // FUN_002239c8:117. Both halves have to be true for FUN_00249610 to run in
    // place of FUN_00251ed8.
    bool battleActive(bool DAT_003555d3) const
    {
      return DAT_003555d3 && sGpffffb052_ != 0;
    }
    // FUN_0023fd30's own gate, which is bit 0 rather than the whole word.
    bool battleRunning() const { return (sGpffffb052_ & 1) != 0; }

    BattleTables &tables() { return tables_; }
    const BattleTables &tables() const { return tables_; }

    std::int16_t DAT_00354ebc_memberCount() const { return DAT_00354ebc_; }
    std::int16_t DAT_00354ebe_playerSlot() const { return DAT_00354ebe_; }
    std::uint16_t sGpffffb052() const { return sGpffffb052_; }
    // **DAT_00354FC2 and uGpffffb052 are the same halfword.** gp is 0x00359F70
    // and the offset spells -0x4FAE, so `uGpffffb052` resolves to 0x00354FC2;
    // the decompilation uses both names for it, sometimes in adjacent
    // functions (FUN_0023fd30 tests `uGpffffb052 & 8`, FUN_0023c340 tests
    // `DAT_00354fc2 & 8`). Keeping them apart made FUN_00243f80's
    // `if ((uGpffffb052 & 2) == 0) FUN_002432d8(...)` guard never see the bit
    // FUN_002432d8 had raised, so starting a battle rebuilt the whole party a
    // second time and leaked a second shared hit effect -- which then ate the
    // FUN_002f1380 request every frame and left the real one hidden.
    std::uint32_t DAT_00354fc2() const { return sGpffffb052_; }
    // The battle VM's opcode 5 sub-op 6 writes it directly.
    std::uint16_t &DAT_00354fc2_mutable() { return sGpffffb052_; }

    std::span<const std::uint8_t> DAT_003437a0_loadout() const { return DAT_003437a0_; }
    // FUN_0022F620's one write to the loadout: the Equip screen's swap.
    void FUN_0022f620_set_loadout(std::size_t at, std::uint8_t item)
    {
      if (at < DAT_003437a0_.size())
      {
        DAT_003437a0_[at] = item;
      }
    }
    const std::vector<SpellTableRow> &spellTable() const { return spellTable_; }
    // Linear scan of DAT_00324fc8 for an item id, as FUN_002432d8:115-122 does.
    const SpellTableRow *spellRowForItem(std::uint16_t itemId) const;

    // Pool slots stored where the original stored a pointer. The tables are
    // memset to zero and the original read that back as a null pointer, so a
    // stored slot is biased by one: 0 stays "none" for free and slot 0 (the
    // lead player) is not mistaken for it.
    std::int32_t entitySlotAt(std::uint32_t address) const;
    void setEntitySlotAt(std::uint32_t address, std::int32_t slot);

    // **A debug cheat, not a ported behaviour.** --spell-power-scale multiplies
    // the power byte FUN_002432d8:145 writes into the player's element block,
    // so a test run can get through a boss without playing the whole fight. 1.0
    // is the shipped value and the only one a fidelity run may use; the scale
    // touches member 0 only, and the item record itself is left alone.
    void setDebugSpellPowerScale(float scale) { debugSpellPowerScale_ = scale; }
    float debugSpellPowerScale() const { return debugSpellPowerScale_; }

  private:
    // FUN_002432d8:67-150. Member 0, the player: its loadout row comes from
    // party record 0's class and its masks are written at DAT_00354ebe - 1.
    void buildPlayerSlots(const Environment &environment);
    // The same body for a roster member, FUN_002432d8:199-285.
    void buildMemberSlots(const Environment &environment, std::int32_t member, std::int32_t classIndex);
    // Shared by both: read the item record and bind one slot.
    void bindSlot(const Environment &environment,
                  std::int32_t member,
                  std::int32_t maskMember,
                  std::int32_t slot,
                  std::uint8_t itemId);

    BattleTables tables_;

    // uGpffffb052 == sGpffffb052 == DAT_00354fc2 == 0x00354FC2 (gp 0x00359F70
    // minus 0x4FAE). A bitfield, not a boolean: bit
    // 0 is "battle running" (FUN_00243f80 / FUN_00242de0), bit 1 is "the party
    // has been built" (FUN_002432d8:46 raises it, FUN_00243f80:11 tests it to
    // decide whether to build first), bit 2 is the pause
    // gate FUN_00244bf0 toggles and bit 3 the surrender path FUN_0023fd30
    // takes. battle_logo_loaded.p2s reads 0x12F.
    std::uint16_t sGpffffb052_ = 0;

    // sGpffffaf4c, which is 0x00359F70 - 0x50B4 = DAT_00354ebc: the number of
    // members built, and the fill cursor while FUN_002432d8 is running.
    std::int16_t DAT_00354ebc_ = 0;
    // sGpffffaf4e = DAT_00354ebe: which member the player drives, 1-based.
    std::int16_t DAT_00354ebe_ = 1;
    float debugSpellPowerScale_ = 1.0f;
    // cGpffffaf4a / DAT_00354eba and iGpffffaf44 / DAT_00354eb4 -- the actor
    // table -- moved to BattleEncounter, because they are loaded out of the
    // scene script rather than out of the executable and have to be reloaded
    // per scene along with it.

    // DAT_00354f80 / DAT_00354e96: the target-cycle repeat timer and the
    // pentagon's on-screen timer. Both stepped by FUN_00248e58.
    std::uint16_t DAT_00354f80_ = 0;
    std::uint16_t DAT_00354e96_ = 0;
    std::uint16_t DAT_00354e94_ = 0;
    std::int32_t DAT_00354e90_ = -1;
    // The 0xE8 block at 0x005715B8 and the two lists FUN_00233818 fills from it.
    TargetDisplayRecord DAT_005715b8_targetDisplay_;
    std::vector<orphen::ported::text::DialogueSprite> targetDisplaySprites_;
    std::vector<orphen::ported::render::HudQuad> targetDisplayQuads_;
    // DAT_00571B80, the camera workspace.
    TargetCameraWork DAT_00571b80_cameraWork_{};
    // FUN_0023DA10's three: psGpffffaf18 (DAT_00354E88) the subject, as a pool
    // slot, sGpffffaf2e its type, and uGpffffaf30 the ticks left. Only
    // FUN_0023C2E0 and FUN_0023C340's not-in-a-battle branch clear the subject,
    // so once the four seconds are spent the shot stays spent.
    std::int32_t DAT_00354e88_closeUpSubject_ = -1;
    std::int16_t sGpffffaf2e_closeUpType_ = 0;
    std::uint16_t uGpffffaf30_closeUpTicks_ = 0;
    // The ambient camera. DAT_00354FB2 at 0xFFFF means "nothing armed", which
    // is both the initial state and how every other camera mode hands control
    // back: leave a non-zero mode byte in the workspace and the next frame
    // re-arms from scratch, on a fresh spline.
    std::uint16_t DAT_00354fb2_ = 0xFFFF;
    std::uint16_t DAT_00354e9a_ = 0;      // the last spline picked
    std::int32_t DAT_00355c88_ = 0;       // position along it, in ticks
    std::int32_t DAT_00355c8c_ = 0;       // its duration
    std::int16_t DAT_00355c80_ = 1;       // which way along it, +1 or -1
    std::int32_t DAT_00355ca8_ = 0;       // ticks left before picking another
    std::vector<orphen::ported::psm2::Vec3> splineEyePoints_{};
    std::vector<orphen::ported::psm2::Vec3> splineLookAtPoints_{};
    TargetMarkerTable markers_{};
    std::uint32_t targetCycleFrames_ = 0;
    std::uint32_t targetFacingFrames_ = 0;
    std::array<std::uint32_t, 12> DAT_0031dbf8_counters_{};
    std::uint32_t DAT_00354ecc_ = 0;
    std::int32_t DAT_0031dad0_ = -1; // FUN_002d6c68(0x1E3), the shared hit effect

    std::array<std::uint8_t, kLoadoutRows * kLoadoutSlots> DAT_003437a0_{};
    std::array<std::uint8_t, kLoadoutRows * kLoadoutSlots> defaultLoadout_{};
    std::vector<SpellTableRow> spellTable_;
  };

} // namespace orphen::ported::battle
