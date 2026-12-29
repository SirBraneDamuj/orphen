#pragma once

#include "ported/render/original_screen_fade.h"
#include "ported/script/scene_command_interpreter.h"
#include "ported/script/script_trace.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace orphen::ported::script
{

  // Native counterpart of src/FUN_0025b390.c (scene_loader_and_initializer) and
  // the five entrypoint drivers it sets up. See
  // analyzed/map_bootstrap_sequence.c.
  //
  // The blob starts with eleven dwords. Words 0..4 are entry offsets, each
  // invoked from its own function in the original; words 5 and 6 point at the
  // string offset table and the scene's texture page id list.
  constexpr std::size_t kSceneScriptHeaderWordCount = 11;

  // Cleared by FUN_0025b390 as 65 dwords immediately after the script body.
  // The table itself lives in SceneScriptState, next to the rest of the
  // script-visible globals.
  constexpr std::size_t kObjectScriptSlotCount = 65;

  // FUN_0025b600's divisor. Deliberately not kScriptCoordinateScale: the scene
  // defaults block is scaled by 1000, the coordinate opcodes by 100000.
  inline constexpr float kSceneDefaultScale = 1000.0f;

  // Passed to runAtOffset when the run selects nobody itself: it then starts
  // with whatever the last script body left in DAT_00355044.
  constexpr std::size_t kNoSelectedEntity = static_cast<std::size_t>(-1);

  // DAT_00355060, cleared as 128 dwords.
  // DAT_00355060 is 128 words; see SceneScriptState::kWorkWordCount.

  // FUN_0025b6d0's group-0xE write, `*(u32 *)(DAT_00355060 + 0x68) = 0x32`.
  // The 0x68 is a byte offset into that dword array.
  constexpr std::size_t kGroupESceneWorkWord = 0x68 / 4;

  enum class SceneScriptEntry : std::size_t
  {
    Init = 0,             // FUN_0025b6d0, at load
    Start = 1,            // FUN_0025b728, at load
    Tick = 2,             // FUN_0025b778, every frame
    ActorStatePrimary = 3,   // FUN_0025b978
    ActorStateSecondary = 4, // FUN_0025b9a8
  };

  const char *sceneScriptEntryName(SceneScriptEntry entry);

  class SceneScript
  {
  public:
    // Returns false when the blob is too small to hold a header.
    bool load(std::span<const std::uint8_t> decodedScript);

    bool loaded() const { return !blob_.empty(); }
    std::span<const std::uint8_t> blob() const { return blob_; }
    std::uint32_t headerWord(std::size_t index) const;

    // FUN_0025b778:23. The authored subproc id in front of a slot body, which
    // is what the SCR SUBPROC DISP overlay names. -1 when there is no room.
    std::int32_t subprocIdAt(std::uint32_t bodyOffset) const;
    std::uint32_t entryOffset(SceneScriptEntry entry) const;

    // The scene's texture page ids, from header word 6: a zero-terminated list
    // of halfwords. Read for the report; the port already gets its textures from
    // the MCB bundle.
    const std::vector<std::uint16_t> &texturePageIds() const { return texturePageIds_; }

    // FUN_0025b600's per-scene defaults, parsed at load. The spawn is the one
    // the game uses when you arrive without an explicit warp target -- which is
    // what loading a map from the debug menu does. Empty when the scene carries
    // no such block.
    // Header word 5's table of dialogue record offsets, ascending, zero
    // sentinel dropped. A record's extent is the gap to the next entry, which is
    // how the text can be read without walking a single control code.
    const std::vector<std::uint32_t> &dialogueRecordOffsets() const { return dialogueRecordOffsets_; }

    // The half-open [begin, end) of the record containing `offset`, or an empty
    // pair when it is not in the table.
    std::pair<std::uint32_t, std::uint32_t> dialogueRecordBounds(std::uint32_t offset) const;

    // FUN_0025b600's copy into DAT_00325394: entry N names the texture page
    // for global slot N, zero meaning "leave the slot alone". Empty when the
    // scene has no header word 6 block.
    const std::optional<std::array<std::uint16_t, 16>> &textureSlotTable() const
    {
      return textureSlotTable_;
    }

    const std::optional<orphen::ported::psm2::Vec3> &sceneSpawn() const { return sceneSpawn_; }
    const std::optional<float> &sceneDrawDistance() const { return sceneDrawDistance_; }

    // FUN_0025b6d0: clears the 0x4E lookup counter and runs header word 0.
    // FUN_0025b728: runs header word 1.
    //
    // These are the two the engine runs at load. The other three exist and are
    // reachable through runEntry, but nothing calls them yet -- see
    // port/docs/scene-script.md for what turning them on pulls in.
    bool FUN_0025b6d0_run_init(const ScriptEnvironment &environment, ScriptTrace &trace);
    bool FUN_0025b728_run_start(const ScriptEnvironment &environment, ScriptTrace &trace);

    bool runEntry(SceneScriptEntry entry, const ScriptEnvironment &environment, ScriptTrace &trace);

    // Header word 3 is the interaction hook, and FUN_00252828 sets
    // psGpffffb79c to the probed entity before running it -- so unlike every
    // other entry, this one needs an entity pre-selected.
    bool runEntryForEntity(SceneScriptEntry entry,
                           const ScriptEnvironment &environment,
                           ScriptTrace &trace,
                           std::size_t selectedEntity);

    // FUN_0025b778: the per-frame path. Runs header word 2, then every occupied
    // general slot 0x00..0x3D in order, then the lead-bound slot 0x40 with the
    // entity selection pointed at pool slot 0.
    //
    // The slots are not coroutines: each holds a fixed entry offset and is
    // re-entered from the top every frame, running to a block end. Nothing in
    // the original ever suspends the interpreter mid-stream. See
    // analyzed/scene_script_frame_entry.c.
    //
    // FUN_0025cfb8, the cinematic bars, is stepped from the end of this the
    // way the original does; the renderer reads the resulting height off the
    // shared `Letterbox`.
    bool FUN_0025b778_run_tick(const ScriptEnvironment &environment, ScriptTrace &trace);

    // FUN_0025BC68(0x354D90): a whole script of one opcode, 0xE1, that
    // FUN_0022A418 keeps in the executable to raise the arrival save prompt.
    void FUN_0022a418_run_arrival_save_script(const ScriptEnvironment &environment,
                                              ScriptTrace &trace);

    // FUN_0025D380: put the fade-in body in the first free slot of 0..0x3D, arm
    // the fade-in at `speed` and raise flag 0x510, which the body clears. The
    // body is not in the scene's blob, so its slot holds kSharedBodyBit instead
    // of an offset.
    static constexpr std::uint32_t kSharedBodyBit = 0x80000000u;
    void setFUN_0025d380_body(std::span<const std::uint8_t> body)
    {
      sharedBody_.assign(body.begin(), body.end());
    }
    void FUN_0025d380_start_fade_in(orphen::ported::render::ScreenFade &fade, std::uint16_t speed);

    // FUN_0025ce30: the timed event scheduler, run from inside the tick between
    // header word 2 and the slot loop.
    //
    // This is the mechanism a cutscene is actually built out of. Because the VM
    // has no yield, a scene cannot express "walk here, wait, then speak" as one
    // routine; instead opcode 0xA1 arms a channel with a stream of 8-byte
    // records and this pays them out over time, sending each either straight
    // into the dialogue driver or into a free object-script slot. s01_e012's
    // opening is thirteen such streams.
    //
    // Public so it can be exercised on its own; the tick calls it.
    void FUN_0025ce30_run_event_scheduler(const ScriptEnvironment &environment, ScriptTrace &trace);

    // PC-only, for the --wait-markers overlay: per channel, the frames left on
    // a delay the last scheduler pass was counting down (gate open, timer short
    // of its record's delay), or 0. Written by the scheduler, read by nothing
    // the game sees.
    const std::array<std::uint32_t, SceneScriptState::kEventChannelCount> &
    diagnosticTimerFramesLeft() const
    {
      return diagnosticTimerFramesLeft_;
    }

    // FUN_0025b918: slots 0x3E and 0x3F, which the frame function runs later,
    // after the entity updates rather than before them.
    bool FUN_0025b918_run_late_slots(const ScriptEnvironment &environment, ScriptTrace &trace);

    // FUN_0025bf20: the whole of what a type 0x38 entity does per frame.
    //
    // A script-driven NPC carries its *own* program: opcode 0x66 parks a blob
    // offset in +0x130 and the actor loop runs the body there every frame, with
    // the entity installed as both the current selection (iGpffffb0d4) and the
    // choreography focus (iGpffffb0d8). That is where the walking, turning and
    // per-actor animation of a cutscene actually lives -- the scene-level tick
    // only starts things off. Without it a cast converted by 0x66 stands still
    // and plays whatever pose the init gave it.
    //
    // The offset is loaded with `lh` at 0x0025bf4c, so it is *signed*: a body
    // has to sit in the low half of the blob, and a negative is not a body.
    bool FUN_0025bf20_run_npc_body(std::int16_t bodyOffset,
                                   const ScriptEnvironment &environment,
                                   ScriptTrace &trace,
                                   std::size_t entitySlot);

    // The two actor-state entries. Header word 3 is the player's interaction
    // hook (FUN_00252828) and word 4 is the entity teardown hook (FUN_00265ec0,
    // for an entity with +0x02 bit 0x8000); neither is per-frame, so neither is
    // driven by the tick above. Both go through runEntryForEntity, from
    // PortRuntime's interaction path and the pool's teardown hook.

    // Reported by the last runEntry call.
    bool lastRunOverran() const { return lastRunOverran_; }
    bool lastRunHaltedOnUnimplemented() const { return lastRunHaltedOnUnimplemented_; }
    std::uint16_t lastHaltOpcode() const { return lastHaltOpcode_; }
    std::uint32_t lastHaltOffset() const { return lastHaltOffset_; }
    // The entry offset of the body that overran, so the desync can be traced.
    std::uint32_t lastOverrunEntry() const { return lastOverrunEntry_; }

    // How many of the 65 object-script slots currently hold an entry, so the
    // report can say how much the per-frame path is carrying.
    std::size_t occupiedObjectScriptSlots() const;

    // The script-visible globals, so callers can hand them to the interpreter
    // and inspect them afterwards.
    SceneScriptState &state() { return state_; }
    const SceneScriptState &state() const { return state_; }

    // FUN_0025d618, standing on its own. FUN_00246FC0 decodes the encounter's
    // camera spline points out of this same blob and through this same
    // expression evaluator, but it is called from the battle module rather than
    // from a running script, so it gets a throwaway interpreter -- the point
    // lists are literals and reach nothing in the environment.
    bool FUN_0025d618_decode_waypoints(std::uint32_t blobOffset,
                                       std::vector<orphen::ported::psm2::Vec3> &waypoints);

  private:
    std::vector<std::uint8_t> blob_;
    std::vector<std::uint8_t> sharedBody_;
    std::uint32_t headerWords_[kSceneScriptHeaderWordCount]{};
    std::vector<std::uint16_t> texturePageIds_;
    std::vector<std::uint32_t> dialogueRecordOffsets_;
    std::optional<orphen::ported::psm2::Vec3> sceneSpawn_;
    std::optional<float> sceneDrawDistance_;
    std::optional<std::array<std::uint16_t, 16>> textureSlotTable_;
    void FUN_0025b600_read_scene_defaults();
    void FUN_0025b288_read_dialogue_window();
    SceneScriptState state_;
    std::array<std::uint32_t, SceneScriptState::kEventChannelCount> diagnosticTimerFramesLeft_{};

    // Shared by runEntry and the slot loops.
    bool runAtOffset(std::uint32_t offset,
                     const ScriptEnvironment &environment,
                     ScriptTrace &trace,
                     std::size_t selectedEntity);

    bool lastRunOverran_ = false;
    std::uint32_t lastOverrunEntry_ = 0;
    bool lastRunHaltedOnUnimplemented_ = false;
    std::uint16_t lastHaltOpcode_ = 0;
    std::uint32_t lastHaltOffset_ = 0;
  };

} // namespace orphen::ported::script
