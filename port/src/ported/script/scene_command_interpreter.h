#pragma once

#include "ported/camera/original_camera_path.h"
#include "ported/entity/entity_descriptor_table.h"
#include "ported/entity/entity_pool.h"
#include "ported/entity/original_entity_sound.h"
#include "ported/original_frame_timing.h"
#include "ported/psm2/psm2_runtime.h"
#include "ported/render/original_fade_track.h"
#include "ported/render/original_light_table.h"
#include "ported/render/original_frame_feedback.h"
#include "ported/render/original_letterbox.h"
#include "ported/render/original_screen_fade.h"
#include "ported/render/original_screen_layers.h"
#include "ported/entity/original_element_object.h"
#include "ported/resource/character_stats.h"
#include "ported/script/script_trace.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace orphen::ported::script
{

  // Native counterpart of the SCR bytecode VM:
  //   src/FUN_0025bc68.c  the statement interpreter, three dispatch tables
  //   src/FUN_0025c258.c  the expression evaluator
  //   src/FUN_0025bf70.c  the literal decoder
  //   src/FUN_0025c220.c  relative jump
  //
  // See analyzed/script_expression_evaluator.c. The three stream globals are one
  // contiguous group off GP -- pbGpffffbd60 and DAT_00355cd0 are the same
  // address (0x00355CD0), so there is a single stream pointer here, not two.
  //
  // Only the opcodes s01_e024 reaches are implemented. Everything else is
  // recorded by the trace and returns zero rather than guessing, which is what
  // makes a decode desync loud instead of silent.

  // fGpffff8c40 / DAT_00352bdc / DAT_00352ca0, all 100000.0 in the retail
  // executable. Combined with the 0x0F literal's built-in *100, a script value
  // of 1000 is one world unit. This is a script-to-world scale and is unrelated
  // to the 4096 fixed point used elsewhere in the engine.
  constexpr float kScriptCoordinateScale = 100000.0f;
  // fGpffff8d40 (0x00352CB0), opcode 0xB5's bone-sample scale. The same
  // 100000.0 as every coordinate literal, kept separate because it is a
  // different gp word and could have been anything.
  constexpr float kFGpffff8d40_boneSampleScale = 100000.0f;

  // Script-visible state that outlives one entry point. These are globals in the
  // original, so they persist across the init and start runs the way they do on
  // the PS2.
  struct SceneScriptState
  {
    // DAT_00355060: 128 words, cleared by FUN_0025b390 at scene load.
    static constexpr std::size_t kWorkWordCount = 128;
    std::uint32_t DAT_00355060_work[kWorkWordCount]{};

    // cGpffffb6f0, opcode 0xDA. FUN_00200E38 reads it every frame to decide
    // what GS register block 0x3D -- the 0x3E "shine" pass's texture -- holds:
    // page 9 when zero, the displayed framebuffer otherwise. FUN_0022A418:281
    // sets it to 1 on every scene load, before the script runs.
    std::uint8_t cGpffffb6f0_shineSource = 1;

    // DAT_00354CC4 (uGpffffad54), opcode 0x113's target: the gate on the
    // DAT_00355B6C emitter pool, which is not ported. Kept so the value a scene
    // writes is visible rather than silently dropped.
    std::uint32_t DAT_00354cc4_emitterGate = 0;

    // DAT_0031e770: which of those 128 work words the SCEN WORK DISP submenu
    // has switched on, as four 32-bit words. FUN_0026a508 XORs a bit per menu
    // entry; nothing in the game itself writes it, so it stays zero and
    // FUN_0025b778's second loop prints nothing until the menu turns a slot on.
    static constexpr std::size_t kSceneWorkDisplayWords = 4;
    std::uint32_t DAT_0031e770_sceneWorkDisplayMask[kSceneWorkDisplayWords]{};

    // DAT_00342b70: the game-wide flag array. Opcodes 0x36..0x39 address it by a
    // bit index that must be a multiple of 8 and below 0x47F8, then use
    // index >> 3 as a byte index -- so despite the naming it is a byte array,
    // not a bitfield, at least on this path.
    static constexpr std::size_t kFlagBucketCount = 0x47F8 / 8 + 1;
    std::uint8_t DAT_00342b70_flags[kFlagBucketCount]{};

    // DAT_00571d00 / DAT_0035504c: the 16-entry table opcode 0x4E pushes into
    // and opcode 0x51 batch-spawns from. FUN_0025b6d0 clears the counter.
    struct LookupEntry
    {
      std::uint32_t value1 = 0;
      std::uint32_t value3 = 0;
      std::uint32_t value2 = 0;
    };
    static constexpr std::size_t kLookupCapacity = 0x10;
    LookupEntry DAT_00571d00_lookup[kLookupCapacity]{};
    std::size_t DAT_0035504c_lookupCount = 0;

    // uGpffffb6fc / uGpffffb700 and the vector at 0x3439C8. Kept so the values
    // are inspectable; the port has no lighting model to feed them to yet.
    std::uint32_t uGpffffb6fc_globalRgb = 0;
    std::uint32_t uGpffffb700_vectorRgb = 0;
    float DAT_003439c8_vector[3]{};
    // DAT_00343A08..10, opcode 0x99's three values: the sun's offset from the
    // lead. FUN_002025E0 adds them to DAT_0058BED0 (slot 0's +0x20) and
    // projects the sum for the lens flare. FUN_0022A418:345 sets the third to
    // -1000.0 on every scene load, which is FUN_002000C0:217's "no sun"; a
    // fresh state is a scene load. See ported/render/original_lens_flare.h.
    float DAT_00343a08_sunOffset[3]{0.0f, 0.0f, -1000.0f};

    // DAT_00572078: the sixteen colour-ramp tracks opcodes 0x9A/0x9B/0x9C drive.
    // A global in the original, but nothing outside the script reads it and a
    // scene load has to start clean, so it lives with the rest of the script's
    // state.
    orphen::ported::render::FadeTrackTable DAT_00572078_fadeTracks;

    // 0x00571E70: the one curve opcode 0x144 builds and 0x145 samples. Volcan
    // and Dortin run off along it in s08_e011.
    orphen::ported::camera::Curve3 DAT_00571e70_scriptCurve;

    // DAT_00343888: the sixteen dynamic light slots, opcodes 0xBF..0xC7.
    orphen::ported::render::LightTable DAT_00343888_lights;

    // Per-object register banks, read and written by opcodes 0x76..0x7C through
    // FUN_0025c548 / FUN_0025c8f8. 0x101 banks of 0x41 words: one per pool slot
    // plus the "current object" bank at index 0x100. Held in a vector because
    // the whole thing is 66 KB and this struct is owned by value.
    static constexpr std::size_t kObjectRegisterBanks = 0x101;
    static constexpr std::size_t kObjectRegistersPerBank = 0x41;
    std::vector<std::uint32_t> objectRegisters =
        std::vector<std::uint32_t>(kObjectRegisterBanks * kObjectRegistersPerBank, 0u);

    std::uint32_t &objectRegister(std::size_t bank, std::size_t index)
    {
      static std::uint32_t discard = 0;
      if (bank >= kObjectRegisterBanks || index >= kObjectRegistersPerBank)
      {
        discard = 0;
        return discard;
      }
      return objectRegisters[bank * kObjectRegistersPerBank + index];
    }

    // DAT_00355656, written by extended opcode 0x149 and zeroed by
    // FUN_0022a418 at scene load. Nothing in the retail executable reads it
    // back, so it is scene state with no consumer -- stored rather than skipped
    // because it costs nothing and a later slice may find the reader.
    std::uint8_t DAT_00355656_sceneByte = 0;

    // DAT_003556FC (fGpffffb78c), written by opcode 0xE2 as `expr / 100000`.
    // It is the **water line the burning-ship effects stand on**: FUN_002ED3E0
    // and FUN_002ED9A0 put every fire and smoke puff they spawn at this z, and
    // its +0x4C/+0x50 as well. s01_e013's animatic sets it once before the
    // monster shots. See ported/entity/original_ship_fire.h.
    float DAT_003556fc_effectGroundZ = 0.0f;

    // iGpffffb0b8 / uGpffffb0bc, written by opcode 0xD8 and cleared by
    // FUN_00251CD0 at scene load. An attack record in the script blob and the
    // value FUN_00255E40 -- the terrain-hazard respawn -- swaps into the
    // player's +0x12C while it charges that record through FUN_00216128. With
    // none set the respawn writes 1 into +0xBE instead -- one point of pending
    // damage, not a hit point restored. The
    // original stores an absolute pointer and tests it for zero; the port
    // stores the blob offset and a flag, since offset 0 is a real offset.
    bool iGpffffb0b8_hazardRecordSet = false;
    std::uint32_t iGpffffb0b8_hazardRecordOffset = 0;
    std::uint16_t uGpffffb0bc_hazardRecordValue = 0;

    // uGpffffb084 (DAT_00354FF4), a byte opcode 0xD5 writes and FUN_00251CD0
    // resets to 1 at scene load. Its one reader is FUN_002D58E8, type 0x6B's
    // behaviour, which adds `!= 0` into the animation it picks. s03_e001's
    // forest-fire cutscene clears it on the way in and sets it on the way out;
    // no type 0x6B is live there, so nothing shows it yet.
    std::uint8_t uGpffffb084_hudVariant = 1;

    // DAT_003437b8: the inventory -- how many of each item id the party holds.
    // Opcode 0xBC adds one, capped at 99, and reports whether there was room.
    // Spells are items: ids 1..0xE are the fourteen spell rows, and granting
    // one here is all "learning" a spell is (s14_e031's reward arms, and
    // s01_e024's init, which stocks all 43 test items). An *equipped* item is
    // not counted: FUN_00244CC0 and the Equip screen move one in and out as they
    // swap, and a new game starts every count at zero with 5/7/1 equipped.
    // This is the only copy -- BattleParty borrows it for FUN_00244CC0.
    static constexpr std::size_t kItemCountTableSize = 256;
    std::uint8_t DAT_003437b8_itemCounts[kItemCountTableSize]{};

    // uGpffffb704 / uGpffffb708 (0xB9, 0xBA) and fGpffffb70c / fGpffffb710
    // (0xBB). Global colours and the fade radius pair; recorded, not yet used.
    std::uint32_t uGpffffb704_color1 = 0;
    std::uint32_t uGpffffb708_color2 = 0;
    // DAT_0032538c / fGpffffb6b8 / fGpffffb6bc, set by 0xB8.
    float DAT_0032538c_cameraDistance = 0.0f;
    float fGpffffb70c_fadeNear = 0.0f;
    float fGpffffb710_fadeFar = 0.0f;


    // DAT_00355cf4: the object-script slot table, 65 dwords cleared by
    // FUN_0025b390. The original stores absolute pointers; the port stores blob
    // offsets, with 0 meaning empty -- the header occupies offsets 0..0x2B, so
    // no entry point can legitimately be at 0.
    //
    // Partitioned as: 0x00..0x3D run by FUN_0025b778, 0x3E..0x3F run later in
    // the frame by FUN_0025b918, and 0x40 the lead-bound slot opcode 0xA8
    // installs. See analyzed/scene_script_frame_entry.c.
    static constexpr std::size_t kObjectScriptSlots = 65;
    static constexpr std::size_t kGeneralSlotCount = 0x3E;
    static constexpr std::size_t kFirstLateSlot = 0x3E;
    static constexpr std::size_t kLeadSlot = 0x40;
    std::uint32_t DAT_00355cf4_objectScriptSlots[kObjectScriptSlots]{};

    // DAT_00355cf8 / iGpffffbd88: the slot currently executing, or -1 outside
    // the slot loop. Opcode 0x9E reads it to retire the slot it is running in.
    // Not reset by a scene load, so a new scene starts with what the last
    // frame's FUN_0025B918 left: 0x3F.
    std::int32_t DAT_00355cf8_currentSlot = 0x3F;

    // FUN_00261de0, shared by opcode 0xA0 and the event scheduler: the first
    // free general slot, or -1 when all 62 are taken.
    std::int32_t findFreeObjectScriptSlot() const
    {
      for (std::size_t slot = 0; slot < kGeneralSlotCount; ++slot)
      {
        if (DAT_00355cf4_objectScriptSlots[slot] == 0)
        {
          return static_cast<std::int32_t>(slot);
        }
      }
      return -1;
    }

    // ---- FUN_0025ce30, the timed event scheduler -------------------------
    //
    // This is how a cutscene keeps time. The VM has no yield, so a scene cannot
    // write "walk here, wait two seconds, then speak" as a linear routine.
    // Instead opcode 0xA1 arms a channel with a *stream* of 8-byte records and
    // this scheduler pays them out, one per elapsed delay, either straight into
    // the dialogue driver or into a free object-script slot.
    //
    // Three parallel arrays in the original (DAT_00571e40 / e44 / e48, 12-byte
    // stride); one struct here because they are indexed together everywhere.
    struct EventChannel
    {
      // The original holds an absolute pointer. The port holds a blob offset
      // with 0 meaning idle, the same convention the object-script slot table
      // uses -- the header occupies offsets 0..0x2B, so no record can sit at 0.
      std::uint32_t cursor = 0;
      std::uint32_t timer = 0;    // accumulates frameTicks; compared as timer >> 5
      std::uint32_t consumed = 0; // records paid out, returned by opcode 0xA3
    };
    static constexpr std::size_t kEventChannelCount = 4;
    EventChannel DAT_00571e40_eventChannels[kEventChannelCount]{};

    // Each record is [u16 delayUnits][u16 gate][u32 targetOffset].
    static constexpr std::size_t kEventRecordSize = 8;

    // uGpffffbd70 / uGpffffbd74, which are DAT_00355ce0 / DAT_00355ce4 -- the
    // same addresses under two Ghidra names. FUN_0025b288 walks header word 5's
    // pointer table and stores its first and last non-zero entries. A scheduler
    // target inside that half-open window is a *dialogue record* and is started
    // directly; anything else is script and gets queued into a slot.
    std::uint32_t DAT_00355ce0_dialogueWindowFirst = 0;
    std::uint32_t DAT_00355ce4_dialogueWindowLast = 0;

    // DAT_00343692: the seven party slots, 0x28 bytes apart in the original.
    // Each holds the pool index of the entity bound to that slot; 0x100 means
    // "released this scene" and is distinct from 0, which means never filled.
    // Opcode 0xAC binds, 0xAD/0xAE release, 0xAF selects.
    //
    // The parallel event flags 0x501 + slot are the persistent half: 0xAC
    // refuses to bind a slot whose flag is already set, and caps the party at
    // three.
    static constexpr std::size_t kPartySlotCount = 7;
    std::uint16_t DAT_00343692_partySlots[kPartySlotCount]{};

    // The rest of the same 0x28-byte records at DAT_00343688, which
    // FUN_002294d0 fills once per new game from group 1 of the SCR.BIN stat
    // blob, keyed by DAT_0031c1f0 = {1, 3, 4, 5, 6, 7, 0x16} -- the party
    // character type ids, in slot order. Kept beside the slot halfword rather
    // than folded into one struct because every existing reader addresses
    // DAT_00343692 by itself.
    //
    // Opcode 0xAC hands a record to FUN_0023a518, which is where a follower
    // gets its collision radius and height. Empty records leave a follower with
    // a zero-radius body, so `partyRecordsLoaded` gates the call.
    static constexpr std::int16_t DAT_0031c1f0_partyCharacterIds[kPartySlotCount] = {1, 3, 4, 5, 6, 7, 0x16};
    orphen::ported::resource::StatRecord DAT_00343688_partyRecords[kPartySlotCount]{};
    bool partyRecordsLoaded = false;

    // FUN_002294d0's record loop, without the flag wipe around it: that half is
    // a new-game reset and the port's scenes start mid-game.
    //
    //   FUN_0025bae8(1, FUN_00229888(i), record); record[0x0A] = 0x100;
    //   record[0x02] = (short)(char)record[0x06];
    //
    // The 0x100 goes to DAT_00343692, which the port keeps in its own array and
    // which opcode 0xAC's own paths already write, so it is not repeated here.
    void FUN_002294d0_load_party_records(const orphen::ported::resource::CharacterStats &stats)
    {
      if (!stats.loaded())
      {
        return;
      }
      bool anyLoaded = false;
      for (std::size_t slot = 0; slot < kPartySlotCount; ++slot)
      {
        const auto record = stats.FUN_0025bae8_record(1, DAT_0031c1f0_partyCharacterIds[slot]);
        if (!record.has_value())
        {
          continue;
        }
        DAT_00343688_partyRecords[slot] = *record;
        DAT_00343688_partyRecords[slot].halfword02 =
            static_cast<std::int16_t>(static_cast<std::int8_t>(record->byte06));
        anyLoaded = true;
      }
      partyRecordsLoaded = anyLoaded;
    }

    // FUN_00251dc0: stamp one party record onto the lead player's four combat
    // halfwords. FUN_0022a418:206 calls it at scene init with DAT_0058beb0
    // outright, so it is always slot 0 that gets them.
    //
    //   +0x128 max hit points   record +0x02 (which FUN_002294d0 has already
    //                           copied from +0x06, so the party starts full)
    //   +0x12A hit points       record +0x06
    //   +0x12C attack power     record +0x07
    //   +0x12E defence          record +0x08
    //
    // Orphen's record gives 50/50/1/0, which is exactly what eeMemory.bin holds
    // at slot 0. Attack power is the number FUN_00216140 scales by the attack's
    // element resistance and its +30% sword bonus, so without this every hit
    // fell through to the "at least one point" floor by accident.
    void FUN_00251dc0_load_player_stats(orphen::ported::entity::OriginalEntity &player) const
    {
      if (!partyRecordsLoaded)
      {
        return;
      }
      // FUN_0022a418:190-197 reads the party leader out of DAT_0058beb0 and
      // *forces it to 1 when it is zero*; :206 then calls FUN_00251dc0 with
      // that same slot. The port clears the pool between those two lines
      // (resetLeadPlayerForLoadedMap), so by the time this runs the lead's type
      // is back at zero, FUN_002298d0 answers 7, and the guard below threw the
      // stats away -- every scene the port has ever loaded gave the lead 0 HP,
      // 0 attack and 0 defence.
      //
      // Nothing noticed until the battle module: FUN_00249610:84 stops the
      // whole character update when +0x12A minus +0xBE drops below 1, so a lead
      // with no hit points reads as a dead one and never dispatches a state.
      constexpr std::int16_t kDAT_0058beb0_defaultLeader = 1;
      const std::int16_t leaderType =
          player.effectiveTypeId() != 0 ? player.effectiveTypeId() : kDAT_0058beb0_defaultLeader;
      const int characterClass =
          orphen::ported::entity::FUN_002298d0_character_class(leaderType);
      if (characterClass >= static_cast<int>(kPartySlotCount))
      {
        return;
      }
      const auto &record = DAT_00343688_partyRecords[static_cast<std::size_t>(characterClass)];
      player.maxHitPoints128 = static_cast<std::uint16_t>(record.halfword02);
      player.staggerTimer12a =
          static_cast<std::uint16_t>(static_cast<std::int8_t>(record.byte06));
      player.attackPower12c =
          static_cast<std::uint16_t>(static_cast<std::int8_t>(record.byte07));
      player.defence12e = static_cast<std::uint16_t>(static_cast<std::int8_t>(record.byte08));
    }

    // DAT_00571de0: parameter ramps, three floats each -- current, target,
    // step. Opcode 0x90 arms one and 0x91 advances it, **returning 1 only once
    // it has arrived**, which is how a cutscene waits for a fade or a move to
    // finish. The dispatch table files call these audio; nothing about them is.
    struct ParameterRamp
    {
      float current = 0.0f;
      float target = 0.0f;
      float step = 0.0f;
    };
    static constexpr std::size_t kParameterRampCount = 64;
    ParameterRamp DAT_00571de0_ramps[kParameterRampCount]{};

    // DAT_00355044 (puGpffffb0d4): the entity the last selecting opcode picked,
    // which every 0x100 selector and bare object-register access means.
    //
    // **One global for the whole VM.** Nothing clears it between script bodies
    // or between ticks: only an opcode that selects, an entity-bound entry
    // (FUN_0025b978 / FUN_0025b9a8 / FUN_0025bf20) or the lead-bound slot
    // writes it, so a body may rely on what an earlier one left. s09_e014 does:
    // its body 0x45A6 waits for the end of "the current entity's" animation and
    // selects nobody on those frames. What it gets is the lead, because slot
    // 0's body 0x3548 reads object register 9 of entity 0 every tick. With the
    // selection dropped between bodies the cutscene waited there forever.
    //
    // kEntitySlotCount stands for a pointer outside the pool.
    std::size_t DAT_00355044_currentEntity = orphen::ported::entity::kEntitySlotCount;

    // puGpffffb0d8: the entity the choreography opcodes 0xE9..0xF5 act on.
    // Separate from the general selection (puGpffffb0d4) that 0x76..0x7C use,
    // so a cutscene can hold one actor "in focus" across a whole sequence of
    // moves while other opcodes address other entities.
    std::size_t puGpffffb0d8_focusEntity = orphen::ported::entity::kEntitySlotCount;

    // iGpffffbd78: the scripted camera path's elapsed time, in frame ticks.
    // Opcodes 0x41 and 0x43 zero it when they build a path and 0x42/0x44
    // accumulate into it. One global, not one per path -- a scene can only have
    // one camera move in flight.
    std::uint32_t uGpffffbd78_pathElapsed = 0;

    // uGpffffb0f4: the scheduler's second gate. FUN_00237b38 clears bits 0x6000
    // while a dialogue stream is running and sets them when it ends, so a
    // record gated on those bits waits for the text to finish.
    std::uint32_t uGpffffb0f4_gateMask = 0;

    // The fullscreen fade used to be modelled a second time right here, as a
    // pair of banks with their own arm/step methods. It stepped correctly and
    // was never drawn: PortRuntime owns the `ScreenFade` the renderer reads, and
    // that one only ever saw the chest cutscene. Two copies of DAT_00571DC0
    // meant every fade a *script* asked for was invisible. There is now one
    // object, reached through ScriptEnvironment::DAT_00571dc0_screenFade.

    // FUN_002663d8: clear one bit of the flag bank. (This carried FUN_002663a0's
    // name, which is the *setter* below -- 0x2663a0 ORs the bit in and 0x2663d8
    // masks it out. Corrected because the FUN_ prefix is the traceable identity
    // and party release, which clears flag 0x501 + slot, goes through here.)
    void FUN_002663d8_clearEventFlag(std::uint32_t flagId)
    {
      const std::size_t bucket = static_cast<std::size_t>(static_cast<std::int32_t>(flagId) >> 3);
      if (bucket > 0x8FF || bucket >= kFlagBucketCount)
      {
        return;
      }
      DAT_00342b70_flags[bucket] &= static_cast<std::uint8_t>(~(1u << (flagId & 7u)));
    }

    // FUN_002663a0: set one bit of the flag bank. Opening a chest is exactly
    // this -- FUN_002d1ea8 only observes the bit.
    void FUN_002663a0_setEventFlag(std::uint32_t flagId)
    {
      const std::size_t bucket = static_cast<std::size_t>(static_cast<std::int32_t>(flagId) >> 3);
      if (bucket > 0x8FF || bucket >= kFlagBucketCount)
      {
        return;
      }
      DAT_00342b70_flags[bucket] |= static_cast<std::uint8_t>(1u << (flagId & 7u));
    }

    // FUN_00266418: flip one bit and report its new value.
    bool FUN_00266418_toggleEventFlag(std::uint32_t flagId)
    {
      const std::size_t bucket = static_cast<std::size_t>(static_cast<std::int32_t>(flagId) >> 3);
      if (bucket > 0x8FF || bucket >= kFlagBucketCount)
      {
        return false;
      }
      const std::uint8_t mask = static_cast<std::uint8_t>(1u << (flagId & 7u));
      DAT_00342b70_flags[bucket] ^= mask;
      return (DAT_00342b70_flags[bucket] & mask) != 0;
    }

    // FUN_00266368: one bit of the flag bank, which the actor tick also reads.
    bool FUN_00266368_eventFlag(std::uint32_t flagId) const
    {
      const std::size_t bucket = static_cast<std::size_t>(static_cast<std::int32_t>(flagId) >> 3);
      if (bucket > 0x8FF || bucket >= kFlagBucketCount)
      {
        return false;
      }
      return (DAT_00342b70_flags[bucket] & (1u << (flagId & 7u))) != 0;
    }
  };

  // One burst of the DAT_00355A9C dust pool, as opcodes 0x10A, 0x10B and 0x10C
  // spell it. All three read their operands in the same interleaved order --
  // the life spread is the *fifth* expression, ahead of the two jitters -- and
  // only the position, the size, the jitters and the radius are scaled by
  // 100000; the counts, the life spread and the colour are raw.
  struct ScriptDustBurst
  {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float size = 0.0f;
    float jitterX = 0.0f;
    float jitterY = 0.0f;
    float radius = 0.0f;
    std::int16_t lifeSpread = 0;
    int outerCount = 0;
    int innerCount = 0;
    std::uint32_t colour = 0;
    std::uint8_t shape = 0;
  };

  // One burst of the DAT_00355B58 spray pool, as opcode 0x10D spells it.
  // FUN_002629C0 reads nine expressions and hands them over **out of order**:
  // the first is the count and the second the rise, then the three coordinates,
  // then the speed range, the life unit, the mode and the colour. Only the rise
  // and the three coordinates are scaled by 100000 (fGpffff8d0c); everything
  // else goes in raw, the colour as the bit pattern the expression produced.
  struct ScriptSprayBurst
  {
    float rise = 0.0f;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    int count = 0;
    int speedRange = 0;
    std::int16_t lifeUnit = 0;
    std::int8_t mode = 0;
    std::uint32_t colour = 0;
  };

  // The smoke cloud, as opcodes 0x110 and 0x111 spell it. FUN_00262CF0 reads
  // three expressions into a three-word stack block and then hands them over
  // *out of order*: the third goes in f12 divided by 100000, the first in a1
  // and the second in a2. Both opcodes share the function; `reseed` is the only
  // difference, and it is what separates 0x110's FUN_00212DB0 from 0x111's
  // FUN_00212D60.
  struct ScriptSmokeCloud
  {
    int count = 0;
    std::uint32_t colour = 0; // 0xAARRGGBB -- the top byte is the alpha ceiling
    float scale = 0.0f;
    bool reseed = false;
  };

  // One burst of the DAT_00355B60 fountain pool, as opcode 0x10F spells it.
  // FUN_00262B90 reads fourteen expressions; nine of them are scaled by 100000
  // (fGpffff8d14) and reach FUN_0021ED50 in f12..f19 plus one stack slot, and
  // the other five -- the count, the life unit, the two flag bytes and the
  // colour -- go in general registers, raw.
  struct ScriptFountainBurst
  {
    int count = 0;
    float rise = 0.0f;
    float fall = 0.0f;
    float drift = 0.0f;
    float speedRange = 0.0f;
    float zJitterRange = 0.0f;
    float size = 0.0f;
    std::int16_t lifeUnit = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    std::uint8_t loop = 0;
    std::int8_t cameraRelative = 0;
    std::uint32_t colour = 0;
  };

  // The plume emitter opcode 0x10E arms, as FUN_00262A98 spells it. Ten
  // expressions in stream order, five of them divided by 100000; FUN_0021F6E8
  // takes them in a different order again, which is why the two shapes are kept
  // apart. `cycles` of 99 means "restart for ever" -- see original_plume_pool.h.
  struct ScriptPlumeEmitter
  {
    std::int16_t burstCount = 0;
    float riseSpeed = 0.0f;
    float size = 0.0f;
    // Before the times 32 FUN_0021F6E8 applies. Zero is read as one.
    std::int16_t lifeUnits = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    std::uint8_t cycles = 0;
    // 0 plain, 1 adds the flame, 2 is the one-shot.
    std::int8_t mode = 0;
    // A packed RGB, or zero for the sheet's own palette.
    std::uint32_t colour = 0;
  };

  // The haze field opcode 0x109 arms, as FUN_002625B8 spells it. Six
  // expressions, read count-first and then in an order that is not the order
  // FUN_0021BD30 takes them: three of them are scaled by 100000 (DAT_00352C6C)
  // and the magnitude and the entity index go through raw.
  struct ScriptHazeField
  {
    int count = 0;
    float size = 0.0f;
    float speed = 0.0f;
    // Its sign is meaningful: negative puts the field in display list 0x1005.
    std::int32_t magnitude = 0;
    float angle = 0.0f;
    // Negative, or 0x100 and above, means the field is camera-locked instead.
    int entityIndex = -1;
  };

  // The rain, as opcode 0x102 spells it. FUN_00262250 reads eight expressions
  // in stream order -- count, length, fall, magnitude, height, rotateX,
  // rotateZ, entity -- and hands FUN_0021AC00 a different order, so the two are
  // kept apart here. The four scaled by 100000 are length, fall and the two
  // angles; magnitude, height and the count arrive raw.
  struct ScriptRainField
  {
    int count = 0;
    float length = 0.0f;
    float fall = 0.0f;
    // The spawn cylinder's radius, and with no entity also how far in front of
    // the camera the whole volume sits.
    int magnitude = 0;
    // How high a drop spawns, and how far below zero it falls before respawning.
    int height = 0;
    float rotateX = 0.0f;
    float rotateZ = 0.0f;
    // Negative, or 0x100 and above, means the volume is camera-locked instead.
    int entityIndex = -1;
  };

  // The DAT_00355AE0 pool, as opcode 0x104 spells it. FUN_002624D8 reads seven
  // expressions -- count, fall, magnitude, height, rotateX, rotateZ, entity --
  // and FUN_0021B4B8 takes them as (fall, rotateX, rotateZ, count, magnitude,
  // height, entity). fall and the two angles are over DAT_00352C68 (100000).
  struct ScriptSnowField
  {
    int count = 0;
    float fall = 0.0f;
    int magnitude = 0;
    int height = 0;
    float rotateX = 0.0f;
    float rotateZ = 0.0f;
    // Negative, or 0x100 and above, means the fall is camera-locked.
    int entityIndex = -1;
  };

  // One burst of the DAT_00355B80 pool, as opcode 0x114 spells it. Eleven
  // expressions: the count first, then nine scaled by 100000 (fGpffff8d20),
  // then the colour raw. The ninth scaled one is the sprite size, and it is the
  // float that spills past f19 onto FUN_00220F70's stack.
  struct ScriptGatherBurst
  {
    std::int16_t count = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float speed = 0.0f;
    float radiusRange = 0.0f;
    float yaw = 0.0f;
    float pitch = 0.0f;
    float spread = 0.0f;
    float size = 0.0f;
    std::uint32_t colour = 0;
  };

  // Everything a handler is allowed to touch. Terrain and lead movement arrive
  // as callbacks so this stays free of harness and runtime dependencies, the
  // same way the player controller takes its terrain sampler.
  struct ScriptEnvironment
  {
    // Opcode 0xBD's entity methods 0x70 / 0x72, the waypoint path-follow pair
    // (FUN_002443f8 / FUN_002445c8). The interpreter decodes the path out of the
    // blob itself -- the points are VM expressions and only it can evaluate them
    // -- and hands the finished world-space list over. Start returns 1 or -1;
    // progress returns non-zero while the actor is still walking.
    std::function<int(std::size_t entitySlot,
                      std::span<const orphen::ported::psm2::Vec3> waypoints,
                      std::uint32_t duration)>
        FUN_002443f8_start_path;
    std::function<int(std::size_t entitySlot)> FUN_002445c8_path_progress;

    // Opcode 0xBD's *battle* methods, the low numbers of the same table. This
    // is how a scene enters battle mode -- see ported/battle/battle_party.h for
    // why docs/battle_mode_activation.md says otherwise and is wrong.
    //
    //   1    FUN_00242de0  stop the battle
    //   2    FUN_00243f80  start it, building the party first if method 3 has
    //                      not already run
    //   3    FUN_002432d8  build the party from the roster
    //   0x78 FUN_00244cc0  equip `spellId` into loadout slot `packed & 0xF` of
    //                      row `(packed >> 8) & 0xF`
    //
    // s14_e012 calls all four. The battle module lives outside ported/script/,
    // so like every other cross-module effect it arrives as a callback.
    std::function<std::uint32_t(std::int32_t method, std::size_t entitySlot, std::int32_t arg3,
                                std::int32_t arg4)>
        FUN_00242a18_battle_method;

    orphen::ported::entity::EntityPool *entityPool = nullptr;
    const orphen::ported::entity::EntityDescriptorTable *descriptors = nullptr;
    SceneScriptState *state = nullptr;

    // uGpffffadf8. FUN_0025eb48 stamps a stat record on every placement it
    // spawns from a group other than 3 -- collision radius, body height and hit
    // points -- which is the only thing that gives an enemy a body.
    const orphen::ported::resource::CharacterStats *uGpffffadf8_stats = nullptr;

    // uGpffffadf4 -- SCR.BIN 0xBD, the *object* table. FUN_0025E7C0 reaches it
    // through FUN_0025BA98 for every placement it spawns, and FUN_002F0608
    // reads the row's kind byte off it.
    const orphen::ported::resource::CharacterStats *uGpffffadf4_objectStats = nullptr;
    // iGpffffb298 (DAT_00355208), which picks the group for a type below 0x373.
    int DAT_00355208_mapPropBank = -1;
    // DAT_0058B970, the per-type damage rows FUN_002F0608 fills. Null in a
    // harness with no element objects.
    orphen::ported::entity::ElementDamageTable *DAT_0058b970_elementDamage = nullptr;

    // FUN_0023f8b8, reached from the enemy's own state 0. See
    // ported/battle/battle_encounter.h: this is what binds a spawned enemy into
    // the battle actor table, and therefore what makes it targetable.
    std::function<void(std::size_t entitySlot)> FUN_0023f8b8_bind_battle_actor;

    // DAT_00571DC0/DAT_00571DD0, the one fullscreen fade. Opcodes 0x85/0x87 arm
    // it and 0x86/0x88 step it, and the chest cutscene's player states drive the
    // same object -- in the original they are literally the same two banks of
    // BSS, so the port has to share one too or a script fade and a cutscene fade
    // fight over a screen only one of them is drawn on.
    orphen::ported::render::ScreenFade *DAT_00571dc0_screenFade = nullptr;

    // DAT_00355661 / DAT_00354B88 / DAT_00343878.., the screen smear. Opcodes
    // 0xC8 and 0xC9 write it and FUN_002000c0 draws it; the renderer reads the
    // same object rather than keeping a copy, for the reason the fade above
    // has to.
    orphen::ported::render::FrameFeedback *DAT_00343878_frameFeedback = nullptr;

    // DAT_00356100, the eight full-screen texture layers. Opcodes 0x138 and
    // 0x139 fill and empty them; FUN_002000c0 draws them every frame.
    orphen::ported::render::ScreenLayers *DAT_00356100_screenLayers = nullptr;

    // DAT_00355054 / DAT_00355CFC, the cinematic bars. Opcode 0x6D arms them
    // and FUN_0025b778 steps them at the end of every tick, so like the fade
    // this is one object the renderer also reads rather than a second copy.
    orphen::ported::render::Letterbox *DAT_00355054_letterbox = nullptr;

    // The loaded map. Opcode 0x51 spawns from its object placement table, which
    // is where scene objects actually stand.
    const orphen::ported::psm2::Psm2RuntimeState *map = nullptr;

    // FUN_00227070 / FUN_00227798: ground height under a world (x, y), or
    // nullopt off-mesh.
    //
    // `feetHeight` and `headHeight` are the vertical band the query answers
    // within, and they are not optional -- a ship deck stacks floors, so
    // "the ground at (x, y)" has no answer without them. FUN_00227070 stages
    // the entity's +0x28 and +0x28 + +0x58 into the scan workspace at +0x0B
    // and +0x0C; FUN_00227798 puts its z argument into both. FUN_00227840 then
    // refuses to settle on anything above the head.
    std::function<std::optional<float>(float x, float y, float feetHeight, float headHeight)>
        terrainHeight;

    // FUN_00227070 proper, for the callers that really invoke it -- opcode 0x55
    // is one. Unlike `terrainHeight` above (which is FUN_00227798's body-less
    // point query) this samples four corners of the entity's collision radius
    // and keeps the highest, unless entity +0x04 bit 1 says otherwise.
    //
    // It writes more than the height: +0x0A (the packed primitive), +0x6C (the
    // winning sample's terrain word) and +0x70 (the AND over all four) are
    // left on the entity as well, which is how a script placement tells the
    // floor triggers what the body is standing on.
    struct GroundSample
    {
      float height = 128.0f;
      std::int16_t packedPrimitive = -1;
      std::uint32_t terrainFlagsWinning = 0;
      std::uint32_t terrainFlagsAll = 0;
    };
    std::function<std::optional<GroundSample>(float x,
                                       float y,
                                       float feetHeight,
                                       float bodyHeight,
                                       float radius,
                                       std::uint16_t entityFlags04,
                                       std::uint32_t rejectTerrainMask)>
        FUN_00227070_sample_ground;

    // FUN_002589c0:14-17. Leaving the party drops the two bone overrides the
    // follower's look-at was holding -- role 2 (the bust) and role 1 (the
    // head). They live in DAT_004a7e00, which the script layer has no view of,
    // so the release arrives as a callback the same way everything else does.
    std::function<void(std::size_t slot)> FUN_0020d9c8_release_look_bones;

    // FUN_0022dcf0: arm the camera shake. `magnitude` has already been divided
    // by DAT_00352c34 and `durationTicks` is the raw halfword. The state lives
    // in the render layer's CameraShake, which FUN_0020bec8 spends.
    std::function<void(float magnitude, std::int16_t durationTicks)> FUN_0022dcf0_shake_camera;

    // FUN_00262780 -> FUN_002198A0 (opcode 0x10B), FUN_00262690 -> FUN_00219FC8
    // (0x10A) and FUN_00262898 -> FUN_00219D60 (0x10C): the three ways a scene
    // script puts dust in the air. They are the same pool the crab's impacts
    // use, so they arrive as callbacks like every other pool the script layer
    // cannot see. 0x10B is what s14_e001 fires as the crab comes through the
    // wall.
    std::function<void(const ScriptDustBurst &)> FUN_002198a0_spawn_dust_ring;
    std::function<void(const ScriptDustBurst &)> FUN_00219fc8_spawn_dust_scatter;
    std::function<void(const ScriptDustBurst &)> FUN_00219d60_spawn_dust_ring_coloured;

    // FUN_002629C0 -> FUN_0021E088, opcode 0x10D: the spray pool at
    // DAT_00355B58, which is a different pool from the dust above and shares
    // nothing with it. s14_e031 -- the new-spell scene -- fires one of these
    // every frame.
    std::function<void(const ScriptSprayBurst &)> FUN_0021e088_spawn_spray;

    // FUN_00212DB0 / FUN_00212D60, opcodes 0x110 and 0x111: arm the smoke
    // cloud. s01_e014's sinking-ship argument is the one scene in the port that
    // reaches it.
    std::function<void(const ScriptSmokeCloud &)> FUN_00212db0_arm_smoke;

    // FUN_00262B90 -> FUN_0021ED50, opcode 0x10F: the fountain pool at
    // DAT_00355B60, which sits one word along from the spray pool's globals and
    // is otherwise unrelated to it.
    std::function<void(const ScriptFountainBurst &)> FUN_0021ed50_spawn_fountain;

    // FUN_00262DD8 -> FUN_00220F70 (opcode 0x114) and FUN_00262F10 ->
    // FUN_002218F0 (0x115): the converging streaks at DAT_00355B80. 0x114
    // takes a whole group of them and 0x115 is the only thing that ever gives
    // one back -- nothing in that pool expires on its own.
    std::function<void(const ScriptGatherBurst &)> FUN_00220f70_spawn_gather;
    std::function<void(std::int8_t group)> FUN_002218f0_release_gather;

    // FUN_00262D88, opcode 0x112: a bare store into uGpffffad50, which is
    // DAT_00354CC0 -- the **fountain pool's gate**, the word FUN_0021F1A8
    // checks before it walks anything. A scene turns its fountain off by
    // writing zero here rather than by releasing the particles, so they stay
    // allocated and come straight back when it writes one again.
    std::function<void(std::uint32_t value)> FUN_00262d88_set_fountain_gate;

    // FUN_002625B8 -> FUN_0021BD30, opcode 0x109: the haze field at
    // DAT_00355B50. Unlike every other pool here this one has no spawn call --
    // the opcode sets a target count and the pool grows or shrinks toward it,
    // and the records that are already live keep their positions.
    std::function<void(const ScriptHazeField &)> FUN_0021bd30_arm_haze;
    std::function<void(const ScriptPlumeEmitter &)> FUN_0021f6e8_open_plume;

    // FUN_00262250 -> FUN_0021AC00, opcode 0x102: the rain. 0x106 and 0x108
    // share the opcode's operand shape but go to FUN_0021D448 and FUN_0021C748,
    // two pools this port does not have, so only 0x102 reaches a pool.
    std::function<void(const ScriptRainField &)> FUN_0021ac00_arm_rain;

    // FUN_002624D8 -> FUN_0021B4B8, opcode 0x104: the snow pool.
    std::function<void(const ScriptSnowField &)> FUN_0021b4b8_arm_snow;

    // FUN_002620A8, opcode 0x100: one inline byte clearing one of the six pool
    // gates at uGpffffad38..ad4c. **The byte is 1-based** -- the handler does
    // `index = byte - 1` and takes 1..6 -- so byte 1 is uGpffffad38, the rain's,
    // byte 2 is DAT_00354CAC, the snow's, and byte 5 is uGpffffad48, the haze
    // field's; the other three belong to pools this port does not have, and
    // byte 0 selects nothing at all.
    std::function<void(std::uint8_t selector)> FUN_002620a8_clear_pool_gate;

    // FUN_0025FA40 -> FUN_00257C78, opcode 0x67: turn the selected entity's
    // head and bust toward a world point without moving its body. The follower
    // already drives the same function; this is the script's way in, and it
    // chooses its own bone-override duration rather than the follower's ten.
    std::function<void(std::size_t entitySlot, float targetX, float targetZ,
                       int overrideFrames)>
        FUN_00257c78_look_at;

    // FUN_00260F78 -> FUN_0022B2C0, opcode 0x8C: the **map** change, as against
    // 0x8E's group-E scene change. It names a section and an entry outright,
    // carries the spawn point the next scene puts the lead on, and its flags go
    // into DAT_003551EC with bit 0 forced on. s14_e001's case 3020 is one of
    // these -- `0x8C(1, 14, ...)`, the exit to s01_e014.
    std::function<void(std::int32_t section, std::int32_t entry, std::uint32_t flags,
                       const orphen::ported::psm2::Vec3 &spawn)>
        FUN_0022b2c0_request_map_change;

    // FUN_0022B298, opcode 0x8A: the map change that names a floor marking
    // instead of coordinates. The load stands the lead on the middle of the
    // destination's floor whose terrain word has a bit of `arriveMask`.
    std::function<void(std::int32_t section, std::int32_t entry, std::uint32_t flags,
                       std::uint32_t departMask, std::uint32_t arriveMask)>
        FUN_0022b298_request_map_change_to_floor;

    // iGpffffb27c, which is DAT_003551EC: a scene change is already pending.
    // 0x8A, 0x8B and 0x8C all do nothing while it is.
    std::function<bool()> iGpffffb27c_changePending;

    // FUN_002582d0, behind opcode 0xAB: flood the follower navigation graph
    // out from the floor under (x, y, z). `reset` is the FUN_00257fc0 wipe the
    // opcode's mode 0 runs first. It moves nothing.
    std::function<void(bool reset, float x, float y, float z)>
        FUN_002582d0_rebuild_follower_graph;

    // FUN_002610a8, opcode 0x8E: leave for another scene. Publishing the request
    // is all the opcode does -- DAT_003551ec, DAT_003551f8 and the departure
    // position all live outside the script, and FUN_002239c8 spends them at the
    // top of the next frame.
    std::function<void(std::int32_t destination)> FUN_002610a8_request_scene_change;
    // FUN_00261068, opcode 0x8D: the way back out of a battle scene.
    // DAT_003551EC = 0x40001 -- no 0x20000, so the load takes the field
    // section and entry still standing from before the battle -- and the
    // departure position 0x8E saved (DAT_0031E668) is copied into the spawn
    // point DAT_00325340, which request bit 1 then stands the lead on.
    std::function<void()> FUN_00261068_return_from_battle;

    // FUN_00265378, opcode 0x13A: `DAT_003555d2 = expr`, the movie request. One
    // expression and nothing else -- the byte is spent by FUN_0022A418, which
    // runs FUN_002F1808 on it after the fade is down and before the next scene
    // loads. s14_e002's hand-off writes 0x11 here, so the two end-of-chapter
    // FMVs play in front of the chapter-2 map.
    std::function<void(std::int32_t movieId)> FUN_00265378_request_movie;

    // FUN_0025daf8, opcode 0x3C: `DAT_00355208 = expr`, the map-prop bank. The
    // banks live on the runtime's model store and descriptor table, so the write
    // has to reach both.
    std::function<void(std::int32_t bank)> FUN_0025daf8_set_map_prop_bank;

    // DAT_003555d3, set from bit 0x20000 of the scene-change request: this scene
    // came out of the group-0xE list. FUN_0025b6d0 branches on it before it runs
    // anything, so the script layer needs to see it.
    bool DAT_003555d3_groupEScene = false;

    // DAT_003551F4 / DAT_003551F0 (gp `iGpffffb284` / `uGpffffb280`): the
    // section and entry of the scene that is loaded, which opcode 0x3B reads
    // back as BCD.
    int iGpffffb284_mapSection = -1;
    int uGpffffb280_mapEntry = -1;
    // DAT_00354D80 / DAT_00354D84 (gp `uGpffffae10` / `uGpffffae14`): the pair
    // FUN_0022B2C0 saves the *departing* scene into when a map change is
    // requested. It is not overwritten by the load, so while this scene runs it
    // still names where the player came from -- opcode 0x3A's whole subject.
    int uGpffffae10_backupSection = -1;
    int uGpffffae14_backupEntry = -1;

    // FUN_00217e18: drop an installed script camera, restoring the saved pose
    // when the argument is non-zero. Opcode 0x45's whole effect.
    std::function<void(bool restore)> FUN_00217e18_release_camera;

    // FUN_00217d70: pin the camera to one explicit eye and look-at, with no
    // curve behind it. Opcode 0x46's whole effect. The install-once guard
    // (cGpffffad2f) lives inside the camera, so a second call while a script
    // camera is up is dropped there rather than here.
    std::function<void(const orphen::ported::psm2::Vec3 &eye,
                       const orphen::ported::psm2::Vec3 &lookAt)>
        FUN_00217d70_set_manual_camera;

    // FUN_00217d40 / FUN_00217d10, opcodes 0x47 and 0x48: move an already
    // installed script camera's eye or its look-at, one triplet each. Both are
    // no-ops unless cGpffffb6e1 is already 0x23, so a scene has to have run
    // 0x46 (or a camera path) first; s14_e001's per-frame entry drives its
    // whole crab preamble with these two.
    // FUN_00267288, PTR_FUN_0031e730[1] behind opcode 0xBE: one `sb` of the
    // argument into cGpffffb6e1, the camera submode. s05_e018's per-frame
    // entry selects the overhead camera with 0xBE(1, 0x1E) and drops it with
    // 0xBE(1, 0).
    std::function<void(std::uint8_t subMode)> FUN_00267288_set_camera_submode;

    // FUN_002678D8 and FUN_00267928, PTR_FUN_0031e730[9] and [10] behind opcode
    // 0xBE. Entry 9 keeps the lead's facing and the bearing from the camera to
    // the lead; FUN_0022A418 also calls it first thing on every scene load, so
    // what a start entry finds there is the departed scene's. Entry 10 turns
    // both by its argument in degrees and puts the lead and the camera on them.
    std::function<void()> FUN_002678d8_keep_view_angles;
    std::function<void(std::int32_t degrees)> FUN_00267928_restore_view_angles;

    // FUN_002186E0, opcode 0x143: the rigid camera at a distance, yaw and
    // pitch the script names (submode 0x1B). A distance of zero or less puts
    // the follow camera back instead.
    std::function<void(float distance, float yaw, float pitch)> FUN_002186e0_set_rigid_camera;

    // uGpffffb68a (DAT_003555FA), the mapped buttons newly pressed this frame.
    // Opcode 0xD4 answers its Cross bit.
    std::uint16_t uGpffffb68a_pressedActions = 0;

    // fGpffffad28 / uGpffffad24 (DAT_00354c98 / DAT_00354c94): the follow
    // camera's distance and pitch setting, which opcode 0x4A builds its
    // behind-the-lead cut from.
    std::function<float()> fGpffffad28_followDistance;
    std::function<float()> uGpffffad24_followPitch;

    // The chase camera (original_chase_camera.h). 0x4A stages it with a goal, a
    // height, a stop distance and a top speed, and 0x4B flies it one frame and
    // says whether it has arrived.
    std::function<void(const orphen::ported::psm2::Vec3 &goal, float height, float stopDistance,
                       float maxStep)>
        FUN_0025e250_stage_chase_camera;
    std::function<bool()> FUN_0025e420_step_chase_camera;

    std::function<void(const orphen::ported::psm2::Vec3 &eye)> FUN_00217d40_set_eye;
    // Opcodes 0x54/0x55 aimed at pool slot 1. Its +0x20 is DAT_0058C0A8, the
    // camera's eye, and its +0x4C is DAT_0058C0D4, the ground under it, so the
    // placement moves the camera whatever the submode is.
    std::function<void(const orphen::ported::psm2::Vec3 &eye, float groundHeight)>
        DAT_0058c0a8_place_camera_entity;
    std::function<void(const orphen::ported::psm2::Vec3 &lookAt)> FUN_00217d10_set_look_at;

    // FUN_00218158: sample the installed camera path at elapsed/duration and
    // publish the eye, look-at, roll and zoom. Opcode 0x44 steps it.
    std::function<void(int elapsedFrames, int durationFrames)> FUN_00218158_step_camera_path;

    // FUN_00217f38: the same sample without the roll/zoom publish. Opcode 0x42
    // steps this one; FUN_0025dd60 picks between the two on its own opcode.
    std::function<void(int elapsedFrames, int durationFrames)> FUN_00217f38_step_camera_path;

    // FUN_00261fd8, opcode 0xA7: retag the map's 0x78 primitive records. The
    // map has to be mutable, which ScriptEnvironment::map is not, so this goes
    // through a callback the same way the collision-group move does.
    std::function<void(std::uint32_t mask, std::uint32_t topNibble)> FUN_00261fd8_retag_primitives;

    // DAT_00355700, the global fade cap the map draw reads. Opcode 0xCA.
    std::uint8_t *DAT_00355700_globalFadeCap = nullptr;

    // FUN_00217fe8: install a scripted camera path. `zoomScales` are the raw
    // values from the script, before FUN_00218230's log.
    std::function<void(std::span<const orphen::ported::psm2::Vec3> eyePoints,
                       std::span<const float> rollValues,
                       std::span<const float> zoomScales,
                       std::span<const orphen::ported::psm2::Vec3> lookAtPoints)>
        FUN_00217fe8_set_camera_path;

    // FUN_00218230 + uGpffffb6e8: set the camera's log2 zoom outright.
    std::function<void(float zoomLog2)> FUN_00218230_set_zoom;

    // uGpffffb6dc / DAT_0035564c, the third rotation FUN_0020bec8:49 puts into
    // the view matrix. Assigned outright by opcode 0x4C and by FUN_002676d8.
    std::function<void(float radians)> set_uGpffffb6dc_roll;

    // The camera's current eye and look-at, and cGpffffb6e1. Opcode 0x41 can
    // splice the live pose into its curve as the first or last control point,
    // which is how a cut starts from wherever the camera already is.
    struct CameraPose
    {
      orphen::ported::psm2::Vec3 eye{};
      orphen::ported::psm2::Vec3 lookAt{};
      std::uint8_t subMode = 0;
    };
    std::function<CameraPose()> cameraPose;

    // FUN_00216868: the engine RNG, read by opcode 0x95.
    std::function<std::uint32_t()> FUN_00216868_random;

    // FUN_00267d38: play a sound cue positioned on a pool entity. Extended
    // opcode 0x125.
    std::function<void(std::uint16_t cue, std::size_t slot)> FUN_00267d38_play_at_entity;

    // FUN_00267d88: the same with the volume left to the caller, which is what
    // extended opcode 0x126 is -- its second expression *is* the volume, and a
    // negative one means FUN_00267A80 drops the distance term entirely.
    std::function<void(std::uint16_t cue, std::size_t slot, int volume)>
        FUN_00267d88_play_at_entity;

    // FUN_00267a80: play a sound cue at a world coordinate the script names
    // itself, with its own volume scale. Extended opcodes 0x127 / 0x128.
    std::function<void(std::uint16_t cue, float x, float y, float z, int scale)>
        FUN_00267a80_play_at_point;

    // == FUN_0025b778's own debug output ==
    //
    // DAT_003555dd, the debug display byte the menu writes. Bit 7 is the
    // "SCR SUBPROC DISP" entry (`bGpffffb66d & 0x80` in the menu handler, and
    // gp 0xffffb66d resolves to 0x003555dd against the 0x00359F70 base).
    std::uint8_t DAT_003555dd_debugDisplay = 0;
    static constexpr std::uint8_t kSubprocDisplayBit = 0x80;

    // The two FUN_002681c0 call sites in FUN_0025b778, one callback each so the
    // format strings stay where the original keeps them.
    //   0x0034CA60  "Subproc:%3d [%5d]\n"   slot, the dword at (body - 4)
    std::function<void(int slot, std::int32_t subprocId)> FUN_002681c0_subprocLine;
    //   0x0034CA78  " %02d:%d(%X)\n"        work index, its value twice
    std::function<void(int index, std::uint32_t value)> FUN_002681c0_sceneWorkLine;

    // == The script's own voice channel ==
    //
    // Three channels, the same DAT_00356480 cache the dialogue stream's text
    // codes 0x16/0x18 and the battle module's spell lines use:
    //
    //   0x132 / 0x133  FUN_00206AE0  cache a VOICE.BIN entry against a channel
    //   0x134          FUN_00206C28  1 once no bank load is in flight
    //   0x135 / 0x136  FUN_00206D98  start the entry cached on a channel
    //   0x137          FUN_00206A90  non-zero while one is still playing
    //
    // s14_e001's post-victory ladder is built out of all four, which is why the
    // victory line is the first thing past the crab's death that needs them.
    std::function<bool(std::uint32_t bankId, std::uint32_t channel)> FUN_00206ae0_cache_voice;
    std::function<bool()> FUN_00206c28_voice_load_idle;
    std::function<bool(std::uint32_t channel)> FUN_00206d98_play_voice;
    std::function<bool()> FUN_00206a90_voice_busy;
    // FUN_00206F08 proper -- a named clip inside a multi-clip bank. Opcode
    // 0xBD's method 0x77 is a two-line wrapper over it.
    std::function<bool(std::uint32_t channel, std::uint32_t clipIndex)> FUN_00206f08_play_voice;

    // The music slots. 0x129 starts a slot the scene preloaded, 0x12A ramps one
    // up and 0x12B ramps one down -- see FUN_00205d90 / FUN_002063c8 /
    // FUN_00206260. The fader is 0..1000 over the slot record's volume byte.
    std::function<void(std::size_t slot, int fader)> FUN_00205d90_play_music_slot;
    std::function<void(std::size_t slot, int speed, int fader)> FUN_002063c8_ramp_music_up;
    std::function<void(std::size_t slot, int speed, int fader)> FUN_00206260_ramp_music_down;
    // 0x12C asks FUN_00206238 whether a slot's ramp is still in flight; 0x12D
    // stops a slot outright through FUN_00205F40.
    std::function<bool(std::size_t slot)> FUN_00206238_music_slot_ramping;
    std::function<void(std::size_t slot)> FUN_00205f40_stop_music_slot;
    // 0x12F sets a slot's fader at once, leaving the track running.
    std::function<void(std::size_t slot, int fader)> FUN_002060a8_set_music_fader;

    // FUN_00213640: suspend or resume the player's bandana. Extended opcode
    // 0x146's whole effect; it needs the bone-override table, which lives on the
    // runtime rather than in the pool.
    std::function<void(std::int32_t mode)> FUN_00213640_set_bandana;

    // Opcode 0x140/0x141's visual half. FUN_0020dd78 needs the parsed model and
    // FUN_0020dc38 writes entity +0x168, and both of those live on the runtime
    // rather than in the pool, so they come in the same way the bandana does.
    //
    // The pair is what makes a head swap look like a head swap: 0x140 resolves
    // bone role 6 on the character to decide where the replacement attaches, and
    // the hide loop blanks the bones the replacement stands in for. Without the
    // hide the original head is still drawn, inside the new one.
    // FUN_0020dc88: a bone-local point in world space, for opcode 0x64's bake.
    // The port already has the maths in psc3_skeleton; this is the palette
    // lookup, which lives with the runtime because the script has no view of
    // DAT_00357e00. nullopt means the parent slot has no palette this frame,
    // which is FUN_0020dc88's own +0x0C bit 0x2000 fallback.
    std::function<std::optional<orphen::ported::psm2::Vec3>(std::size_t parentSlot,
                                                            int bone,
                                                            orphen::ported::psm2::Vec3 localPoint)>
        FUN_0020dc88_bone_point;

    // FUN_002d2f40, called straight from opcode 0x13F rather than waited for.
    // Returns the pool slots it parked at +0x19C and +0x198 -- the close-up body
    // and the head -- or nullopt when the rig could not be built.
    std::function<std::optional<std::pair<std::int32_t, std::int32_t>>(std::size_t slot)>
        FUN_002d2f40_build_closeup_rig;

    std::function<std::size_t(std::size_t slot, std::uint8_t role)> FUN_0020dd78_bone_for_role;
    std::function<void(std::size_t slot, int firstBone, int count)> FUN_0020dc38_hide_bones;

    // Opcodes 0xB1..0xB4: the scripted bone override. FUN_0020da68 samples a
    // bone's pose at frame 0 of the entity's +0xA0 animation, in FUN_0020d8c0's
    // caller order (rotation xyz, translation xyz, scale); nullopt is its
    // return-0 path, which leaves the caller's zeroed buffer untouched.
    std::function<std::optional<std::array<float, 7>>(std::size_t slot,
                                                      std::size_t bone,
                                                      std::uint16_t animation)>
        FUN_0020da68_sample_bone_pose;
    std::function<void(std::size_t slot, std::size_t bone, const std::array<float, 7> &pose,
                       int durationFrames)>
        FUN_0020d8c0_set_bone_override;
    std::function<void(std::size_t slot, std::size_t bone)> FUN_0020d9c8_clear_bone_override;

    // Opcode 0x142 (FUN_002606d0) past its entity selection, which is the exact
    // undo of the pair above: FUN_00265f70 destroys every entity whose +0x192
    // names this slot, FUN_00251e40 rebuilds the bandana when the entity is the
    // lead, and FUN_0020dc48(-1) clears all 42 of its +0x168 bytes. Without it a
    // cutscene's replacement head outlives the cutscene, still wearing the last
    // pose the scene left it in, and the character's own head stays hidden
    // underneath it.
    std::function<void(std::size_t slot)> FUN_002606d0_detach_children;

    // FUN_00265EC0, which opcode 0x5C (FUN_0025F238) is a two-line wrapper
    // around. It is not the pool's own release: it gives the entity's dynamic
    // light slot back and it takes every entity parented to this one down with
    // it, recursively. A script destroys a rig by naming its visible pieces and
    // relies on the cascade for the rest -- s14_e031 never names the close-up
    // bandana, because destroying the bust it hangs off is supposed to be
    // enough.
    std::function<void(std::size_t slot)> FUN_00265ec0_destroy_entity;

    // FUN_00251e40 on an arbitrary slot: rebuild the bandana in slot 4 on this
    // entity when it is type 1. Opcode 0xB0 calls it on both halves of a lead
    // swap. It needs the entity's parsed model for the anchor bone, and resets
    // the rope state the runtime keeps, so it lives on the runtime.
    std::function<void(std::size_t slot)> FUN_00251e40_attach_bandana;

    // Opcodes 0xA4 and 0xA6 (FUN_00261f60 -> FUN_0022dbc8 / FUN_0022dc68).
    //
    // Both take a group mask and test it against the 0x78 terrain record's
    // +0x04 -- the same word entity +0x74 rejects against -- and both walk the
    // two primitive tables in lockstep, so record 78[i] selects record 80[i].
    // Between them they are how a map opens a door:
    //
    //   0xA4  bit 0x20 of the 0x80 record's +0x70, the draw-time hidden bit
    //   0xA6  bit 0x800 of the 0x78 record's word 0, the bit the ground scan
    //         requires before a primitive is terrain at all
    //
    // The inline byte reads the same way for both even though the polarity of
    // the two bits is opposite: zero turns the group off, non-zero turns it on.
    std::function<void(std::uint32_t groupMask, bool visible)> FUN_0022dbc8_show_map_primitives;
    std::function<void(std::uint32_t groupMask, bool solid)> FUN_0022dc68_enable_map_terrain;
    // Opcode 0xA5 (FUN_00262058 -> FUN_0022DB50): for every 0x78 record whose
    // +0x04 terrain word meets the mask, set (on) or clear (off) `bits` in that
    // same word. It rewrites what entity +0x74/+0x78 test, so it is how a
    // script lets the party onto floor that was refused to them.
    std::function<void(std::uint32_t groupMask, bool on, std::uint32_t bits)> FUN_0022db50_mask_map_terrain;

    // Opcodes 0x7D and 0x7E (FUN_00260738): a collision group index, an inline
    // channel byte (0..2) and a value. 0x7D writes a rotation channel, 0x7E a
    // translation channel, and each raises its bit in the group's dirty byte
    // for FUN_00208450 to spend. This is how a door swings -- the map's own
    // geometry moves, so the drawn door and its collision travel together.
    //
    // The map is not const here the way ScriptEnvironment::map is, which is why
    // this is a callback rather than a direct write.
    std::function<void(std::uint32_t group, std::uint8_t channel, float value, bool rotation)>
        FUN_00260738_move_collision_group;
    // FUN_00260958's, opcodes 0x81 and 0x82.
    std::function<void(std::uint32_t group, std::uint8_t channel, float rate, float offset, bool rotation)>
        FUN_00260958_wave_collision_group;

    // Opcodes 0x116 / 0x117 / 0x118 (FUN_002649a8 -> FUN_002257c0): a track
    // index and a value written into the UV animation record's +0x07 byte --
    // the "running" flag FUN_00225940 gates every track on, seeded to 1 by
    // FUN_002256f0. 0x117 aims at uGpffffb788, which is DAT_003556F8, the map's
    // own animation block (FUN_0022b5a8:369 builds it). Index 0 is a no-op in
    // the original because FUN_002257c0 returns early on a zero index, so the
    // records are effectively one-based.
    std::function<void(std::uint32_t track, std::uint8_t value)> FUN_002257c0_set_map_uv_track;

    // Opcode 0x116: the same byte in the entity's own block, +0x164 -- one of
    // the four copies its model keeps, so slots four apart share it.
    std::function<void(std::size_t slot, std::uint32_t track, std::uint8_t value)>
        FUN_002257c0_set_entity_uv_track;

    // Opcode 0x11A (FUN_00264a60 -> FUN_002257e0): copy track `from`'s current
    // (u, v) offset -- record +0x00 and +0x02 -- onto track `to`, in the map's
    // block. Same one-based numbering as above; either index zero is a no-op.
    std::function<void(std::uint32_t from, std::uint32_t to)> FUN_002257e0_copy_map_uv_offset;

    // Opcode 0x120 (FUN_00264be8 -> FUN_00225740): rewind a track of the map's
    // block -- (u, v), timer, link and repeat to zero, frame index to 0xFF --
    // leaving its +0x07 flags alone. A negative index rewinds every track, zero
    // does nothing.
    std::function<void(std::int32_t track)> FUN_00225740_reset_map_uv_track;

    // Opcode 0x148 (FUN_00265788): cGpffffb6e4, the camera's free-look latch.
    std::function<std::uint8_t()> cGpffffb6e4_free_look;

    // Opcode 0x13B (FUN_002653a0): DAT_00355657, the depth-blur level -- how
    // many of FUN_002000c0's six FUN_002020a8 passes run each frame.
    std::function<void(std::uint8_t level)> DAT_00355657_set_blur_level;

    // Opcode 0xCF (FUN_00264740 -> FUN_002148a8): run the swept hit test for
    // a slot with the four parameter bytes the script points at.
    // Returns the contact count, which is 0xCF's value.
    std::function<std::int8_t(std::size_t slot, std::uint32_t packedParameters)> FUN_002148a8_script_hit_test;

    // FUN_00237b38: start a dialogue stream at a blob offset, or terminate the
    // current one when the offset is zero. Both the scheduler and opcode 0x33
    // reach the text system through this.
    std::function<void(std::uint32_t blobOffset)> FUN_00237b38_start_dialogue;

    // Opcode 0xE1's `DAT_00354D2C = 0x10` and the FUN_002686A0 after it: the
    // frame mode is the runtime's, so the raise goes through here. See
    // ported/scene/save_prompt.h.
    std::function<void()> FUN_00265000_raise_save_prompt;

    // FUN_00237c60 / FUN_00237c70: is a stream up, and has it finished. Opcodes
    // 0x34 and 0x35 poll these every frame while a cutscene waits on a line.
    std::function<bool()> FUN_00237c60_dialogue_busy;
    std::function<bool()> FUN_00237c70_dialogue_complete;

    // FUN_002661a8: resolve a type id to its model record and make sure the
    // model and its texture are resident. Opcode 0x4D's per-id call.
    //
    // The order matters and is checkable: this is what fills the texture slot
    // cache, and s01_e024's preload list reproduces the EE dump's slot table
    // exactly -- 0x55 to the alt bank at 24, then 0x62, 0x64, 0x1, 0x3, 0x4,
    // 0x7, 0x5, 0x6 filling 11 through 17 behind the lead player's slot 10.
    std::function<void(std::uint16_t typeId)> FUN_002661a8_preload_model;

    // FUN_0022CD88, opcode 0xE5: load the PSB4 in scene-bundle category 2 with
    // this resource id into one of the four background descriptors at
    // DAT_00345A18. The scene's own backdrop arrives at load through
    // FUN_0022CDE8 instead; this is how a *cutscene* swaps one in mid-scene.
    // See ported/render/original_background_model.h.
    std::function<void(std::int16_t resourceId, std::int32_t slot)>
        FUN_0022cd88_load_background_model;

    // FUN_00265200, opcode 0xE6: that descriptor's +0x20 shade byte and its
    // +0x1C rotation about Z. Shade 0 is what turns a backdrop off, which is
    // the only thing that ever hides one -- FUN_0020C2F0 returns on it before
    // it builds anything.
    std::function<void(std::int32_t slot, std::uint8_t shade, float angleZ)>
        FUN_00265200_set_background_slot;

    // DAT_003555bc, the per-frame tick count. The fade steps by it.
    std::uint32_t frameTicks = orphen::ported::kNominalFrameTicks;

    // Diagnostics only. The frame number, and DAT_003555d0 as the actor pass
    // will see it. Opcode 0x55 reports here when a placement lands *inside*
    // geometry -- the situation the embedded-corner push-out exists to undo,
    // and which only gets one frame to be undone in.
    std::uint32_t frameNumber = 0;
    bool DAT_003555d0_collisionGroupMoved = false;

    // DAT_003555b8 (iGpffffb648), the tick *accumulator* -- FUN_002239c8:189
    // adds DAT_003555bc to it once per frame. It is the phase every native
    // wave in the engine is driven from, including FUN_002676d8's, so a
    // dropped frame advances the swell by the time it actually took rather
    // than by one frame.
    std::uint32_t DAT_003555b8_tickCounter = 0;
  };

  class SceneCommandInterpreter
  {
  public:
    // The blob is writable because opcode 0xD3 writes into it (FUN_002648F8).
    SceneCommandInterpreter(std::span<std::uint8_t> scriptBlob,
                            ScriptEnvironment environment,
                            ScriptTrace &trace)
        : blob_(scriptBlob), environment_(std::move(environment)), trace_(trace),
          currentEntity_(environment_.state != nullptr
                             ? environment_.state->DAT_00355044_currentEntity
                             : detachedSelection_)
    {
    }

    // FUN_0025bc68. Runs from an offset into the blob until the outermost block
    // ends. Returns false when the entry offset is outside the blob.
    bool FUN_0025bc68_run(std::uint32_t entryOffset);

    // FUN_0025b778 points both entity selection globals at pool slot 0 before
    // running the lead-bound slot, so that slot's opcodes act on the player.
    void selectEntity(std::size_t slot) { currentEntity_ = slot; }

    // True when execution stopped because the stream ran off the end of the blob
    // rather than at a block end. Always a decode desync.
    bool overran() const { return overran_; }

    // Set when execution stopped on an opcode with no implementation. The stream
    // is halted rather than skipped, because an unimplemented opcode whose
    // operands were not consumed desyncs everything after it -- one honest stop
    // beats a cascade of invented instructions.
    bool haltedOnUnimplemented() const { return haltedOnUnimplemented_; }
    std::uint16_t haltOpcode() const { return haltOpcode_; }
    std::uint32_t haltOffset() const { return haltOffset_; }

    // FUN_0025d618: point the stream at `blobOffset`, read a u32 count, then
    // evaluate count*3 expressions as x/y/z, and put the cursor back. Returns
    // false if the offset or the data runs off the end of the blob.
    //
    // Public because the battle camera needs it too: FUN_00246FC0 decodes the
    // encounter's camera spline points with the same call, out of the same
    // blob, and the expression evaluator it goes through lives here.
    bool decodePathWaypoints(std::uint32_t blobOffset,
                             std::vector<orphen::ported::psm2::Vec3> &waypoints);

  private:
    static constexpr std::size_t kCallStackDepth = 0x10;

    std::span<std::uint8_t> blob_;
    ScriptEnvironment environment_;
    ScriptTrace &trace_;

    // DAT_00355cd0 / pbGpffffbd60. Held as an offset rather than a pointer so
    // every read is bounds-checked against the blob.
    std::uint32_t streamOffset_ = 0;
    bool halted_ = false;
    bool overran_ = false;
    bool haltedOnUnimplemented_ = false;
    std::uint16_t haltOpcode_ = 0;
    std::uint32_t haltOffset_ = 0;

    std::uint16_t currentOpcode_ = 0; // DAT_00355cd8 / uGpffffbd68
    std::uint16_t literalToken_ = 0;  // uGpffffbd64

    // DAT_00355044 itself, not a copy: see
    // SceneScriptState::DAT_00355044_currentEntity. detachedSelection_ stands
    // in for a run with no state behind it.
    static constexpr std::size_t kNoEntity = orphen::ported::entity::kEntitySlotCount;
    std::size_t detachedSelection_ = kNoEntity;
    std::size_t &currentEntity_;

    // Shared by 0x4F and 0x51: place a spawned entity from a map placement
    // record and record it in the trace.
    bool FUN_00227070_ground_current_entity(float x, float y, float z);
    void placeFromRecord(std::size_t slot,
                         std::size_t recordIndex,
                         const orphen::ported::psm2::ObjectPlacementRecord &record,
                         SpawnRecord &spawnRecord);

    // Stream access. Every read checks the blob bounds and halts on overrun,
    // because a desynced stream must stop rather than wander.
    bool canRead(std::size_t byteCount) const;
    std::uint8_t peekU8() const;
    std::uint8_t readU8();
    std::uint32_t FUN_0025c1d0_readStreamU32(); // unaligned 32-bit read, advances 4

    // uGpffffb667 / 0x003555D7, opcode 0x136's volume byte. Boots at 0x80 like
    // the two beside it; nothing reads it back yet.
    std::uint8_t DAT_003555d7_voiceVolume_ = 0x80;
    void FUN_0025c220_relativeJump();

    // FUN_0025c258 / FUN_0025bf70.
    std::uint32_t FUN_0025c258_evaluate();
    bool FUN_0025bf70_decodeLiteral(std::uint32_t &value);

    // One expression, signed, over kScriptCoordinateScale -- the shape almost
    // every position operand in the file takes by hand.
    float scaledOperand()
    {
      return static_cast<float>(static_cast<std::int32_t>(FUN_0025c258_evaluate())) /
             kScriptCoordinateScale;
    }

    // The three dispatch tables, kept as three functions so the shape of
    // FUN_0025bc68 survives. Each returns the opcode's value for the expression
    // evaluator; statements ignore it.
    void dispatchLow(std::uint8_t opcode);                  // PTR_LAB_0031e1f8, 0x00..0x0A
    std::uint32_t dispatchStandard(std::uint8_t opcode);    // PTR_LAB_0031e228, 0x32..0xF5
    std::uint32_t dispatchExtended(std::uint8_t extension); // PTR_LAB_0031e538, 0x100..0x14A

    // Handlers, named for the original they came from. See
    // scene_script_opcodes.cpp.
    void FUN_0025bdd0_conditional_jump();     // 0x01
    void FUN_0025be10_switch_dispatch();      // 0x02
    void FUN_0025e628_process_resource_ids(); // 0x4D
    void FUN_0025e730_push_lookup_entry();    // 0x4E
    void FUN_0025e7c0_process_placements();  // 0x4F
    // FUN_0025E7C0's tail: the FUN_0025BA98 row stamped onto the entity.
    void FUN_0025e7c0_apply_object_record(
        orphen::ported::entity::OriginalEntity &entity,
        const orphen::ported::resource::StatRecord &record);
    void FUN_002618c0_set_global_rgb();      // 0x96
    void FUN_00261910_set_vector_with_rgb(); // 0x97
    void FUN_00261af0_set_sun_offset();     // 0x99
    void FUN_00261b80_arm_fade_track();      // 0x9A
    std::int32_t FUN_00263f28_allocate_light(); // 0xBF / 0xC0
    std::uint32_t FUN_0025d768_read_work_or_flag(); // 0x36, 0x38
    std::uint32_t FUN_0025d818_write_work_or_flag(); // 0x37, 0x39
    std::uint32_t FUN_0025e560_event_flag();          // 0x3D..0x40
    std::uint32_t FUN_00260318_read_object_register();    // 0x76
    std::uint32_t FUN_00260360_modify_object_register(); // 0x77..0x7C
    std::uint32_t FUN_00263e30_give_item(); // 0xBC
    std::uint32_t FUN_00264448_set_frame_feedback();      // 0xC8 / 0xC9
    std::uint32_t FUN_00263ee0_call_function_table_entry(); // 0xBE
    void FUN_00263d10_set_global_color();                // 0xB9, 0xBA
    void FUN_00263db0_set_fade_radius_pair();            // 0xBB
    void FUN_00263cb8_set_camera_distance();             // 0xB8
    std::uint32_t FUN_0025f0d8_select_slot_by_index();   // 0x58
    std::uint32_t FUN_0025f150_select_by_record_index(); // 0x5A
    std::uint32_t FUN_0025f1c8_placement_field();        // 0x5B
    std::uint32_t FUN_0025eaf0_init_selected();  // 0x50
    std::uint32_t FUN_0025eb48_set_pw_all();     // 0x51
    std::uint32_t FUN_0025edc8_spawn_by_type();  // 0x52
    void FUN_0025eeb0_set_entity_position();     // 0x54, 0x55
    void FUN_00263148_rebuild_follower_graph();  // 0xAB
    std::uint32_t FUN_0025f120_get_slot_index(); // 0x59
    std::uint32_t FUN_0025f4b8_test_lead_flag_word(); // 0x61
    std::uint32_t FUN_00260080_distance_to_lead();    // 0x71
    // The gates and the flag-2 fade 0x8A, 0x8B and 0x8C share.
    bool warpPending() const;
    bool leadStandsOnWarpFloor(std::uint32_t mask, std::uint32_t flags) const;
    void beginWarpFade(std::uint32_t flags);
    std::uint32_t FUN_0025f548_find_entity_by_tag();  // 0x62
    std::uint32_t FUN_0025dff0_set_manual_camera();   // 0x46
    std::uint32_t FUN_00265290_get_or_set_gate_mask(); // 0xE7 / 0xE8
    std::uint32_t FUN_002651a0_load_background_model(); // 0xE5
    std::uint32_t FUN_00265200_set_background_slot();   // 0xE6
    std::uint32_t FUN_0025dab8_backup_map_coordinates(); // 0x3A
    std::uint32_t FUN_0025da78_map_coordinates();        // 0x3B
    std::uint32_t FUN_0025daf8_set_map_prop_bank();   // 0x3C
    std::uint32_t FUN_002601f8_entity_distance_or_angle(); // 0x74, 0x75

    // The choreography family. See the block comment in the .cpp: every one of
    // these advances the focus entity's +0x1BC step counter when it finishes,
    // which is how a cutscene keeps its place in a VM with no yield.
    std::uint32_t FUN_00265840_set_focus();        // 0xEB
    std::uint32_t FUN_00265880_set_step();         // 0xEC
    std::uint32_t FUN_002658b0_get_step();         // 0xED
    std::uint32_t FUN_00265d88_consume_interact(); // 0xE9
    std::uint32_t FUN_00265818_focus_index();      // 0xEA
    std::uint32_t FUN_002658c0_step_toward_xy();   // 0xEE..0xF1
    std::uint32_t FUN_00265b90_anim_for_duration(); // 0xF2
    std::uint32_t FUN_00265c30_anim_until_done();   // 0xF3
    std::uint32_t FUN_00265cb0_rotate_toward();     // 0xF4
    std::uint32_t FUN_00265d98_promote_state();     // 0xF5
    std::uint32_t FUN_0025ee08_read_position();     // 0x53
    std::uint32_t FUN_0025db20_build_camera_path_pair(); // 0x41
    std::uint32_t FUN_0025de08_build_camera_path();   // 0x43
    std::uint32_t FUN_0025dd60_step_camera_path();    // 0x42 / 0x44
    std::uint32_t FUN_0025efa8_set_entity_scale();    // 0x56
    std::uint32_t FUN_0025f010_set_draw_reach();      // 0x57
    std::uint32_t FUN_002610a8_request_scene_change();// 0x8E
    std::uint32_t FUN_002604a8_publish_rig_children();// 0x13F
    std::uint32_t FUN_0025f700_detach_from_bone();    // 0x64
    std::uint32_t FUN_00260ce0_set_overlay_colour();  // 0x89
    std::uint32_t FUN_00261fd8_retag_map_primitives();// 0xA7
    std::uint32_t FUN_0025dfc8_release_camera();      // 0x45
    void FUN_0025f5d8_attach_and_place_entity();      // 0x63
    void FUN_0025f950_convert_to_npc();               // 0x66
    std::uint32_t FUN_00263630_swap_lead_with_selected(); // 0xB0
    void FUN_002589c0_release_party_slot(std::size_t slot);
    std::uint32_t FUN_002631f0_bind_party_slot();     // 0xAC
    static void FUN_0023a518_apply_party_record(orphen::ported::entity::OriginalEntity &entity,
                                                const orphen::ported::resource::StatRecord &record);
    std::uint32_t FUN_00263498_release_party_slot();  // 0xAD, 0xAE
    std::uint32_t FUN_002635c0_select_party_member();  // 0xAF
    std::uint32_t FUN_00260578_spawn_attached_prop(); // 0x140, 0x141
    void FUN_00263878_clear_bone_override();          // 0xB1
    void FUN_002638d8_set_bone_scale();               // 0xB2
    void FUN_00263978_set_bone_translation();         // 0xB3
    void FUN_00263a58_set_bone_pose_field();          // 0xB4
    // The shared tail of 0xB2..0xB4: select, sample, patch, override.
    void setBonePoseFields(std::uint32_t selector, std::size_t savedCurrent, std::uint32_t bone,
                           std::size_t firstField, std::span<const std::int32_t> values,
                           float scale);
    void FUN_00263c58_set_entity_short_and_word();    // 0xB7
    std::uint32_t FUN_00265790_set_global_byte();     // 0x149
    std::uint32_t FUN_00261100_arm_ramp();            // 0x90
    std::uint32_t FUN_002611b8_step_ramp();           // 0x91

    // The two outcomes s01_e024's floor panels reach. Both have unambiguous
    // operand widths -- 0x6D takes one signed byte, 0xE1 takes none -- so
    // neither is a guess about how much stream to consume.
    std::uint32_t FUN_0025fd10_set_player_lock();   // 0x6D
    std::uint32_t FUN_00260038_angle_to_lead();     // 0x70
    std::uint32_t FUN_00260c20_dispatch_rgb_event(); // 0x85, 0x87
    std::uint32_t FUN_00260ca0_advance_fade();       // 0x86
    std::uint32_t FUN_00265000_boot_party_for_battle(); // 0xE1

    // The object-script slot table. See analyzed/scene_script_frame_entry.c.
    std::uint32_t FUN_00261cb8_install_slot();   // 0x9D
    std::uint32_t FUN_00261d18_clear_slot();     // 0x9E
    std::uint32_t FUN_00261d88_slot_occupied();  // 0x9F
    std::uint32_t FUN_00261de0_find_free_slot(); // 0xA0

    // FUN_0025ce30's channels. See SceneScript::FUN_0025ce30_run_event_scheduler.
    std::uint32_t FUN_00261e30_arm_event_channel();   // 0xA1
    std::uint32_t FUN_00261ea8_clear_event_channel(); // 0xA2
    std::uint32_t FUN_00261f08_read_event_channel();  // 0xA3
    std::uint32_t FUN_00262f38_install_lead_slot(); // 0xA8
    std::uint32_t FUN_00263118_clear_lead_slot();   // 0xAA
    std::uint32_t FUN_00262f80_step_lead_toward();  // 0xA9

    orphen::ported::entity::OriginalEntity *resolveEntity(std::uint32_t index);
    // FUN_0025D6C0 with the caller's saved current entity as the 0x100
    // fallback. Use this, not resolveEntity, in any handler whose operands are
    // evaluated before the selector is applied.
    orphen::ported::entity::OriginalEntity *resolveEntityFrom(std::uint32_t index,
                                                              std::size_t savedCurrent);

    // puGpffffb0d8, or null when nothing is in focus.
    orphen::ported::entity::OriginalEntity *focusEntity();
    void alignStreamTo4();
    std::uint32_t haltUnimplemented(std::uint16_t opcode);

    // Record the opcode currently being dispatched. Called before the handler
    // touches the stream, so `streamOffset_ - 1` is still the opcode byte.
    void noteOpcode(std::uint16_t opcode, OpcodeSupport support);

    // An opcode whose operands are read out of the original but whose effect is
    // deliberately not modelled. Consumes `expressionCount` expressions and then
    // `inlineBytes` raw stream bytes, in that order -- which is the shape of
    // nearly every handler in PTR_LAB_0031e228. Anything that reads its inline
    // bytes *before* its expressions, or that branches on an operand, needs a
    // real handler instead.
    //
    // The counts must come from src/FUN_*.c. A wrong count desyncs the whole
    // stream after it, which is exactly what haltUnimplemented exists to avoid.
    std::uint32_t consumeOnly(std::uint16_t opcode, int expressionCount, std::size_t inlineBytes = 0);
  };

} // namespace orphen::ported::script
