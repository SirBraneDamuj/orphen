#pragma once

#include "harness/disc_resource_loader.h"
#include "runtime/input_state.h"
#include "runtime/movie_host.h"
#include "harness/map_viewer.h"
#include "harness/battle_scenario.h"
#include "harness/control_script.h"
#include "harness/story_routes.h"
#include "runtime/original_lead_player.h"
#include "ported/camera/original_chase_camera.h"
#include "ported/camera/original_field_camera.h"
#include "ported/original_random.h"
#include "ported/debug/original_debug_text.h"
#include "ported/debug/original_position_display.h"
#include "ported/player/original_chest_cutscene.h"
#include "ported/player/original_item_window.h"
#include "ported/scene/area_map.h"
#include "ported/scene/equip_screen.h"
#include "ported/scene/field_menu.h"
#include "ported/scene/island_map.h"
#include "ported/scene/field_pause.h"
#include "ported/scene/battle_pause.h"
#include "ported/scene/save_prompt.h"
#include "ported/sound/original_sound_engine.h"
#include "ported/sound/original_voice_index.h"
#include "ported/text/original_dialogue_text.h"
#include "ported/text/original_dialogue_stream.h"
#include "ported/resource/character_stats.h"
#include "ported/resource/hit_parameter_table.h"
#include "ported/resource/item_database.h"
#include "ported/render/original_frame_feedback.h"
#include "ported/render/original_lens_flare.h"
#include "ported/render/original_screen_layers.h"
#include "ported/render/original_letterbox.h"
#include "ported/render/original_screen_fade.h"
#include "ported/input/mapped_action_history.h"
#include "ported/battle/battle_encounter.h"
#include "ported/battle/battle_party.h"
#include "ported/battle/battle_character_update.h"
#include "ported/battle/battle_command_input.h"
#include "ported/battle/battle_trace.h"
#include "ported/entity/actor_dispatch_table.h"
#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/entity_descriptor_table.h"
#include "ported/entity/entity_path_follow.h"
#include "ported/entity/entity_pool.h"
#include "ported/entity/original_hit_sparks.h"
#include "ported/entity/original_fountain_particles.h"
#include "ported/entity/original_haze_particles.h"
#include "ported/entity/original_plume_pool.h"
#include "ported/entity/original_bug_swarm.h"
#include "ported/entity/original_quaris_aura.h"
#include "ported/entity/original_rain_pool.h"
#include "ported/entity/original_snow_pool.h"
#include "ported/render/original_background_model.h"
#include "ported/entity/original_gather_particles.h"
#include "ported/entity/original_smoke_cloud.h"
#include "ported/entity/original_spray_particles.h"
#include "ported/render/original_entity_draw.h"
#include "ported/render/original_shadow.h"
#include "ported/render/original_weapon_trail.h"
#include "ported/entity/original_particles.h"
#include "ported/entity/player_bandana.h"
#include "runtime/entity_model_store.h"
#include "runtime/object_gallery.h"
#include "ported/resource/elf_data_reader.h"
#include "ported/script/scene_script.h"
#include "runtime/ps2_memory.h"
#include "ported/original_frame_timing.h"
#include "ported/render/original_map_visibility.h"
#include "ported/render/original_view_projection.h"

#include <array>
#include <memory>
#include <cstdint>
#include <utility>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace orphen::port
{

  struct PortRuntimeConfig
  {
    std::filesystem::path decodedPsm2Path;
    std::filesystem::path discRoot;
    // --voice-index: VOICE.BIN, or an EE dump holding the boot-loaded copy of
    // its table. Left empty, the disc root is searched for either.
    std::filesystem::path voiceIndexPath;
    orphen::harness::McbSceneSelection discScene;
    bool hasDiscScene = false;
    // --from-scene sNN_eMMM: seed DAT_00354D80/84, the pair FUN_0022B2C0 leaves
    // naming the scene the player departed. Loading a scene straight off the
    // command line has no departure, so without this a script that switches on
    // opcode 0x3A takes its default arm. s01_e014 reached from the crab boss is
    // `--from-scene s14_e001`.
    orphen::harness::McbSceneSelection fromScene;
    // Harness only: who is leading when the first scene loads, as an entity type.
    std::int16_t leadType = 1;
    bool hasFromScene = false;
    bool exitAfterUsage = false;
    bool loadOnly = false;
    bool printSceneTree = false;
    bool printScriptReport = false;
    // --glyph-report. Prints the dialogue window's glyph slots read back as
    // text every time they change, next to what the renderer actually drew.
    bool printGlyphReport = false;
    bool printActorReport = false;
    // --inventory-report: the loadout and item counts at the end of the run.
    bool printInventoryReport = false;
    // --battle-report: the loadout -> button -> mask binding, the party the
    // scene built, and every frame the player's action byte or state changed.
    bool printBattleReport = false;
    bool printRenderReport = false;
    // --sound-report: every cue the frame loop asked for, and what happened.
    bool printSoundReport = false;
    // --model-report: parse every grp record in the bundle and print its counts.
    bool printModelReport = false;
    // --scr-trace-range <lo>-<hi>: log every SCR opcode executed at a blob
    // offset inside the range, with the frame it ran on.
    //
    // The aggregate report answers "was this opcode reached"; this answers "in
    // what order, and did the branch go the way I think". It is the only way to
    // read a body the port has no disassembler for -- feed it the offsets the
    // report already prints. Off unless a range is given; `hasScrTraceRange`
    // rather than a sentinel because offset 0 is a legal bound.
    bool hasScrTraceRange = false;
    std::uint32_t scrTraceRangeLow = 0;
    std::uint32_t scrTraceRangeHigh = 0;
    // --arm-stream <hex>[:<frame>]: arm scheduler channel 0 with a stream, the
    // same way opcode 0xA1 does, at the given frame.
    //
    // Most of a scene's cutscenes are not in the opening chain -- they are armed
    // by floor panels the player walks onto, and a panel is a two-triangle
    // square that no constant stick input will reliably find. This reaches them
    // without solving navigation, which is the only way to exercise the second
    // half of a scene's choreography headlessly.
    // --set-event-flag <id>[:<frame>]: raise one event flag from the harness. The
    // id is decimal or 0x hex; frame 0, the default, is before the init entry.
    // A probe, not a ported behaviour: it exists so a path the port cannot yet
    // reach on its own -- s14_e001's post-victory chain, which waits on flag
    // 820 -- can be walked and checked against hardware.
    // --set-work <index>=<value>[:<frame>]: poke one scene work word. The same
    // kind of probe as --set-event-flag: it stands in for something the port
    // cannot yet reach on its own so the rest of a sequence can be walked.
    bool hasSetWork = false;
    std::uint32_t setWorkIndex = 0;
    std::uint32_t setWorkValue = 0;
    std::uint32_t setWorkFrame = 1;
    // --enemy-hp <slot>=<hp>[:<frame>]: write one pool slot's current hit
    // points (+0x12A). A harness probe for reaching a boss's later phases --
    // a headless run has no way to land enough damage on its own, which is
    // what kept s14_e001's swarm phase out of reach. It writes the same field
    // the stat record writes at spawn, so nothing downstream can tell the
    // difference; it is still a probe, not something the game does.
    // Repeatable: one entry per slot, so a whole wave can be brought low.
    struct EnemyHpProbe
    {
      std::uint32_t slot = 0;
      std::uint32_t value = 0;
      std::uint32_t frame = 1;
    };
    std::vector<EnemyHpProbe> enemyHp;
    // --set-event-flag, repeatable: each entry is (flag id, frame).
    std::vector<std::pair<std::uint32_t, std::uint32_t>> setEventFlags;
    bool hasArmStream = false;
    std::uint32_t armStreamOffset = 0;
    std::uint32_t armStreamFrame = 1;
    // --snapshot-at <frame>: fire the 'G' diagnostic snapshot from a headless
    // run instead of a keypress, so the same report can be produced at a frame
    // number and diffed between builds. 0 means never.
    std::uint32_t snapshotFrame = 0;
    // --hide-slots: pool slots to drop from the published draw list. Triage
    // only -- it answers "which entity is that" for on-screen geometry, which
    // no report can, because a report names entities and a screenshot names
    // pixels. Nothing else reads it, so it cannot affect simulation.
    std::vector<int> hideSlots;
    // Lighting behaviours read out of VU1. The unlit flag is ON -- a GS dump of
    // s01_e012's shop proved it, see SceneLighting -- and --lighting-no-unlit
    // A/Bs it. The light floor is still derived-only and stays off behind
    // --lighting-floor, so a regression is attributable to exactly one of them.
    // --gleam-report measures the specular pass without drawing it.
    bool applyLightFloor = false;
    // The entity path's floor is hardware-confirmed (s03_e002) and on;
    // --lighting-no-entity-floor A/Bs it. See SceneLighting.
    bool applyEntityLightFloor = true;
    bool applyUnlitFlag = true;
    // The dynamic point lights default ON, unlike the two above: the VU0 list
    // they are built from was read back out of a save state and matched the
    // script's table exactly, so this is a confirmed path rather than a derived
    // one. --lighting-no-points is here to A/B it against the previous look.
    bool suppressPointLights = false;
    // --map-no-blend: draw every map primitive opaque, the way the port did
    // before FUN_00211230's ABE block was ported. Diagnostic only.
    bool suppressMapBlend = false;
    // --no-screen-smear: skip FUN_00201a38's quad while still capturing
    // the source, so two captures of the same frame isolate exactly what
    // the smear contributes.
    bool suppressScreenSmear = false;
    // --no-depth-blur: skip FUN_002020A8's passes, for the same comparison.
    bool suppressDepthBlur = false;
    // --map-base-slot: draw only material slot 0, the way the port did before
    // FUN_00211230's slot loop was ported. Diagnostic only.
    bool mapBaseSlotOnly = false;
    // --entity-bound-texture: ignore each PSC3 subdraw's texture selector.
    bool entityBoundTextureOnly = false;
    // --scr-dump <path>: write the scene script blob out exactly as the
    // interpreter sees it, so its bytecode can be read outside the runtime.
    std::string scrDumpPath;
    // Bring back the JP battle logo: flip the `if (0 == 1)` around the 13
    // battle-logo calls the US scripts kept and put the 85 deleted ones back.
    // A port option, not US behaviour, but on unless --no-battle-logo.
    bool battleLogo = true;
    // --wait-markers: a top-left panel lit by whichever cutscene wait
    // (0x1A voice, 0x0C hold, FUN_0025ce30 timer) is holding the scene.
    bool waitMarkers = false;
    // --dump-map-textures <dir>: write the decoded map texture pages out as PAM
    // and stop caring about them. Empty means no dump.
    std::string dumpMapTexturesPath;
    // --dump-scene-resources <dir>: every record of the scene bundle, decoded.
    // Empty means no dump.
    std::string dumpSceneResourcesPath;
    // --no-background: skip FUN_0020C290's models, to see what is underneath.
    bool drawBackgroundModels = true;
    // --no-haze: skip the 0x109 field's draw half. The pool still steps, so
    // the records keep their positions and the gate keeps its value -- this
    // only takes the layer off the screen, which is how to tell a scene that
    // is too hazy from one that is wrong underneath.
    bool drawHazeField = true;
    // --pose-report <slot>: dump one entity's bone palette next to an
    // unfiltered rebuild of it, bone by bone, and name the first divergence.
    int poseReportSlot = -1;
    bool printGleamReport = false;
    // --frame-stats: accumulate a per-phase render breakdown and print it
    // every kFrameStatsWindow frames. Windowed runs only -- headless never
    // calls render(), which is where all of it is collected.
    bool printFrameStats = false;
    // --no-vsync. Read by main() when it opens the window, not by the runtime.
    bool vsync = true;
    // --no-audio. Read by main(): headless and capture runs never open a
    // device anyway, so this only matters for a normal windowed run.
    bool audio = true;
    // --no-movies: log each FMV instead of playing it. Read by main(), which is
    // the only place a movie can be put on screen.
    bool movies = true;
    // --movie <id>: queue a movie the way the debug menu's MOVIE No entry does,
    // so the first frame plays it and lands on s12_e099.
    int debugMovie = 0;
    // --window <w>x<h>. The default is 4:3, which is the shape the game was
    // displayed at and so has no letterbox bars; anything else does, which is
    // the only way to see whether something respects them.
    int windowWidth = 960;
    int windowHeight = 720;
    // --sound-dump <path>: mix the frame loop's cues into a WAV. Headless only;
    // it is how the mixer gets checked without a speaker.
    std::string soundDumpPath;
    // --music-solo: mute the effect pool and voice line in the mixer, so a
    // --sound-dump holds only the sequence slots. Diagnostic only.
    bool musicSolo = false;
    // --no-reverb: hold the effect bus off whatever a music record asks for, so
    // a wet track can be A/B'd against the dry mix the port used to produce.
    // Diagnostic only; it is a divergence from the original by definition.
    bool noReverb = false;
    // --no-scr-subproc-disp: clear DAT_003555dd bit 7, which the port otherwise
    // holds set so the subproc lines ride along with the position readout the
    // same overlay already draws. 'P' toggles it at runtime.
    bool noSubprocDisplay = false;
    // --screenshot <path>[:<frame>]. Runs the window on a fixed one-simulation-
    // step-per-frame schedule so the captured frame is reproducible, writes a
    // PPM and exits. Read by main().
    std::string screenshotPath;
    std::uint32_t screenshotFrame = 120;
    // --render-bench N: draw the frame N times before presenting it. The DWM
    // paces a windowed surface to the refresh whether or not the swap interval
    // is zero, so a single render per present can never measure more than
    // "fits in 16.6 ms". Amortising one present over N renders puts the real
    // per-render cost back above the floor. Benchmarking only -- the extra
    // renders are identical and land in the same back buffer.
    std::uint32_t rendersPerFrame = 1;
    // DAT_00355628 override, for experimenting before the script opcode that
    // normally sets it (FUN_00263cb8) is wired up.
    std::optional<float> drawDistanceOverride;
    // --spell-power-scale: a debug cheat that multiplies the player's spell
    // power on the way into the party record, so a test run can get through a
    // boss quickly. 1.0 is the shipped behaviour; anything else is a
    // divergence and must not be used for a fidelity comparison.
    float spellPowerScale = 1.0f;
    // --probe: dump the primitives around a world point and stop.
    std::optional<orphen::ported::psm2::Vec3> probeCentre;
    float probeRadius = 2.0f;
    // Drive the scene script's per-frame entry and its object-script slots.
    // **On by default.** It used to be off to protect the determinism baseline,
    // but the per-frame entry is what evaluates the terrain triggers, so with it
    // off the floor panels are inert and the scene looks broken in a way that
    // has nothing to do with the panels. --no-scr-tick restores the old
    // behaviour; runs are deterministic either way.
    bool runScriptTick = true;
    std::uint32_t headlessFrameCount = 0;
    // 1-based frames on which a headless or capture run should press Cross.
    // A list, because the chest cutscene needs two: one to open the chest and
    // one to dismiss the item caption.
    std::vector<std::uint32_t> pressConfirmFrames;
    // --debug-overlay: start with B's in-world debug drawing on, so a
    // --screenshot can capture it.
    bool debugOverlay = false;
    // --fly-camera: start in F1's fly camera, on the game camera ("game") or at
    // x,y,z in game space looking along a yaw and pitch given in degrees, so a
    // --screenshot can capture the scene from outside the game's view.
    bool flyCamera = false;
    std::optional<std::array<float, 5>> flyCameraPose;
    // --select-entity: select this pool slot in the fly view's entity tree once
    // it is up, framing it and opening the inspector, as a click would.
    std::optional<std::size_t> selectEntity;
    // --gallery: open the object gallery once the scene has run `galleryAt`
    // simulation steps (--gallery-at, default 1, so the bootstrap's spawns are
    // on the shelf), with --gallery-type's type selected when it is there.
    bool gallery = false;
    std::uint32_t galleryAt = 1;
    std::optional<std::int32_t> galleryType;
    // --pick-pixel, repeatable: left clicks at these window pixels, one a
    // frame, once the fly view is up.
    std::vector<std::array<int, 2>> pickPixels;
    // The same, for Circle: --press-attack. FUN_00256bb8's attack branch is not
    // reachable from a headless run any other way.
    std::vector<std::uint32_t> pressAttackFrames;
    // --press-jump: Square, on the listed frames. The jump, the landing and the
    // moon jump are all in FUN_002534D8 and none of them can be reached from a
    // headless run without this.
    std::vector<std::uint32_t> pressJumpFrames;
    // --hold-attack: Circle held for every frame in [first, second]. The moon
    // jump needs the attack button down *while* jump is tapped, which no
    // per-frame press list can express.
    std::uint32_t holdAttackFrom = 0;
    std::uint32_t holdAttackTo = 0;
    // And for Triangle: --press-magic, the cast.
    std::vector<std::uint32_t> pressMagicFrames;
    // --damage <frame>[:<kind>][,...]. The same shape again for the harness's
    // damage keys, so a capture run can reach the hit reactions and the field
    // HP gauge without a window. `kind` is 1..5, defaulting to 2; see
    // PortRuntime::applyDebugDamageKeys.
    std::vector<std::pair<std::uint32_t, int>> damageFrames;
    // --hold-triangle / --hold-circle / --hold-cross / --hold-square
    // <first>-<last>: hold one face button across an inclusive 1-based frame
    // range, with the pressed edge on the first frame only.
    //
    // The battle module cannot be exercised any other way. Its five action
    // pairs are all press-and-release -- FUN_002462c8 emits the press action
    // when the trigger mask catches a newly pressed bit and the release action
    // when the *held* word it latched goes clear -- so a one-frame pulse enters
    // a charge and leaves it the same frame. The charge level a spell fires at
    // is how many ticks separated the two.
    // Four face buttons, then the four D-pad directions -- the target cycler
    // reads the pad's newly-pressed word, so a "hold" is one step at the start
    // of the range, which is exactly one cycle.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> holdFaceButtons[9];
    // --scenario <file>: set-ups and expectations on a frame schedule. Its
    // holds are merged into holdFaceButtons at parse time; see
    // harness/battle_scenario.h for the rules on what it may touch.
    std::optional<orphen::harness::BattleScenario> scenario;
    // --script <file>: a control script (harness/control_script.h). Read by
    // main(), which owns the frame loop the script drives.
    std::string scriptPath;
    // --control-port <port>: take the same commands live over a loopback
    // socket (harness/control_server.h). -1 is off; 0 asks for a free port.
    // --headless runs it without a window, --paused starts a windowed one
    // held, and --control-log writes the session out as a script.
    int controlPort = -1;
    bool controlHeadless = false;
    bool controlPaused = false;
    std::string controlLogPath;
    // --hold-stick <angle>,<magnitude>: drive the analog stick for every
    // headless or capture frame, so movement-driven behaviour -- footsteps
    // above all -- is reachable without a pad. Magnitude is the original's
    // 0..128; above 100 is a run.
    //
    // `--hold-stick <angle>,<magnitude>,<first>-<last>`: only on those frames
    // (inclusive, headless runs only). Given more than once, each window holds
    // its own direction; outside every window the stick is let go. One with no
    // range holds every frame.
    struct HoldStickWindow
    {
      float angle = 0.0f;
      float magnitude = 128.0f;
      std::optional<std::pair<std::uint32_t, std::uint32_t>> frames;
    };
    std::vector<HoldStickWindow> holdSticks;
    // Fires the next-map request every N headless frames, so the map-cycle
    // scene reload can be exercised without a window.
    std::uint32_t cycleMapEveryFrames = 0;
    std::optional<orphen::ported::psm2::Vec3> spawnOverride;
    // --arrive-at x,y,z: boot the scene the way opcode 0x8C would have sent the
    // lead into it -- request bit 1 with 0x2000 clear and DAT_00325340 staged
    // -- so FUN_0022a418 places the lead at that point, height and all, instead
    // of the scene's defaults block.
    std::optional<orphen::ported::psm2::Vec3> arriveAt;
    // The same for opcode 0x8A, which names a marked floor instead: request bit
    // 0x10 and DAT_00355210. Zero for neither. Only a story moment sets it.
    std::uint32_t arriveFloorMask = 0;
    // The scene's arrival save prompt has been answered on this visit already.
    // Only a story moment sets it.
    bool arrivalPromptSeen = false;
    // A story moment in or just after a battle that ends with opcode 0x8D. The
    // battle goes back to a field script still in memory, so there has to be
    // one: discScene is that field scene, and once its start entry has run the
    // battle is loaded over it, or taken as won.
    struct FieldVisit
    {
      std::uint16_t battle = 0;               // s14 entry
      bool fought = false;                    // go straight to being back
      std::vector<std::uint32_t> raisedThere; // up by the time the battle starts
      std::int16_t leadAfter = 1;             // who is leading, once fought
    };
    std::optional<FieldVisit> fieldVisit;
    // --island-map: with --from-scene (or a --route moment that has one), take
    // the departure through FUN_0022a418 instead of loading straight in, so the
    // island map comes up first when the two scenes are in different areas.
    bool viaIslandMap = false;
    // The story moment --route or the story map started from, for the map.
    std::optional<orphen::harness::StoryPosition> storyPosition;
    // --story-map: open the map over the first frame.
    bool storyMap = false;
    // --place-slot: park one pool entity at a fixed world point every frame, so
    // a behaviour that depends on two entities being next to each other can be
    // exercised without waiting for the scene to arrange it. Debug scaffolding,
    // not a ported feature; nothing reads it unless the flag is given.
    struct PlacedSlot
    {
      int slot = -1;
      orphen::ported::psm2::Vec3 position;
      // Inclusive 1-based frame window, the same shape --hold-cross takes.
      // Defaults to the whole run. A window is what lets one run visit two
      // doors: pin the lead on the first scene's, let go, pin it on the
      // second's.
      std::uint32_t firstFrame = 1;
      std::uint32_t lastFrame = 0xFFFFFFFFu;
    };
    std::vector<PlacedSlot> placedSlots;
    // Retail executable, read for static tables such as the entity descriptors.
    // Optional: when empty, SLUS_200.11 is looked for in the disc root, and when
    // that is missing too the port runs without descriptor data.
    std::filesystem::path executablePath;
  };

  class PortRuntime
  {
  public:
    void initialize(const PortRuntimeConfig &config);
    void reset();
    // One fixed 60 Hz simulation step. frameTicks is DAT_003555bc; the harness
    // always passes the nominal 0x20 because main() drives a fixed accumulator.
    bool update(const InputSnapshot &input, std::uint32_t frameTicks = orphen::ported::kNominalFrameTicks);
    void render(int framebufferWidth, int framebufferHeight) const;
    // The harness's F1 fly camera, once per rendered frame on wall-clock time.
    // Outside update() so the simulation cannot see it.
    // Also drives the fly view's entity tree and its inspector window, which
    // read the pool here and nowhere else (port_runtime_inspector.cpp).
    void updateFlyCamera(float deltaSeconds, const InputSnapshot &input);
    bool flyCameraActive() const { return mapViewer_.flyCameraActive(); }
    float outputVolume() const { return mapViewer_.outputVolume(); }
    int outputVolumePercent() const { return mapViewer_.outputVolumePercent(); }
    void setOutputVolumePercent(int percent) { mapViewer_.setOutputVolumePercent(percent); }
    bool takeStoryMapRequest() { return mapViewer_.takeStoryMapRequest(); }
    // For main()'s own overlay, the story map.
    orphen::harness::DebugFont debugFont() const { return mapViewer_.debugFont(); }
    std::optional<orphen::harness::McbSceneSelection> loadedScene() const { return mapViewer_.loadedDiscScene(); }
    // A harness text box has the keyboard, for the window to route keys to it.
    bool harnessTextEntryActive() const { return mapViewer_.textEntryActive(); }
    bool harnessUiCovers(int pixelX, int pixelY) const { return mapViewer_.harnessUiCovers(pixelX, pixelY); }
    // --select-entity's click. False until the slot is in the tree.
    bool selectEntity(std::size_t slot);
    // The object gallery (runtime/object_gallery.h): every type this scene has
    // spawned, on a shelf of its own. Opening it pauses the scene -- update()
    // steps the shelf's animations instead -- and closing it picks the scene up
    // on the frame it left off. The GALLERY menu and --gallery both come here.
    void setGalleryOpen(bool open);
    bool galleryOpen() const { return gallery_ != nullptr && mapViewer_.galleryActive(); }
    // --gallery-type: put the selection on this type. False when it is not on
    // the shelf.
    bool selectGalleryType(std::int32_t typeId);
    // Empty when the inspector window should be closed. Names the selected
    // entity or map primitive, whichever the selection holds.
    std::string entityInspectorTitle() const;
    void renderEntityInspector(int framebufferWidth, int framebufferHeight) const
    {
      mapViewer_.renderEntityInspector(framebufferWidth, framebufferHeight);
    }
    void placeFlyCamera(const orphen::ported::psm2::Vec3 &eye, float yawRadians, float pitchRadians)
    {
      mapViewer_.placeFlyCamera(eye, yawRadians, pitchRadians);
    }

    // Reports that are only meaningful after frames have run. Called once at
    // shutdown; a no-op unless the matching flag was passed.
    void printExitReports() const;
    // --scenario: settle the last frame, print one line per expectation and
    // a total. False when any expectation failed; true with no scenario.
    bool finishScenario();

    // == --script (harness/control_script.h) ==
    //
    // What a control script reads and pokes between simulation steps. Harness
    // only: nothing in update() calls any of it, so a run without a script
    // cannot tell it is here.
    std::uint32_t frameCount() const { return frameCount_; }
    // Every value the subject currently has: one for most, one per matching
    // entity for type:N, none for a free slot.
    std::vector<double> controlValues(const orphen::harness::ControlSubject &subject) const;
    void controlPrintEntities() const;
    // The probe flags, applied now rather than at a frame number. Each prints
    // the same "harness probe" line its flag does.
    void controlSetEventFlag(std::uint32_t flagId);
    void controlSetWork(std::uint32_t index, std::uint32_t value);
    void controlSetSpell(std::uint32_t cell, std::uint32_t item);
    void controlSetHp(const orphen::harness::ScenarioTarget &target, std::uint32_t value);
    void controlStrike(std::size_t slot, std::uint32_t damage, std::uint32_t flags);
    void controlOrder(std::size_t slot, std::uint32_t action);
    // +0x20, +0x24, +0x28 in that order, every frame until controlUnplace.
    void controlPlace(int slot, const orphen::ported::psm2::Vec3 &position);
    void controlUnplace(int slot);
    void controlArmStream(std::uint32_t offset);

    // --frame-stats. main() owns the loop, so it owns the simulation and
    // buffer-swap timings; the render breakdown is collected in here and read
    // back out through this.
    bool frameStatsEnabled() const { return printFrameStats_; }
    orphen::harness::RenderStats &frameStats() { return frameStats_; }

  private:
    Ps2Memory memory_;
    orphen::harness::MapViewer mapViewer_;
    orphen::ported::entity::EntityPool entityPool_;
    orphen::ported::script::SceneScript sceneScript_;
    // FUN_0025B390: a group-0xE (battle) script loads *above* the field script
    // (DAT_0035561c + DAT_00355040) with its own work array and slot table, so
    // the field's blob, its work at DAT_00343470 and its slots at the old
    // DAT_00355CF4 stay in memory through the battle. The return (request bit
    // 0x40000, cVar3 = -1) points back at them without clearing either. The port
    // keeps one SceneScript, so it holds the field's copies here instead.
    struct HeldFieldScript
    {
      std::vector<std::uint8_t> blob;
      std::uint32_t work[orphen::ported::script::SceneScriptState::kWorkWordCount]{};
      std::uint32_t slots[orphen::ported::script::SceneScriptState::kObjectScriptSlots]{};
    };
    std::optional<HeldFieldScript> heldFieldScript_;
    void FUN_0025b390_hold_field_script();
    void beginAtBattle(const PortRuntimeConfig::FieldVisit &visit);
    bool sceneScriptIsGroupE_ = false;
    orphen::ported::script::ScriptTrace scriptTrace_;
    OriginalLeadPlayer leadPlayer_;
    orphen::ported::camera::OriginalFieldCamera fieldCamera_;
    orphen::ported::camera::ChaseCamera chaseCamera_;
    // DAT_0058BE80/84/88: the eye the last frame was drawn from.
    orphen::ported::psm2::Vec3 DAT_0058be80_drawnEye_{};
    orphen::ported::render::ViewProjection renderCamera_;
    // fGpffffb6d4, kept beside the matrices it went into. The hit sparks turn
    // their fan by its negation, so it has to be the same yaw FUN_0020bec8 was
    // given or the two no longer cancel.
    float renderCameraYaw_ = 0.0f;
    // fGpffffb6f4 / uGpffffb6f8. Opcode 0x94 arms it, FUN_0020bec8_build
    // spends it, and FUN_0022a418:287 clears it on scene load.
    orphen::ported::render::CameraShake DAT_00355664_cameraShake_;
    orphen::ported::render::MapVisibilityReport visibilityReport_;
    std::uint32_t frameCount_ = 0;
    std::uint64_t trackedMapGeneration_ = 0;
    std::optional<std::size_t> reportedGroundPrimitive_;
    std::optional<orphen::ported::psm2::Vec3> spawnOverride_;
    std::vector<PortRuntimeConfig::PlacedSlot> placedSlots_;
    // Kept so a map cycle can rebind the model store against the new scene's
    // bundle the same way initialize does.
    std::filesystem::path discRoot_;

    // == The scene-change request, FUN_0022a418's four inputs ==
    //
    // DAT_003551ec is the request word and the rest are its operands. Zero means
    // "stay"; anything else is spent by FUN_002239c8:22 at the top of a frame.
    // Opcode 0x8E writes 0x20001 and nothing else in the port writes it yet.
    std::uint32_t DAT_003551ec_sceneRequest_ = 0;
    // DAT_003551f4 / DAT_003551f0: the section and entry of the scene the game
    // considers itself to be in. FUN_0022a418:50 copies the section into
    // DAT_00355208, the map-prop bank -- and note that 0x8E leaves *both* of
    // these alone, so a group-0xE scene keeps drawing its props out of the bank
    // belonging to the stage that sent it there.
    int DAT_003551f4_sceneSection_ = -1;
    int DAT_003551f0_sceneEntry_ = -1;
    // DAT_003551f8: the entry within the group-0xE list, which is what 0x8E's
    // operand actually is.
    int DAT_003551f8_groupEntry_ = 0;
    // DAT_00355208 (iGpffffb298), the map-prop bank FUN_00229980 resolves type
    // ids 0x272..0x371 against. Seeded from DAT_003551f4 at load and then
    // writable by opcode 0x3C, which is how a group-0xE scene replaces the bank
    // it inherited from whichever stage sent it there.
    int DAT_00355208_mapPropBank_ = -1;
    // DAT_003555d3, set from bit 0x20000 of the request. Sticky for the whole
    // time a group-0xE scene is loaded: FUN_0022a238 and FUN_0022a288 both read
    // it to decide which descriptor list they are walking.
    bool DAT_003555d3_groupEScene_ = false;
    // DAT_00355657, the depth-blur level ("bokasi"). FUN_0022a418:284 resets it
    // to 6 between the two script entries and opcode 0x13B writes it.
    // FUN_002000c0 draws that many FUN_002020a8 passes a frame: see
    // original_depth_blur.h.
    std::uint8_t DAT_00355657_blurLevel_ = 6;
    // MCB0 section 14. FUN_0022a418:102 passes it as a literal.
    static constexpr std::uint16_t kGroupEScene = 14;
    // DAT_003555d2, the movie request opcode 0x13A writes. Signed on purpose:
    // FUN_0022a418:64 tests `'\0' < DAT_003555d2`, so only a positive id plays.
    std::int8_t DAT_003555d2_movieRequest_ = 0;
    // cGpffffb61c / DAT_0035558C: the opening movie has been asked for once
    // since power-on, so FUN_002F1808 lets Start skip it from now on.
    bool DAT_0035558c_openingMovieShown_ = false;
    // Whoever puts a movie on screen; main() installs one for a windowed run.
    // Empty means log each movie instead, which is what headless runs do.
    MovieHost movieHost_;
    // The window was closed during a movie. update() returns false on it.
    bool movieQuitRequested_ = false;
    // DAT_00354d78 / DAT_00354d7c, written at FUN_0022a418:409. The scene that
    // was current when the load started, which the *next* load compares against.
    int DAT_00354d78_previousSection_ = -1;
    int DAT_00354d7c_previousEntry_ = -1;
    // DAT_00354d80 / DAT_00354d84, a **different** pair -- gp `uGpffffae10` and
    // `uGpffffae14`. Written only where a scene change is *requested*
    // (FUN_0022B2C0, FUN_0022B298, the debug map menu, the game-over path), so
    // unlike the pair above it still names where the player came *from* while
    // the destination's script runs. Opcode 0x3A is its only script reader, and
    // s01_e014's start entry switches on it to tell the arrival from s01_e013
    // apart from the one out of the crab boss.
    int DAT_00354d80_backupSection_ = -1;
    int DAT_00354d84_backupEntry_ = -1;
    // DAT_0031e668. FUN_002610a8 copies the lead's +0x20..+0x28 here on the way
    // out; FUN_00261068 (opcode 0x8D, a battle scene's exit) and FUN_0026bc10
    // are the two that copy it back into the spawn point DAT_00325340. The
    // first is ported; FUN_0026bc10 is not reached yet.
    orphen::ported::psm2::Vec3 DAT_0031e668_departurePosition_{};
    // DAT_00325340/44/48, the spawn point the scene being entered stands the
    // lead on. FUN_0022B2C0 writes it from opcode 0x8C's own coordinates, and
    // FUN_0022a418:212-218 spends it: request bit 0x2000 first overwrites it
    // with the incoming scene's *own* spawn (DAT_003253B4, what FUN_0025B600
    // just read), then request bit 1 applies whichever of the two survived.
    //
    // That ordering is the whole two-doors-into-one-scene mechanism. A warp
    // leaves 0x2000 clear so its coordinates stand; only the boot path
    // (FUN_002000c0's 0x2001) sets it, because nothing sent the player there.
    // Optional because "nothing has ever staged a spawn" is a real state on a
    // scene whose script has no defaults block.
    std::optional<orphen::ported::psm2::Vec3> DAT_00325340_requestedSpawn_;
    // DAT_00355210, opcode 0x8A's arrival floor mask.
    std::uint32_t DAT_00355210_arriveFloorMask_ = 0;
    // Port-side bookkeeping only: which of the two writers last filled it, so
    // the `[player] spawn=` line can name the real source.
    bool requestedSpawnFromSceneDefaults_ = false;
    orphen::ported::entity::MapPropDescriptorTable mapPropTable_;
    // Opcode 0xBD's path-follow slots. Ticked just before the actor loop.
    //
    // Heap-held on purpose: PortRuntime is a stack local in main() and already
    // carries the 688 KB of bone-palette banks, so it sits close enough to the
    // default 1 MB stack that even a couple of KB more kills the process before
    // it prints anything.
    std::unique_ptr<orphen::ported::entity::PathFollowerTable> pathFollowers_ =
        std::make_unique<orphen::ported::entity::PathFollowerTable>();
    const char *spawnSourceLabel_ = "map centre";
    float previousStickMagnitude_ = 0.0f;
    // DAT_00355704 / DAT_00355708: the lead's breadcrumb trail, 512 entries
    // wide, and the cursor into it. FUN_0022a418 seeds every entry with the
    // lead's spawn position at scene load and FUN_00224060 appends to it once
    // per frame. A wedged party follower teleports back onto one of these.
    static constexpr std::size_t kLeadTrailCapacity = 0x200;
    std::array<orphen::ported::entity::ActorEnvironment::LeadTrailPoint, kLeadTrailCapacity>
        DAT_00355704_leadTrail_{};
    std::uint16_t DAT_00355708_leadTrailCursor_ = 0;

    // DAT_00342a70, the 64-frame ring of mapped action words FUN_0023b5d8
    // fills and FUN_0023b890 reads back. It is the game's input buffer: the
    // grounded player state asks for the last eight frames, so a button
    // pressed slightly early still fires.
    orphen::ported::input::MappedActionHistory DAT_00342a70_mappedActions_;
    void FUN_0022a418_reset_lead_trail();
    void FUN_00224060_record_lead_trail();
    void FUN_00255e40_respawn_from_hazard();

    // DAT_003555e8, this frame's analog magnitude. FUN_0023b5d8 publishes it
    // at the top of the frame; behaviours downstream of the pad read it, and
    // the party follower is the first of them.
    float DAT_003555e8_stickMagnitude_ = 0.0f;
    std::optional<orphen::ported::resource::ElfDataReader> executable_;
    orphen::ported::entity::EntityDescriptorTable descriptorTable_;
    orphen::ported::entity::ActorDispatchTable actorDispatchTable_;
    // Built on each open, so it picks up whatever the scene has spawned since.
    std::unique_ptr<ObjectGallery> gallery_;
    void publishGallery();
    orphen::ported::entity::ActorTrace actorTrace_;
    EntityModelStore modelStore_;
    // FUN_0020c5a8 lines 74-75: 0x003FFE00 + slot * 0xA80, one block per pool
    // slot. FUN_0020d188's two filters read and write it across frames, so it
    // is runtime state and not something the pose sampler can derive.
    //
    // Heap, not an array member: the original's bank is 688 KB of BSS, and
    // PortRuntime is a stack local in main().
    std::vector<orphen::ported::model::EntityPoseFilter> DAT_003ffe00_poseFilters_ =
        std::vector<orphen::ported::model::EntityPoseFilter>(
            orphen::ported::entity::kEntitySlotCount);
    // DAT_004a7e00 + slot * 0x540, the scripted bone override table. It starts
    // exactly where the pose filter bank ends.
    std::vector<orphen::ported::model::EntityBoneOverrides> DAT_004a7e00_boneOverrides_ =
        std::vector<orphen::ported::model::EntityBoneOverrides>(
            orphen::ported::entity::kEntitySlotCount);
    // DAT_00357e00 + slot * 0xA80, the matrix palette itself. The views carry a
    // copy for the renderer, but they are rebuilt from scratch every frame and
    // an attached entity needs *last* frame's -- FUN_00213720 runs in the actor
    // loop, before FUN_0020c5a8 has rebuilt anything.
    std::vector<std::vector<orphen::ported::model::Matrix4>> DAT_00357e00_bonePalettes_ =
        std::vector<std::vector<orphen::ported::model::Matrix4>>(
            orphen::ported::entity::kEntitySlotCount);
    // DAT_0054EE00, the bandana's two rope chains. One block for the whole game,
    // exactly as in the original -- there is only ever one bandana.
    orphen::ported::entity::BandanaState DAT_0054ee00_bandana_;
    // DAT_003555b4 / DAT_003555b8: the frame counter and the tick accumulator.
    // Wave phases are read off them, so they advance with the simulation step
    // and not with wall-clock time.
    std::uint32_t DAT_003555b4_frameCounter_ = 0;
    std::uint32_t DAT_003555b8_tickCounter_ = 0;
    bool runScriptTick_ = false;
    bool drawDistanceOverridden_ = false;
    bool suppressPointLights_ = false;
    int poseReportSlot_ = -1;
    std::string scrDumpPath_;
    bool battleLogo_ = false;
    bool waitMarkers_ = false;

    // DAT_00355038 and DAT_00355030: the follower navigation graph, and the
    // one-shot "no corner cut on this step" flag FUN_0025a500 raises around
    // its FUN_00259378 call.
    orphen::ported::entity::FollowerNavmesh followerNavmesh_;
    static orphen::ported::entity::NavProbeFn FUN_00227798_navProbe(
        const orphen::ported::psm2::Psm2RuntimeState &map);
    // DAT_00355020, built by FUN_00257610 at FUN_0022A418:328.
    orphen::ported::entity::ClimbGraph DAT_00355020_climbGraph_;
    bool DAT_00355030_skipCornerCut_ = false;

    // FUN_002582d0. Called once per map load with the lead's spawn point, and
    // again from opcode 0xAB with the point the script names, which is how a
    // scene that has opened a door or swapped an area gets the new geometry
    // into the graph. The load wipes first; 0xAB does only in its mode 0.
    void FUN_002582d0_build_follower_navmesh();
    void FUN_002582d0_build_follower_navmesh(bool reset, const orphen::ported::psm2::Vec3 &seed);
    void printPoseReport(std::size_t slot) const;

    // 'G' in play. One frame's worth of everything the pose pipeline decided,
    // for a glitch that only reproduces by playing the scene rather than at a
    // frame number a capture run can be pointed at.
    void writeDiagnosticSnapshot();

  public:
    // Set for one frame after writeDiagnosticSnapshot ran, so main() can
    // photograph the same frame next to the text. Returns the .ppm path to
    // write, or empty when no snapshot is pending.
    std::string consumePendingSnapshotImagePath();
    // Whether one is waiting. Fast forward skips most presents, and a snapshot
    // has to be photographed on the frame it describes.
    bool hasPendingSnapshotImage() const { return !pendingSnapshotImagePath_.empty(); }

  private:
    std::string pendingSnapshotImagePath_;
    // DAT_00355620, the one global particle pool -- 1536 entries shared by the
    // whole frame. FUN_002d3290 clears it when the scene loads, FUN_002d3218
    // steps it after the actor loop, and publishSpriteQuads draws whatever is
    // alive into the same display list the billboards use.
    orphen::ported::entity::ParticlePool DAT_00355620_particles_;
    orphen::ported::entity::DustPool DAT_00355a9c_dust_;
    // DAT_0054F080, the smoke cloud opcodes 0x110 and 0x111 arm -- the first
    // system FUN_002192C0 walks, and the only one whose particles have no
    // position of their own. See original_smoke_cloud.h, including why it is
    // stepped but not yet drawn.
    orphen::ported::entity::SmokeCloud DAT_0054f080_smoke_;
    // DAT_00355B58, the spray opcode 0x10D throws -- 2000 entries of 0x30,
    // carved by FUN_0021E540 and walked by FUN_0021E5E0. It is neither of the
    // two above: no shared struct, no shared spawn convention, its own gate.
    orphen::ported::entity::SprayParticlePool DAT_00355b58_spray_;
    // DAT_00355B60, the fountain opcode 0x10F throws -- 2000 entries of 0x44,
    // carved by FUN_0021F108 and walked by FUN_0021F1A8. Adjacent in RAM to
    // the spray pool and unrelated to it in every other way.
    orphen::ported::entity::FountainParticlePool DAT_00355b60_fountain_;
    // DAT_00355B50, the haze field opcode 0x109 arms -- 100 records of 0x18,
    // carved by FUN_0021BE58 and walked by FUN_0021BEF0. The only pool here
    // whose records respawn in place instead of dying, and the only one whose
    // opcode sets a target count rather than throwing a burst.
    orphen::ported::entity::HazeParticlePool DAT_00355b50_haze_;
    // puGpffffbbfc and puGpffffbc00, the plume emitters opcode 0x10E opens --
    // 100 emitters of 0x3C and the 1000 puffs of 0x24 they shed, carved
    // together by FUN_0021FA88 and walked together by FUN_00220028. The only
    // pool here that is two arrays behind one gate, and the only one whose
    // sprite animation advances in the *draw* rather than the step.
    orphen::ported::entity::PlumePool DAT_00355b6c_plumes_;
    // DAT_00573A30, a swarm's dust, and iGpffffb5c8, the brazier that draws the
    // swarms in (original_bug_swarm.h).
    orphen::ported::entity::SwarmDustPool DAT_00573a30_swarmDust_;
    orphen::ported::entity::SwarmWakePool DAT_00355d94_swarmWake_;
    orphen::ported::entity::QuarisAuraPool DAT_00355de0_quarisAura_;
    std::int32_t iGpffffb5c8_lure_ = -1;
    // uGpffffbb50, the rain opcode 0x102 arms -- 3000 records of 0x14, carved
    // by FUN_0021AD00 and walked by FUN_0021AD98. The largest pool in the
    // executable and the only one whose particles land: a drop that reaches the
    // ground becomes a splash rather than dying. s01_e013's deck is the scene
    // that wants it.
    orphen::ported::entity::RainParticlePool DAT_00355ac0_rain_;
    // FUN_0021B5B8's pool at DAT_00355AE0, opcode 0x104.
    orphen::ported::entity::SnowParticlePool DAT_00355ae0_snow_;
    // DAT_00355B80, the converging streaks opcodes 0x114 and 0x115 drive.
    orphen::ported::entity::GatherParticlePool DAT_00355b80_gather_;
    std::uint16_t uGpffffb01c_trapHolding_ = 0;

    // DAT_00355B74, the hit sparks -- a thousand entries in ten fixed groups.
    // FUN_002205d0 carves it out at boot, FUN_00216140 fires bursts into it,
    // and FUN_00220910 steps and draws it in the *draw* phase, which is why the
    // step lives in publishSpriteQuads rather than beside the particle one.
    orphen::ported::entity::HitSparkPool DAT_00355b74_hitSparks_;

    // DAT_004FBC7C, FUN_0020e840's 32 motion-trail slots, and the world-space
    // ribbons this frame's walk produced. The step runs per entity inside the
    // pose walk -- FUN_0020c810 calls FUN_0020e840 last, after the bone palette
    // is composed -- and publishSpriteQuads turns the ribbons into quads once
    // the camera is known.
    orphen::ported::render::WeaponTrailPool DAT_004fbc7c_weaponTrails_;
    struct PendingTrailRibbon
    {
      orphen::ported::render::TrailQuad quad;
      // FUN_0020e840 submits into `ctx+0x1D8 + 1`: one bucket in front of the
      // entity the trail belongs to, so the ribbon draws over its own model.
      int displayListBucket = 2;
    };
    std::vector<PendingTrailRibbon> pendingTrailRibbons_;
    struct PendingShadow
    {
      orphen::ported::render::ShadowQuad quad;
      int entityBucket = 2; // ctx+0x1D8, for the shadow that has no depth of its own
    };
    std::vector<PendingShadow> pendingShadows_;

    // The original generator, seeded at construction with FUN_002000C0's
    // 0x12345678. This used to be a plain LCG returning 15 bits, which is
    // fine for a caller wanting a small range and wrong for one seeding a
    // 16-bit angle -- see original_random.h.
    orphen::ported::OriginalRandom DAT_0055f0a0_random_;
    // FUN_00216868, the one draw every call site shares.
    // The C library's rand() seed: the word at *0x0034B01C + 0x58, 1 in the ELF.
    std::uint32_t DAT_0034ad88_randNext_ = 1;
    std::uint32_t FUN_00216868_random() { return DAT_0055f0a0_random_.FUN_00216868_draw(); }
    // Rising-edge state for the live trigger log, so stepping on a panel says
    // so once rather than 60 times a second.
    std::map<std::uint32_t, bool> triggerWasPassing_;
    std::uint32_t reportedFadeArms_ = 0;
    std::uint32_t reportedPlayerLocks_ = 0;
    std::uint32_t reportedBattleBoots_ = 0;
    void reportPanelActivity();
    bool printActorReport_ = false;
    bool printInventoryReport_ = false;
    void printInventoryReport() const;
    bool printBattleReport_ = false;
    orphen::ported::text::DialogueStream dialogueStream_;
    bool printScriptReport_ = false;
    bool printGlyphReport_ = false;
    mutable std::string lastGlyphScreenText_;
    std::size_t lastDialogueSpriteCount_ = 0;
    bool printModelReport_ = false;
    std::uint32_t snapshotFrame_ = 0;
    // DAT_003555d0, republished into ActorEnvironment each frame.
    bool DAT_003555d0_collisionGroupMoved_ = false;

    // The spell voice. DAT_00356480, the bank cached on each of FUN_00206ae0's
    // channels, and DAT_00356788 -- "something is speaking" -- which the port
    // models as a *tick countdown taken from the clip's own length* rather than
    // as a mixer query. The original's flag is simulation state cleared when the
    // stream ends, and reading the mixer instead would make `--frames` output
    // depend on whether audio was enabled.
    std::uint32_t DAT_00356480_voiceBankCache_[4] = {0, 0, 0, 0};
    // FUN_00206F08 with FUN_00206D98's fallback. Shared by the battle module's
    // spell lines and by script opcodes 0x135/0x136.
    bool FUN_00206f08_play_voice_clip(std::uint32_t channel, std::uint32_t clipIndex);
    bool FUN_00206a90_voice_busy() const;
    std::uint32_t DAT_00356788_voiceHoldTicks_ = 0;

    // DAT_00355588. The shared hit effect's one-frame request word: FUN_002f1380
    // raises bit 0, FUN_002f13d0 (type 0x1E3) consumes it. Nothing raises it yet
    // -- the damage paths that call FUN_002f1380 are not ported -- so it stays 0
    // and the effect stays hidden, which is what the original does between hits.
    std::uint16_t DAT_00355588_hitEffectRequest_ = 0;
    // DAT_0031D178. FUN_0023f8b8 hands this back in place of an actor record
    // when no encounter group names the entity's id, with its pending-action
    // byte poisoned to 0xFF; every unbound enemy shares the one block, exactly
    // as they do on hardware.
    orphen::ported::entity::ActorEnvironment::BattleActorView DAT_0031d178_unboundActor_;
    // Frames DAT_003555d0 has been up, and times the embedded-corner push-out
    // has produced a request. Both go in the 'G' snapshot: they separate "the
    // gate never opened" from "it opened and found nothing embedded".
    std::uint32_t DAT_003555d0_liveFrames_ = 0;
    std::uint32_t pushOutCount_ = 0;
    bool armStreamPending_ = false;
    bool setWorkPending_ = false;
    std::uint32_t setWorkIndex_ = 0;
    std::uint32_t setWorkValue_ = 0;
    std::uint32_t setWorkFrame_ = 1;
    // --enemy-hp probes not yet applied.
    std::vector<PortRuntimeConfig::EnemyHpProbe> pendingEnemyHp_;
    // (flag id, frame) probes not yet raised.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> pendingEventFlags_;
    std::uint32_t armStreamOffset_ = 0;
    std::uint32_t armStreamFrame_ = 1;
    std::vector<int> hideSlots_;
    bool printRenderReport_ = false;
    bool drawBackgroundModels_ = true;
    bool drawHazeField_ = true;
    // --render-report prints the background models once, on the first frame
    // that builds any.
    bool backgroundReported_ = false;
    bool printGleamReport_ = false;
    std::vector<orphen::harness::GleamProbe> gleamProbes_;
    bool printFrameStats_ = false;
    orphen::harness::RenderStats frameStats_;
    // Set once, the first time a per-frame script run stops on an unimplemented
    // opcode, so a halting tick says so instead of failing silently every frame.
    mutable bool reportedTickHalt_ = false;

    void loadExecutable(const PortRuntimeConfig &config);
    // FUN_002239c8:22-33: spend a pending scene-change request, if this frame is
    // allowed to. Runs at the top of the frame, before the pad is published.
    void FUN_002239c8_service_scene_change(std::uint32_t frameTicks);
    // The island map, scene module 2: see ported/scene/island_map.h.
    // DAT_00354D70, the area table FUN_00228E28 reads at boot.
    void FUN_00228e28_load_island_areas();
    void FUN_00266fc0_snapshot_for_island_map();
    void FUN_00266e50_restore_after_island_map();
    void FUN_00272110_island_map_module(int mode, std::uint32_t frameTicks);
    // FUN_002f1808: sets each movie's flag, decides whether Start may skip it,
    // walks the chain, and hands each leg to movieHost_.
    void FUN_002f1808_play_movie(int movieId, bool musicFading);
    // FUN_0022a418:64-70's music half, with the eight scene requests already
    // zeroed: FUN_00206680 ramps every slot down ahead of the film, and the
    // FUN_00206840 inside the session replaces them once the fade has had its
    // 60 vblanks. False when the destination is s12_e001, which both skip.
    bool FUN_00206680_fade_music_for_movie();
    void FUN_00206840_clear_music_for_movie();
    // Push DAT_00355208 into the two places that answer with it. Both setters
    // are plain assignments, so the write is safe mid-scene -- which it has to
    // be, because opcode 0x3C makes it from inside the init.
    void applyMapPropBank(int bank);
    // The whole per-scene load: model bindings, player reset, scene script.
    // Shared by initialize and the map-cycle path so they cannot drift.
    void loadSceneForCurrentMap();
    void restoreDisabledBattleLogo(std::vector<std::uint8_t> &script) const;
    // FUN_0022a178's ten-entry table at DAT_00325394; the loop runs slots 0..9.
    static constexpr std::size_t kMapTextureSlotCount = 10;
    void FUN_0022a178_bind_map_textures();
    // Harness only: a jump has no scene before it, so the map texture slots it
    // would have left behind are filled from the one named by --from-scene.
    void seedMapTextureSlotsFrom(const orphen::harness::McbSceneSelection &scene);
    std::optional<orphen::harness::McbSceneSelection> pendingMapTextureSeed_;
    // FUN_00228e28: the map-streamed prop banks, built once from SCR.BIN.
    void loadMapPropDescriptors();
    void runSceneScript();
    // FUN_0022a418's environment defaults, then the values the script left
    // behind. Called either side of the init/start entries.
    void seedSceneEnvironmentDefaults();
    void applySceneEnvironment();
    void reportSceneEnvironment() const;
    void publishSceneObjectViews(std::uint32_t frameTicks);
    // FUN_0020f3e0: the billboard pass's collect half.
    void publishSpriteQuads(std::uint32_t frameTicks);
    // One slot of that walk. Split out so FUN_0020c5a8's deferral queue can
    // call it in dependency order rather than slot order.
    // The tail of FUN_0020c810, once the entity is posed and known to be drawn.
    void castShadow(const SceneObjectView &view,
                    const orphen::ported::entity::OriginalEntity &entity);
    void publishOneSceneObjectView(orphen::port::SceneObjectViewList &views,
                                   std::size_t slot,
                                   orphen::ported::entity::OriginalEntity &entity,
                                   std::uint32_t frameTicks);
    // `leadOnly` is game mode 12: FUN_00214300 calls FUN_00225C90 on slot 0
    // and nothing walks the rest of the pool, so the map furniture that is
    // still drawn is frozen mid-pose.
    void advanceEntityAnimations(std::uint32_t frameTicks, bool leadOnly = false);
    void attachModel(SceneObjectView &view,
                     orphen::ported::entity::OriginalEntity &entity,
                     std::uint32_t frameTicks);
    void applySceneMarkerSpawn();
    static std::optional<orphen::ported::psm2::Vec3> FUN_0022b140_floor_centre(
        const orphen::ported::psm2::Psm2RuntimeState &map, std::uint32_t mask);
    void publishCameraEntity(); // DAT_0058C0A8 is slot 1 +0x20
    // Opcode 0xBE entries 9 and 10: carry the view through a door.
    void FUN_002678d8_keep_view_angles();
    void FUN_00267928_restore_view_angles(std::int32_t degrees);
    float uGpffffbdc4_keptFacing_ = 0.0f;  // 0x00355D34
    float uGpffffbdc0_keptBearing_ = 0.0f; // 0x00355D30, camera to lead
    void standLeadAt(const orphen::ported::psm2::Psm2RuntimeState &map,
                     const orphen::ported::psm2::Vec3 &position);
    void printScriptReport() const;
    void printActorReport() const;
    orphen::harness::EntityTree buildEntityTree() const;
    orphen::harness::InspectorLines describeEntity(std::size_t slot) const;
    orphen::harness::InspectorLines describeMapPrimitive(std::size_t primitiveIndex) const;
    orphen::harness::PlayerParamsView leadPlayerParams() const;
    // What the fly view's menus asked for this frame. True when there was any.
    bool applyHarnessRequests(const std::vector<orphen::harness::HarnessRequest> &requests);
    // The fly view's Inventory panel (port_runtime_equip.cpp, beside the Equip
    // screen it shortcuts).
    orphen::harness::InventoryView inventoryView() const;
    void adjustItemCountFromHarness(int item, int delta);
    // The fly view's Voice Check panel. The clip list reads VOICE.BIN, so it is
    // kept per id rather than rebuilt every frame.
    orphen::harness::VoiceCheckView voiceCheckView(int voiceId);
    orphen::harness::VoiceCheckView voiceCheckCache_;
    // What the panel last started, so it can mark the row.
    int voiceCheckPlayingId_ = 0;
    int voiceCheckPlayingClip_ = -1;
    void playVoiceFromHarness(int voiceId, int clip);
    // The fly view's Map Select panel: one section of the scene table, and
    // FUN_00268E20's pick, which only writes the request words.
    orphen::harness::MapSelectView mapSelectView(int section) const;
    void FUN_00268e20_select_map(int section, int position);
    void cycleLoadoutFromHarness(int slot, int delta);
    // The loadout row the panels edit: the picked tab's, or the lead's while
    // harnessLoadoutRow_ is -1.
    int harnessLoadoutRow() const;
    int harnessLoadoutRow_ = -1;
    void printRenderReport() const;
    void printModelReport() const;
    void printEntityModelBindings() const;
    void printPrimitiveProbe(const orphen::ported::psm2::Vec3 &centre, float radius) const;
    void updateMapVisibility(orphen::ported::psm2::Psm2RuntimeState &map,
                             const PlayerViewState &leadState,
                             std::uint32_t frameTicks);
    void reportTickHalt(const char *what) const;
    bool runInteractionProbe();
    orphen::ported::script::ScriptEnvironment scriptEnvironment(
        std::uint32_t frameTicks = orphen::ported::kNominalFrameTicks);
    orphen::ported::entity::ActorEnvironment actorEnvironment(std::uint32_t frameTicks);
    // The battle VM's view of the world, shared by FUN_0023fd30's per-frame step
    // and by opcode 0xBD method 0x6F, which reaches FUN_00244248 from outside it.
    orphen::ported::battle::BattleEncounter::VmEnvironment battleVmEnvironment(
        std::uint32_t frameTicks);
    // Built alongside actorEnvironment and pointed at by it. Separate because
    // FUN_002148a8 is also the projectile's test, and both call sites want the
    // same one.
    orphen::ported::entity::HitTestEnvironment hitTestEnvironment(std::uint32_t frameTicks);
    void resetLeadPlayerForLoadedMap();
    void reportLeadPlayerGroundChange();
    orphen::ported::camera::CameraGroundSampler cameraGroundSampler();
    // FUN_002239c8's POSITION_DISP block, then FUN_00268270's layout pass.
    void updateOriginalDebugOverlay();
    // The player-state handler for the chest cutscene, installed on the
    // controller. Returns true when it owned the frame.
    bool stepScriptedPlayerState(std::uint32_t frameTicks);

    // FUN_002192c0 and the port-side tidy-up for the frames it does not run on.
    void FUN_002192c0_step_effect_pools(std::uint32_t frameTicks);
    void FUN_002192c0_clear_effect_pool_draws();

    // FUN_0022CDE8(sceneDescriptor, 0) at scene load: the PSB4 named by the
    // descriptor's halfword +0x08, into background slot 0.
    void FUN_0022cde8_load_background_models();
    // FUN_0022CD88 and FUN_00265200, which opcodes 0xE5 and 0xE6 reach through
    // ScriptEnvironment. The scene load uses the first one too, for slot 0.
    void FUN_0022cd88_load_background_model(std::int16_t resourceId, std::int32_t index);
    void FUN_00265200_set_background_slot(std::int32_t index, std::uint8_t shade, float angleZ);
    // FUN_0020C290, once a frame: the four slots, turned into world-space
    // primitives around the camera eye and handed to the viewer.
    void FUN_0020c290_publish_background_quads(std::uint32_t frameTicks);

    // DAT_00345A18, the four background model descriptors.
    std::array<orphen::ported::render::BackgroundSlot, 4> DAT_00345a18_backgrounds_;

    // DAT_00354d2c / iGpffffadbc. 0 is the field frame (FUN_00224218 plus the
    // rest of FUN_002239c8); 6 is the cutscene frame (FUN_002245d8), which
    // runs the player and the actors but neither the scene script nor the
    // field camera.
    std::uint32_t DAT_00354d2c_gameMode_ = orphen::ported::player::kGameModeField;
    orphen::ported::render::ScreenFade DAT_00571dc0_screenFade_;

    // DAT_00355661 / DAT_00354B88 / DAT_00343878.., the screen smear that
    // FUN_002000c0:214 draws through FUN_00201a38. Opcodes 0xC8 and 0xC9 write
    // it, so it lives on the simulation side and the renderer only reads the
    // quad the step produced -- render() can run more than once per step
    // (--render-bench) and the ramp must not advance with it.
    orphen::ported::render::FrameFeedback DAT_00343878_frameFeedback_;
    // DAT_00356100, opcode 0x138's full-screen layers. Stepped with the smear
    // for the same reason; deliberately *not* cleared on a scene load.
    orphen::ported::render::ScreenLayers DAT_00356100_screenLayers_;
    // DAT_00354B90..9C, FUN_002025E0's sun: the smoothed brightness and last
    // frame's screen position. Stepped beside the smear; never reset, as in
    // the original, where a scene load only turns the caller off.
    orphen::ported::render::LensFlare DAT_00354b90_lensFlare_;
    // DAT_00355054 / DAT_00355CFC, the cinematic bars. Opcode 0x6D arms them,
    // FUN_0025b778's tail steps them, the renderer draws them and the dialogue
    // window reads the mode to move its text clear -- one object, the way the
    // fade is one object.
    orphen::ported::render::Letterbox DAT_00355054_letterbox_;
    // DAT_00355700. FUN_00209140 hands it to VU1 as the cap on every map
    // primitive's fade byte, against the 0x80 = x1.0 scale -- so a small
    // non-zero value renders the world nearly black. Zero is "no cap".
    std::uint8_t DAT_00355700_globalFadeCap_ = 0;
    // FUN_00255CE8's alpha for this frame, written by the game-over state and
    // spent by the publish. Zero means the quad is not drawn.
    std::uint8_t DAT_00255ce8_underlayAlpha_ = 0;
    // uGpffffb686, this frame's newly-pressed raw pad word.
    std::uint16_t uGpffffb686_pressedPad_ = 0;
    // FUN_00237A08 runs once. The original gets away without a latch because it
    // changes game mode on the spot; the port's hand-off does not, so the state
    // would keep asking.
    bool gameOverHandedOff_ = false;
    // FUN_002342c0's render-state block: while the item scene is up, the two
    // VU1 light colours drop and the fog colour goes to black. Held as a flag
    // rather than as three overwritten globals so applySceneEnvironment stays
    // the single place the scene's own values are read.
    bool itemSceneRenderState_ = false;
    // The parts of FUN_00233b28's snapshot held across the chest cutscene.
    orphen::ported::player::ChestCutsceneSnapshot chestSnapshot_;
    void setItemSceneRenderState(bool enable);
    // FUN_00254f60's item branch, and the caption it ends with.
    bool buildChestItemEntity(std::size_t chestSlot, std::int16_t itemId);
    orphen::ported::player::ItemWindow itemWindow_;
    orphen::ported::resource::ItemDatabase itemDatabase_;

    // --- the field menu, game modes 4 and 5 ------------------------------
    // See ported/scene/field_menu.h. FUN_00224FF0's Up/Down gate opens it and
    // FUN_002241D8 closes it; while it is up DAT_00354D2C is 4 or 5 and the
    // simulation half of the frame does not run.
    orphen::ported::scene::FieldMenu fieldMenu_;
    // FUN_00224FF0:88-98, the gate. Called from the slot FUN_00224FF0 occupies
    // in FUN_002239C8 -- after the player controller, so the mode it raises is
    // not read until the top of the next frame.
    void FUN_00224ff0_field_menu_gate(const InputSnapshot &input);
    // FUN_00237A08, the return to the title screen: the menu's Yes and the game
    // over's hand-off both end here.
    void FUN_00237a08_return_to_title();
    // FUN_002294D0, the new-game reset FUN_0022A418 runs behind flag 0x500.
    void FUN_002294d0_new_game_reset();
    // FUN_00231A98's seven labels and FUN_00231C50's caption, out of SCR.BIN
    // resource 1. They are plain NUL-terminated ASCII, not dialogue streams.
    std::string FUN_0025b9e8_text(std::size_t messageIndex) const;

    // --- the field pause, game mode 2 -------------------------------------
    // See ported/scene/field_pause.h. Start through the same FUN_00224FF0
    // gate raises it; FUN_00224320 is the paused frame and ends it.
    //
    // FUN_00224FF0:12-49, the guards every branch of the gate shares.
    bool FUN_00224ff0_shared_guards_pass() const;
    // FUN_00224FF0:122-152, Start in the field. False when it did nothing.
    bool FUN_00224ff0_pause(const InputSnapshot &input);
    // FUN_00224FF0:84-99 in mode 2, Start's half of the unpause: the music
    // back up and DAT_00354E96 cleared. False, doing nothing, when the shared
    // guards close the gate or `pressed` has no Start in it.
    bool FUN_00224ff0_unpause(std::uint16_t pressed);
    // FUN_00224320. True on the frame Start ends the pause, which then runs
    // FUN_00224218's FUN_002261E0 and effect pools like a field frame.
    bool FUN_00224320_step_pause(const InputSnapshot &input, std::uint32_t frameTicks);
    // 0x00224268, mode 1: the battle pause's panel, then mode 2. The caller
    // runs FUN_00224218's tail after it.
    void FUN_00224268_open_battle_pause();
    // FUN_00225340, the battle pause's step, from inside FUN_00224320.
    void FUN_00225340_step_battle_pause(const InputSnapshot &input, std::uint32_t frameTicks);
    orphen::ported::scene::BattlePause battlePause_;
    // gp-0x43A8: music slots 0 and 1's faders from the moment of the pause, or
    // -1 for a slot that was not ducked.
    std::array<int, 2> pausedMusicFaders_{-1, -1};
    // FUN_00224320's caption, for buildDialogueSprites.
    bool pauseDrawn_ = false;
    // cGpffffb6d0 (DAT_00355640), raised by FUN_00251ED8's death branch and
    // cleared by FUN_00251CD0 at scene load. It closes the whole gate.
    bool cGpffffb6d0_deathLatch_ = false;

    // --- the save prompt, game modes 0x10 and 0x11 ------------------------
    // See ported/scene/save_prompt.h. Opcode 0xE1 raises it; the handlers are
    // the prompt (or the wait after Yes) plus FUN_00224218, the mode-0 frame:
    // physics, the draw half and the effect pools, and no simulation besides.
    orphen::ported::scene::SavePrompt savePrompt_;
    // True when the handler ends in FUN_00224218, the field's own tail.
    bool FUN_00224ba8_step_save_prompt(const InputSnapshot &input, std::uint32_t frameTicks);
    // FUN_002298D0's availability sweep, reduced to what the port can answer.
    std::uint16_t FUN_00231a98_availability() const;

    // --- the area map, game mode 12 ---------------------------------------
    // See ported/scene/area_map.h. The same FUN_00224FF0 gate opens it, on
    // Left rather than Up/Down, and FUN_00224418's own Cross-or-Left test
    // closes it. Mode 12 runs even less of the frame than the menu modes do.
    orphen::ported::scene::AreaMap areaMap_;
    // What FUN_00213EF0 pushed onto the scratch stack at 0x01949A10, narrowed
    // to the globals the port models. FUN_002141D8 pops all of it back.
    struct AreaMapSavedGlobals
    {
      // 0x005A96B0 +0x100, then masked down to the map-furniture slots.
      std::array<orphen::ported::entity::SlotStatus, orphen::ported::entity::kEntitySlotCount>
          DAT_005a96b0_slotStatus{};
      // 0x0058BEB0 +0x1D8, then respawned as the type 0x256 marker.
      orphen::ported::entity::OriginalEntity DAT_0058beb0_leadPlayer{};
      // 0x003439C8 +0x0C, then driven by FUN_00214300's turning key light.
      float DAT_003439c8_lightDirection[3]{};
      // 0x00343888 +0x140, then every radius zeroed. FUN_00213EF0 writes the
      // last word of each of the sixteen 0x14-byte slots, walking backwards
      // from 0x003439C4, and that word is the radius -- so the map view runs
      // with every dynamic light off.
      orphen::ported::render::LightTable DAT_00343888_lights{};
      // 0x0035566C and 0x00355670, then 0x404040 and 0xFFFFFF: a neutral
      // ambient and a white key, in place of whatever the scene was lit with.
      std::uint32_t uGpffffb6fc_globalRgb = 0;
      std::uint32_t uGpffffb700_vectorRgb = 0;
      // 0x00355674 and 0x00355678, then both 0. The first is the colour the
      // port clears the game viewport to, so this is what makes the void
      // around the level black instead of the scene's fog grey.
      std::uint32_t uGpffffb704_color1 = 0;
      std::uint32_t uGpffffb708_color2 = 0;
      // 0x0035567C and 0x00355680, then 500.0 and 600.0.
      float fGpffffb70c_fadeNear = 0.0f;
      float fGpffffb710_fadeFar = 0.0f;
      // 0x00355628, then 500.0 -- the change that makes the whole level draw.
      float DAT_00355628_drawDistance = 0.0f;
      // 0x00355700, then 0.
      std::uint8_t DAT_00355700_globalFadeCap = 0;
      // 0x003FFE00 +0x540: the first 21 bones (0x540 / 0x40) of slot 0's pose
      // filter bank. The marker draws in slot 0 and filters through the same
      // block, so without this the lead comes back smoothing out of the
      // marker's pose -- sunk into the floor for the few frames it takes.
      std::array<orphen::ported::model::BoneFilterState, 0x540 / 0x40> DAT_003ffe00_poseFilter{};
      // Entity +0x168 lives inside the 0x1D8 slot in the original, so the
      // slot pop restores it; the port keeps it beside the override table,
      // which FUN_00229C40's respawn clears. Nothing in the original writes
      // the table while the map is up, so putting both back is the same.
      orphen::ported::model::EntityBoneOverrides DAT_004a7e00_boneOverrides{};
    };
    AreaMapSavedGlobals areaMapSaved_;
    // FUN_00213EF0 and FUN_002141D8.
    void FUN_00213ef0_open_area_map();
    // FUN_0020B600 against this frame's camera; false behind the near plane.
    bool FUN_0020b600_project(const orphen::ported::psm2::Vec3 &world,
                              orphen::ported::entity::ActorEnvironment::ProjectedPoint &out) const;
    void FUN_002141d8_close_area_map();
    // FUN_00214300, in the slot FUN_00208EE8 gives it. The camera it builds is
    // held here until updateMapVisibility, which is where the field frame's
    // FUN_0020BEC8 equivalent runs.
    void FUN_00214300_step_area_map(const InputSnapshot &input, std::uint32_t frameTicks);
    std::optional<orphen::ported::render::ViewProjection> areaMapCamera_;

    // --- the Equip screen, game mode 3 -------------------------------------
    // See ported/scene/equip_screen.h. Field-menu row 6 raises the mode; the
    // implementation is runtime/port_runtime_equip.cpp.
    //
    // uGpffffae30 (DAT_00354DA0), the index into PTR_LAB_0031C2F0.
    int DAT_00354da0_equipState_ = 0;
    // What FUN_00233B28 copies into its 0x1DAC8-byte block, narrowed to the
    // state the port has. FUN_0022FF20 and FUN_00233EB8 put it back.
    struct EquipFieldSnapshot
    {
      // +0x0000, the whole pool, and +0x1D800 its status bytes. Only slots
      // 2..255 are ever copied back.
      std::vector<orphen::ported::entity::OriginalEntity> DAT_0058beb0_pool;
      std::array<orphen::ported::entity::SlotStatus, orphen::ported::entity::kEntitySlotCount>
          DAT_005a96b0_slotStatus{};
      // Entity +0x168, which is inside the slot in the original.
      std::vector<std::array<std::int8_t, orphen::ported::model::kMaxFilteredBones>> mode168;
      // +0x1D900, the sixteen lights.
      orphen::ported::render::LightTable DAT_00343888_lights{};
      // +0x1DA40..+0x1DA64: the eye, the yaw/pitch/roll, the look-at and the
      // camera sub-mode, and +0x1DA98 the zoom. The port's camera is one object,
      // so the object is what is kept.
      orphen::ported::camera::OriginalFieldCamera camera;
      // +0x1DA68 / +0x1DA6C, the two colours FUN_0022EF30 fades from.
      std::uint32_t uGpffffb6fc_globalRgb = 0;
      std::uint32_t uGpffffb700_vectorRgb = 0;
      // +0x1DA70, the key light's direction.
      float DAT_003439c8_lightDirection[3]{};
      // +0x1DA7C, +0x1DA88, +0x1DA80, +0x1DA84: the fog.
      std::uint32_t uGpffffb704_color1 = 0;
      std::uint32_t uGpffffb708_color2 = 0;
      float fGpffffb70c_fadeNear = 0.0f;
      float fGpffffb710_fadeFar = 0.0f;
      // +0x1DA94, DAT_0058BF0C: the lead's facing.
      float DAT_0058bf0c_leadFacing = 0.0f;
      // +0x1DA8C..+0x1DA90, FUN_002340E0's fade.
      orphen::ported::scene::EquipFade fade{};
    };
    EquipFieldSnapshot equipSaved_;
    // DAT_00570DA0[3]: the pool slot of each loadout slot's icon, or -1 for
    // the null pointer.
    std::array<int, orphen::ported::scene::kEquipSlotCount> DAT_00570da0_slotIcon_{-1, -1, -1};
    // Each icon's +0x19C / +0x1A0: its item's name and description.
    std::array<std::string, orphen::ported::scene::kEquipSlotCount> iconName19c_{};
    std::array<std::string, orphen::ported::scene::kEquipSlotCount> iconDescription1a0_{};
    // DAT_00570DD8[3], the row labels.
    std::array<std::string, orphen::ported::scene::kEquipSlotCount> DAT_00570dd8_slotName_{};
    // DAT_00570DE8, DAT_00570DEC and the four DAT_00570DF4 lines.
    std::string DAT_00570de8_characterName_;
    std::string DAT_00570dec_spellName_;
    std::array<std::string, 4> DAT_00570df4_description_{};
    // The ring's +0x1C0 (the slot cursor, 0xFE0 until the fade is done),
    // +0x1C4, +0x1C6 and +0x1C8 (the item an Item-screen exit uses; -1).
    std::int16_t equipRing1c0_ = 0;
    std::int16_t equipRing1c4_ = 0;
    std::int16_t equipRing1c6_ = 0;
    std::int16_t equipRing1c8_ = -1;
    // One entry of DAT_00570BA0, the ring's icon list, with the icon's own
    // work fields. The original keeps those inside the icon entity; the port
    // keeps them here, next to the list, since only this screen reads them.
    struct EquipRingIcon
    {
      int slot = -1;                            // the pool slot; -1 is null
      orphen::ported::camera::Curve3 curve198;  // +0x198's spline block
      std::string name19c;                      // +0x19C
      std::string description1a0;               // +0x1A0
      std::int16_t position1bc = 0;             // +0x1BC, 0 is the front
      std::int16_t index1be = 0;                // +0x1BE, the order it was built in
      std::uint16_t count1c0 = 0;               // +0x1C0, how many are held
      std::uint8_t angle1c5 = 0;                // +0x1C5, its point on the loop
    };
    std::array<EquipRingIcon, orphen::ported::scene::kEquipRingMaxIcons> DAT_00570ba0_ringIcons_{};
    // DAT_00570B10: loop point per ring position, rebuilt on every turn.
    std::array<std::uint8_t, orphen::ported::scene::kEquipRingPathPoints> DAT_00570b10_positionAngle_{};
    orphen::ported::scene::EquipRingPath DAT_005711f8_ringPath_{};
    // The ring's +0x198 (the front icon, as a DAT_00570BA0 index), +0x19C
    // (the outgoing slot icon's pool slot), +0x1A0 (the incoming ring icon,
    // as an index), +0x1A4 (the ticks a slide or swap has run) and the two
    // swap curves at +0x1AC and +0x1B0.
    int equipRing198_ = -1;
    int equipRing19c_ = -1;
    int equipRing1a0_ = -1;
    float equipRing1a4_ = 0.0f;
    orphen::ported::camera::Curve3 equipRing1ac_;
    orphen::ported::camera::Curve3 equipRing1b0_;
    // DAT_00570DB0: the FUN_00229820 record the pentagon reads. Nothing
    // clears it, so it keeps the last spell shown from one visit to the next.
    orphen::ported::resource::ItemRecord DAT_00570db0_record_{};
    // FUN_00229820(type - 0x1F1, 0x570DB0, 0, 0).
    void FUN_00229820_equip_record(std::int16_t iconType);
    // FUN_00230E50's pentagon, when it draws.
    std::vector<orphen::ported::render::HudQuad> buildEquipPentagonQuads() const;
    // DAT_00570DF0, the message state 8 shows.
    std::string DAT_00570df0_message_;
    // FUN_0022FBD0 or FUN_0022FDE8 ran this frame: its box is drawn ahead of
    // the dispatcher's, with this caption message.
    bool equipNoSpellsDrawn_ = false;
    int equipNoItemsCaption_ = 0;
    // FUN_0022FD38's "%s*%d" line this frame; empty when it drew nothing.
    std::string equipItemLine_;
    // FUN_002311E8's per-row entry x, kept from the step for the draw.
    std::array<int, orphen::ported::scene::kEquipSlotCount> equipRowX_{};
    bool equipDrawn_ = false;
    // State 4 ran this frame: FUN_0022F408 ends with its own FUN_00230DB0, so
    // the description goes down twice.
    bool equipDescriptionTwice_ = false;
    // Mode 3's whole simulation step: FUN_0022E910 and its state handlers.
    void FUN_0022e910_equip_screen(const InputSnapshot &input, std::uint32_t frameTicks);
    void FUN_0022f020_enter_equip_screen();
    void FUN_0022f2d8_equip_fade_in(std::uint32_t frameTicks);
    void FUN_0022f408_pick_slot(const InputSnapshot &input, std::uint32_t frameTicks);
    void FUN_0022fea8_leave_by_reload(std::uint32_t frameTicks);
    void FUN_0022ff20_leave_equip_screen();
    void FUN_002338f0_spawn_ring();
    void FUN_00233b28_save_field();
    void FUN_00233eb8_restore_field();
    void FUN_00233a10_place_camera();
    void FUN_002302f0_spawn_slot_icons();
    void FUN_002340e0_equip_fade(std::uint32_t frameTicks);
    void FUN_0022f588_close_ring(const InputSnapshot &input, std::uint32_t frameTicks);
    void FUN_0022f620_ring_open(const InputSnapshot &input, std::uint32_t frameTicks);
    void FUN_0022fa18_swap(std::uint32_t frameTicks);
    void FUN_0022fca8_build_item_ring();
    void FUN_0022fd38_browse_items(const InputSnapshot &input, std::uint32_t frameTicks);
    // FUN_00230910: rebuild the ring for loadout slot `slot`, `front` (an
    // item id, or -1) first. Returns the icon count.
    int FUN_00230910_build_ring(int slot, int front);
    void FUN_002378e0_spawn_ring_icon(float step, int index, std::int16_t type, float &angle);
    // FUN_002313B8: the ring's own sub-state, PTR_LAB_0031C370[+0x1C4].
    // `picked` receives a DAT_00570BA0 index where the original hands back
    // the entity.
    int FUN_002313b8_ring_step(const InputSnapshot *input, std::uint32_t frameTicks, int *picked);
    void FUN_002333e8_ring_fade(std::uint32_t frameTicks);
    // FUN_0020DC88(ring, bone, zero offset): last frame's pose.
    orphen::ported::psm2::Vec3 equipRingBonePoint(int bone) const;
    // FUN_00230CE0 and FUN_00229820(type - 0x1F1, 0x570DB0, 0, 0) for the
    // highlighted slot: its name, its description and its stat record.
    void selectEquipSlot(int slot);
    std::vector<orphen::ported::text::DialogueSprite> buildEquipScreenSprites() const;

    // The battle module. FUN_002239c8:117 picks FUN_00249610 over FUN_00251ed8
    // when DAT_003555d3 and sGpffffb052 are both set, and script opcode 0xBD's
    // low methods are what set the second of those. See
    // ported/battle/battle_party.h.
    orphen::ported::battle::BattleParty battleParty_;
    // DAT_0032536C: the scene module FUN_0022A360 picked out of
    // PTR_LAB_003252B8 for the loaded scene, or -1 for a scene with none. The
    // hook is called with a mode number at ten points in the frame; the port
    // reaches two of them, load (1) and pre-update (4).
    std::int16_t DAT_0032536c_sceneModule_ = -1;
    // DAT_0035521D, written by a boss and read by its module's mode-4 hook.
    bool DAT_0035521d_mayWalkHome_ = false;
    // DAT_00573638: the four slabs of s14_e027's floor, as pool slots, for
    // module 6 to clear away once they have broken. -1 for none.
    std::array<std::int32_t, 4> DAT_00573638_floorPieces_{{-1, -1, -1, -1}};
    void FUN_0032536c_scene_module(int mode, std::uint32_t frameTicks = 0);
    // iGpffffb2c8: module 32's camera-move timer, in frame ticks. One global,
    // because only one of its zones can be running at a time.
    int iGpffffb2c8_cameraElapsed_ = 0;
    // DAT_00355234: module 31's, and a **different word** -- gp base 0x00359F70
    // puts iGpffffb2c8 at 0x00355238, one word past this. The two modules never
    // run in the same scene, but they do not share the counter either.
    int DAT_00355234_cameraElapsed_ = 0;
    // Not the original's. Reports a work[58] the hook has no destination for,
    // once, so an unmodelled panel is visible in a run rather than silent.
    bool DAT_00355234_selectorReported_ = false;

    // --- module 12, the title screen -------------------------------------
    // See ported/scene/title_screen.h. FUN_00271220's mode 3 builds the shot
    // and its mode 4 walks PTR_FUN_003256F8 with the state byte at
    // DAT_00342B7D; the port reaches states 0 and 1, which is the title screen
    // itself. The menu states behind it are not ported.
    std::uint8_t DAT_00342b7d_titleState_ = 0;
    bool titleScreenActive_ = false;

    // --- module 2, the island map ----------------------------------------
    std::vector<orphen::ported::psm2::ObjectPlacementRecord> DAT_00354d70_islandAreas_;
    orphen::ported::scene::IslandMap islandMap_;
    // The pad as this frame's module hook reads it.
    orphen::ported::scene::IslandMapPad islandMapPad_;
    // +0x19C on the marker: the area's name. And whether this frame drew it.
    std::string islandMapName_;
    bool islandMapTextDrawn_ = false;
    // FUN_0022A418's uVar17: this load is the destination's first, silent one.
    // No script, module or prompt runs; the island map follows straight after.
    bool uVar17_islandMapDetour_ = false;
    // DAT_00355050, what of the save block the port has and the map can touch.
    struct IslandMapSnapshot
    {
      std::array<std::uint8_t, sizeof(orphen::ported::script::SceneScriptState::DAT_00342b70_flags)>
          DAT_00342b70_flags{};
      int DAT_003551f4_section = -1;
      int DAT_003551f0_entry = -1;
      int DAT_00354d80_backupSection = -1;
      int DAT_00354d84_backupEntry = -1;
      std::int16_t DAT_0058beb0_leader = 1;
      float DAT_0058bf0c_facing = 0.0f;
      orphen::ported::psm2::Vec3 DAT_0058bed0_position{};
    };
    std::optional<IslandMapSnapshot> DAT_00355050_islandSnapshot_;
    // The original keeps both of these *in the entity* work[1] names -- the
    // orbit angle at its +0x19C and the idle timer at its +0x198 -- but
    // nothing outside module 12 reads either, and both offsets already carry
    // several unrelated per-type readings in OriginalEntity. Held here
    // instead, named for where the original puts them.
    float DAT_0058c04c_titleOrbitAngle_ = 0.0f;
    std::int32_t DAT_0058c048_titleIdleTicks_ = 0;
    // FUN_00272100's sprite, published for the frame the module ran on.
    bool titlePromptVisible_ = false;
    // Not the original's: says once, in a run, that the idle timeout passed
    // the point the attract demo would have taken over.
    bool titleAttractReported_ = false;

  // FUN_0022DC68(selector, enable, 0x800). Shared by opcode 0xA6 and by the
  // crab's swipe, which is why it is a member rather than a lambda body.
  void FUN_0022dc68_enable_map_terrain(std::uint32_t groupMask, bool solid);
    bool sceneModuleReported_ = false;
    // The scene's own encounter data: every actor the player can target.
    // Loaded by FUN_0023f318 out of the scene script, not out of the
    // executable, so it lives beside the script rather than in BattleParty.
    orphen::ported::battle::BattleEncounter battleEncounter_;
    bool battleMasterHaltReported_ = false;
    // FUN_0023fd30's second loop, reported the same way and separately: an
    // actor script reaches further into PTR_LAB_0031d118 than a master one.
    bool battleActorHaltReported_ = false;
    // How many orders FUN_00244248 took and how many it bounced, for
    // --battle-report. A bounce is not a fault -- it is the busy handshake
    // doing its job -- but the ratio is what says the AI is running at all.
    std::uint32_t battleActionsRequested_ = 0;
    std::uint32_t battleActionsRefused_ = 0;
    orphen::ported::battle::BattleParty::Environment battleEnvironment();
    orphen::ported::battle::BattleUpdateEnvironment battleUpdateEnvironment(std::uint16_t frameTicks);
    void sampleBattleTrace(std::uint32_t heldPad);
    // The harness's 1..5 / 0 damage keys.
    void applyDebugDamageKeys(const InputSnapshot &input);
    // --scenario. The sets run at the start of a frame; the expectations are
    // read for the frame just finished, at the top of the next update.
    void applyScenarioSets();
    void checkScenarioExpectations();
    std::vector<int> scenarioValues(const orphen::harness::ScenarioTarget &target,
                                    orphen::harness::ScenarioField field) const;
    std::optional<orphen::harness::BattleScenario> scenario_;
    std::uint32_t scenarioCheckedFrame_ = 0;
    orphen::ported::battle::BattleTrace battleTrace_;
    void printBattleReport() const;
    void printTargetDisplayReport() const;
    void printEncounterReport() const;
    // uGpffffadf8, the character stat table. DAT_00343688's seven party
    // records come out of it; see FUN_002294d0_load_party_records.
    orphen::ported::resource::CharacterStats characterStats_;
    // uGpffffadf4, SCR.BIN 0xBD. FUN_00228e28 loads it beside 0xBF; the only
    // reader ported so far is FUN_002334E8's object type ranges.
    orphen::ported::resource::CharacterStats DAT_00354d64_objectStats_;
    // DAT_0058B970: the per-type elemental damage rows FUN_002F0608 fills as it
    // retypes a tagged placement. Lives here because it is keyed by type id,
    // not by entity -- two objects of one type share a row.
    orphen::ported::entity::ElementDamageTable DAT_0058b970_elementDamage_;
    // uGpffffadfc, SCR.BIN resource 0xBE: the attack parameter table.
    orphen::ported::resource::HitParameterTable DAT_00354d6c_hitParameters_;
    // DAT_003151c8, the slot list the last hit test filled.
    orphen::ported::entity::HitList DAT_003151c8_hitList_;
    // Rebuilt every time actorEnvironment is, and pointed at by it. A member
    // rather than a temporary because ActorEnvironment holds a pointer to it.
    orphen::ported::entity::HitTestEnvironment hitTestEnvironment_;
    // The proportional width table FUN_00238c90 measures out of slots 0x2E and
    // 0x2F at boot, and this frame's glyph list built against it.
    orphen::ported::text::DialogueFont dialogueFont_;
    std::vector<orphen::ported::text::DialogueSprite> buildDialogueSprites() const;

    // FUN_00228e28:81's cue table lives in SCR.BIN resource 199, alongside the
    // item names in resource 1.
    static constexpr std::uint32_t kScrSoundCueResource = 199;
    orphen::ported::sound::SoundEngine soundEngine_;
    bool printSoundReport_ = false;
    void loadSoundData();
    // FUN_0025b2f0 + FUN_00206840: the eight music requests in scene header
    // word 10.
    static constexpr std::size_t kSceneMusicRequests = 8;
    void startSceneMusic();

    // FUN_00205938 for one slot, after the scene's own eight are in place. The
    // death path is the only caller: it swaps the game-over piece into slot 7
    // over whatever the scene parked there. `index` is into the slot's own
    // category table, the same numbering the scene requests use.
    bool FUN_00205938_load_music_slot(std::size_t slot, std::uint16_t index, bool playNow);

    // VOICE.BIN's table of contents, which is what gives a line of dialogue its
    // real length. Optional: without it every hold falls back to an estimate and
    // the report says so.
    orphen::ported::sound::VoiceIndex voiceIndex_;
    void loadVoiceIndex(const PortRuntimeConfig &config);
    // Only decode a clip when something will actually mix it.
    bool voiceAudioEnabled_ = false;
    void FUN_0022a418_stamp_lead_player_flags();
    void printSoundReport() const;

  public:
    // main() owns the audio device, because only a windowed run has one.
    orphen::ported::sound::SoundEngine &soundEngine() { return soundEngine_; }
    // main() owns the window too, so it is the one that can play a movie.
    void setMovieHost(MovieHost host) { movieHost_ = std::move(host); }
    // --movie <id>.
    void FUN_00269a98_debug_movie(int movieId);

  private:

    // DAT_00572c38 / DAT_003551dc, the debug overlay's text buffer.
    orphen::ported::debug::DebugTextBuffer DAT_00572c38_debugText_;
    // cGpffffb128 / DAT_00355098, the debug menu's POSITION_DISP toggle. The
    // original defaults it off and FUN_00268d30 turns it on; the port holds it
    // on because there is no debug menu to reach it through yet.
    bool DAT_00355098_positionDisplay_ = true;
    // DAT_003555dd, the debug display byte. Bit 7 is SCR SUBPROC DISP.
    //
    // Held set by default, the same way DAT_00355098_positionDisplay_ is: the
    // debug menu that writes this byte in the original has no way in here, and
    // these lines belong to the same readout as the position display.
    std::uint8_t DAT_003555dd_debugDisplay_ =
        orphen::ported::script::ScriptEnvironment::kSubprocDisplayBit;

  public:
    void setDAT_003555dd_debugDisplay(std::uint8_t value) { DAT_003555dd_debugDisplay_ = value; }
    std::uint8_t DAT_003555dd_debugDisplay() const { return DAT_003555dd_debugDisplay_; }
    void toggleSubprocDisplay()
    {
      DAT_003555dd_debugDisplay_ ^= orphen::ported::script::ScriptEnvironment::kSubprocDisplayBit;
    }
    bool subprocDisplayEnabled() const
    {
      return (DAT_003555dd_debugDisplay_ &
              orphen::ported::script::ScriptEnvironment::kSubprocDisplayBit) != 0;
    }

  private:
  };

} // namespace orphen::port
